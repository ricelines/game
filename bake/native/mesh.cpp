#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/StreamWrapper.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/RegisterTypes.h>

#ifndef AMB_BAKE_LIBRARY
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#endif
#include <meshoptimizer.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using Json = nlohmann::json;
using Point = std::array<float, 3>;

static void save_shape(const JPH::Shape *shape, const std::filesystem::path &path) {
  std::ofstream file(path, std::ios::binary);
  JPH::StreamOutWrapper stream(file);
  JPH::Shape::ShapeToIDMap shapes;
  JPH::Shape::MaterialToIDMap materials;
  shape->SaveWithChildren(stream, shapes, materials);
  if (stream.IsFailed())
    throw std::runtime_error("Cannot save collision shape");
}

#ifndef AMB_BAKE_LIBRARY
static Json inspect_shape(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  JPH::StreamInWrapper stream(file);
  JPH::Shape::IDToShapeMap shapes;
  JPH::Shape::IDToMaterialMap materials;
  auto result = JPH::Shape::sRestoreWithChildren(stream, shapes, materials);
  if (result.HasError())
    throw std::runtime_error(result.GetError().c_str());
  const auto shape = result.Get();
  auto box = shape->GetLocalBounds();
  Json info{{"volume", shape->GetVolume()},
            {"min", {box.mMin.GetX(), box.mMin.GetY(), box.mMin.GetZ()}},
            {"max", {box.mMax.GetX(), box.mMax.GetY(), box.mMax.GetZ()}}};
  if (shape->GetSubType() == JPH::EShapeSubType::ConvexHull)
    info["points"] = static_cast<const JPH::ConvexHullShape *>(shape.GetPtr())->GetNumPoints();
  return info;
}

static Json validate_glb(const std::filesystem::path &path) {
  cgltf_options options{};
  cgltf_data *data = nullptr;
  if (cgltf_parse_file(&options, path.c_str(), &data) != cgltf_result_success)
    throw std::runtime_error("Cannot parse glTF");
  for (size_t i = 0; i < data->buffers_count; ++i)
    if (data->buffers[i].uri) {
      cgltf_free(data);
      throw std::runtime_error("External glTF buffer URIs are not permitted");
    }
  auto result = cgltf_load_buffers(&options, data, path.c_str());
  if (result == cgltf_result_success)
    result = cgltf_validate(data);
  size_t triangles = 0;
  for (size_t i = 0; i < data->meshes_count; ++i)
    for (size_t p = 0; p < data->meshes[i].primitives_count; ++p) {
      const auto &primitive = data->meshes[i].primitives[p];
      if (primitive.type != cgltf_primitive_type_triangles || !primitive.indices) {
        cgltf_free(data);
        throw std::runtime_error("Expected indexed triangle geometry");
      }
      triangles += primitive.indices->count / 3;
    }
  Json info{{"nodes", data->nodes_count}, {"meshes", data->meshes_count}, {"triangles", triangles}};
  cgltf_free(data);
  if (result != cgltf_result_success)
    throw std::runtime_error("Invalid glTF buffers/accessors");
  return info;
}
#endif

static std::vector<unsigned> simplify(const std::vector<Point> &vertices,
                                      const std::vector<unsigned> &indices, float ratio,
                                      float error) {
  std::vector<unsigned> result(indices.size());
  auto target =
      std::min(indices.size(), std::max(size_t(36), (size_t(indices.size() * ratio) / 3) * 3));
  auto count = meshopt_simplify(result.data(), indices.data(), indices.size(), vertices[0].data(),
                                vertices.size(), sizeof(Point), target, error, 0, nullptr);
  result.resize(count);
  meshopt_optimizeVertexCache(result.data(), result.data(), result.size(), vertices.size());
  return result;
}

// Keep the stored/runtime mesh compact; surface-cell classification needs more
// precision than float centers provide at small scales or away from the origin.
using VoxelPoint = std::array<double, 3>;
static VoxelPoint voxel_point(const Point &point) {
  return {point[0], point[1], point[2]};
}

static VoxelPoint subtract(const VoxelPoint &a, const VoxelPoint &b) {
  return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

static VoxelPoint cross(const VoxelPoint &a, const VoxelPoint &b) {
  return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

static bool triangle_box(const std::array<VoxelPoint, 3> &triangle, const VoxelPoint &center,
                         double half) {
  std::array<VoxelPoint, 3> v;
  for (int i = 0; i < 3; ++i)
    v[i] = subtract(triangle[i], center);
  auto separated = [&](const VoxelPoint &axis) {
    double low = std::numeric_limits<double>::infinity(), high = -low;
    for (const auto &point : v) {
      const double projection = point[0] * axis[0] + point[1] * axis[1] + point[2] * axis[2];
      low = std::min(low, projection);
      high = std::max(high, projection);
    }
    const double radius = half * (std::abs(axis[0]) + std::abs(axis[1]) + std::abs(axis[2]));
    return low > radius || high < -radius;
  };
  const std::array<VoxelPoint, 3> axes = {VoxelPoint{1, 0, 0}, VoxelPoint{0, 1, 0},
                                          VoxelPoint{0, 0, 1}};
  for (const auto &axis : axes)
    if (separated(axis))
      return false;
  for (int i = 0; i < 3; ++i) {
    const auto edge = subtract(v[(i + 1) % 3], v[i]);
    for (const auto &axis : axes)
      if (separated(cross(edge, axis)))
        return false;
  }
  return !separated(cross(subtract(v[1], v[0]), subtract(v[2], v[0])));
}

// Summed projected triangle area detects thin leaves and rings collapsing edge-on
// even when their vertices remain close to the original surface.
static VoxelPoint projected_area(const std::vector<Point> &vertices,
                                 const std::vector<unsigned> &indices) {
  VoxelPoint area{};
  for (size_t i = 0; i < indices.size(); i += 3) {
    const auto a = voxel_point(vertices[indices[i]]);
    const auto normal = cross(subtract(voxel_point(vertices[indices[i + 1]]), a),
                              subtract(voxel_point(vertices[indices[i + 2]]), a));
    for (int axis = 0; axis < 3; ++axis)
      area[axis] += std::abs(normal[axis]);
  }
  return area;
}

static std::vector<unsigned> render_lod(const std::vector<Point> &vertices,
                                        const std::vector<unsigned> &full,
                                        const std::vector<unsigned> &finer, const VoxelPoint &area,
                                        double max_change, float ratio, float error,
                                        std::vector<unsigned> candidate) {
  while (candidate.size() < finer.size()) {
    const auto projected = projected_area(vertices, candidate);
    bool preserved = true;
    for (int axis = 0; axis < 3; ++axis)
      preserved &= std::abs(projected[axis] - area[axis]) <= max_change * area[axis];
    if (preserved)
      return candidate;
    ratio *= 2;
    if (ratio * full.size() >= finer.size())
      break;
    candidate = simplify(vertices, full, ratio, error);
  }
  return finer;
}

// Cells of edge h over [low, high] with pad empty layers on every side. A cell is
// solid when any triangle touches it (S8.4).
struct Voxels {
  VoxelPoint origin;
  double h;
  int nx, ny, nz;
  std::vector<uint8_t> solid;
  size_t index(int x, int y, int z) const { return size_t((size_t(z) * ny + y) * nx + x); }
};

static std::pair<VoxelPoint, VoxelPoint> extent(const std::vector<Point> &vertices) {
  VoxelPoint low = voxel_point(vertices[0]), high = low;
  for (const auto &v : vertices)
    for (int axis = 0; axis < 3; ++axis) {
      low[axis] = std::min(low[axis], double(v[axis]));
      high[axis] = std::max(high[axis], double(v[axis]));
    }
  return {low, high};
}

static std::array<int, 3> cells(const VoxelPoint &low, const VoxelPoint &high, double h, int pad) {
  return {int(std::ceil((high[0] - low[0]) / h)) + 2 * pad,
          int(std::ceil((high[1] - low[1]) / h)) + 2 * pad,
          int(std::ceil((high[2] - low[2]) / h)) + 2 * pad};
}

static Voxels voxelize(const std::vector<Point> &vertices, const std::vector<unsigned> &indices,
                       const VoxelPoint &low, const VoxelPoint &high, double h, int pad) {
  const auto n = cells(low, high, h, pad);
  Voxels v{{low[0] - pad * h, low[1] - pad * h, low[2] - pad * h}, h, n[0], n[1], n[2], {}};
  v.solid.assign(size_t(v.nx) * v.ny * v.nz, 0);
  for (size_t i = 0; i < indices.size(); i += 3) {
    std::array<VoxelPoint, 3> triangle{voxel_point(vertices[indices[i]]),
                                       voxel_point(vertices[indices[i + 1]]),
                                       voxel_point(vertices[indices[i + 2]])};
    std::array<int, 3> first, last;
    for (int axis = 0; axis < 3; ++axis) {
      const double a = std::min({triangle[0][axis], triangle[1][axis], triangle[2][axis]});
      const double b = std::max({triangle[0][axis], triangle[1][axis], triangle[2][axis]});
      first[axis] = int(std::floor((a - low[axis]) / h - 1e-5)) + pad;
      last[axis] = int(std::floor((b - low[axis]) / h + 1e-5)) + pad;
    }
    for (int z = std::max(pad, first[2]); z <= std::min(v.nz - 1 - pad, last[2]); ++z) {
      auto from = first, to = last;
      // A long, tilted taper has skinny triangles with enormous axis-aligned
      // boxes. Bound the candidates in this layer before the exact overlap test.
      const double bottom = v.origin[2] + (z - 0.00002) * h;
      const double top = v.origin[2] + (z + 1.00002) * h;
      std::array<double, 2> lo{INFINITY, INFINITY}, hi{-INFINITY, -INFINITY};
      for (int edge = 0; edge < 3; ++edge) {
        auto a = triangle[edge], b = triangle[(edge + 1) % 3];
        if (a[2] > b[2])
          std::swap(a, b);
        if (b[2] < bottom || a[2] > top)
          continue;
        const double dz = b[2] - a[2];
        const double start = dz > 0 ? std::max(0., (bottom - a[2]) / dz) : 0.;
        const double end = dz > 0 ? std::min(1., (top - a[2]) / dz) : 1.;
        for (int axis = 0; axis < 2; ++axis) {
          const double x = std::lerp(a[axis], b[axis], start);
          const double y = std::lerp(a[axis], b[axis], end);
          lo[axis] = std::min({lo[axis], x, y});
          hi[axis] = std::max({hi[axis], x, y});
        }
      }
      if (lo[0] > hi[0])
        continue;
      for (int axis = 0; axis < 2; ++axis) {
        from[axis] = std::max(std::max(pad, first[axis]),
                              int(std::floor((lo[axis] - low[axis]) / h - 0.00002)) + pad);
        to[axis] = std::min(std::min(n[axis] - 1 - pad, last[axis]),
                            int(std::floor((hi[axis] - low[axis]) / h + 0.00002)) + pad);
      }
      for (int y = from[1]; y <= to[1]; ++y)
        for (int x = from[0]; x <= to[0]; ++x) {
          const VoxelPoint center{v.origin[0] + (x + 0.5) * h, v.origin[1] + (y + 0.5) * h,
                                  v.origin[2] + (z + 0.5) * h};
          if (!v.solid[v.index(x, y, z)] && triangle_box(triangle, center, h * 0.50001))
            v.solid[v.index(x, y, z)] = 1;
        }
    }
  }
  return v;
}

static Json capacity(const std::vector<Point> &vertices, const std::vector<unsigned> &indices,
                     unsigned grid) {
  const auto [low, high] = extent(vertices);
  const double h = std::max({high[0] - low[0], high[1] - low[1], high[2] - low[2]}) / double(grid);
  const auto voxels = voxelize(vertices, indices, low, high, h, 1);
  const int nx = voxels.nx, ny = voxels.ny, nz = voxels.nz;
  const auto &solid = voxels.solid;
  std::vector<uint8_t> visited(solid.size(), 0);
  auto index = [&](int x, int y, int z) { return voxels.index(x, y, z); };
  // Spill levels are integer voxel layers. Process each layer completely before
  // climbing to the next, including lower pockets reached through its openings.
  std::vector<std::vector<size_t>> levels(nz);
  for (int z = 0; z < nz; ++z)
    for (int y = 0; y < ny; ++y)
      for (int x = 0; x < nx; ++x)
        if (x == 0 || y == 0 || z == 0 || x == nx - 1 || y == ny - 1 || z == nz - 1) {
          auto at = index(x, y, z);
          if (!solid[at]) {
            visited[at] = 1;
            levels[z].push_back(at);
          }
        }
  size_t retained = 0;
  std::array<int, 3> first_retained{nx, ny, nz}, last_retained{};
  constexpr int offsets[6][3] = {{-1, 0, 0}, {1, 0, 0},  {0, -1, 0},
                                 {0, 1, 0},  {0, 0, -1}, {0, 0, 1}};
  for (int level = 0; level < nz; ++level) {
    auto &layer = levels[level];
    while (!layer.empty()) {
      const auto at = layer.back();
      layer.pop_back();
      const int x = int(at % nx), y = int((at / nx) % ny), z = int(at / (size_t(nx) * ny));
      if (level > z) {
        ++retained;
        const std::array cell{x, y, z};
        for (int axis = 0; axis < 3; ++axis) {
          first_retained[axis] = std::min(first_retained[axis], cell[axis]);
          last_retained[axis] = std::max(last_retained[axis], cell[axis]);
        }
      }
      for (const auto &offset : offsets) {
        const int a = x + offset[0], b = y + offset[1], c = z + offset[2];
        if (a < 0 || a >= nx || b < 0 || b >= ny || c < 0 || c >= nz)
          continue;
        const auto next = index(a, b, c);
        if (!visited[next] && !solid[next]) {
          visited[next] = 1;
          levels[std::max(level, c)].push_back(next);
        }
      }
    }
  }
  Json cavity = nullptr;
  if (retained) {
    VoxelPoint minimum, maximum;
    for (int axis = 0; axis < 3; ++axis) {
      minimum[axis] = low[axis] + (first_retained[axis] - 1) * h;
      maximum[axis] = low[axis] + last_retained[axis] * h;
    }
    cavity = {{"min", minimum}, {"max", maximum}};
  }
  return {{"capacity", double(retained) * h * h * h}, {"cavity", std::move(cavity)}};
}

// Cells within r of a set cell, measured as a cube (separable sliding windows).
static std::vector<uint8_t> grow(std::vector<uint8_t> cells, const Voxels &v, int r) {
  std::vector<uint8_t> out(cells.size());
  const std::array<int, 3> n{v.nx, v.ny, v.nz};
  const std::array<size_t, 3> stride{1, size_t(v.nx), size_t(v.nx) * v.ny};
  for (int axis = 0; axis < 3; ++axis) {
    const int a = (axis + 1) % 3, b = (axis + 2) % 3;
    for (int j = 0; j < n[b]; ++j)
      for (int i = 0; i < n[a]; ++i) {
        const size_t base = size_t(i) * stride[a] + size_t(j) * stride[b];
        const size_t step = stride[axis];
        int count = 0;
        for (int k = 0; k <= std::min(r, n[axis] - 1); ++k)
          count += cells[base + k * step];
        for (int k = 0; k < n[axis]; ++k) {
          out[base + k * step] = count > 0;
          if (k + r + 1 < n[axis])
            count += cells[base + (k + r + 1) * step];
          if (k - r >= 0)
            count -= cells[base + (k - r) * step];
        }
      }
    cells.swap(out);
  }
  return cells;
}

// Interiors and their openings (S8.4). Writes interior.bin when there are any.
static Json interiors(const std::vector<Point> &vertices, const std::vector<unsigned> &indices,
                      const Json &settings, const std::filesystem::path &out) {
  const double h = settings.at("cell_m").get<double>();
  const int r = int(std::ceil(settings.at("closing_m").get<double>() / h - 1e-9));
  const double minimum = settings.at("min_m3").get<double>();
  const auto [low, high] = extent(vertices);
  const auto n = cells(low, high, h, r + 1);
  if (double(n[0]) * n[1] * n[2] > settings.at("cells_max").get<double>())
    return Json::array();
  const auto voxels = voxelize(vertices, indices, low, high, h, r + 1);
  const int nx = voxels.nx, ny = voxels.ny, nz = voxels.nz;
  const auto &solid = voxels.solid;
  const auto closed = grow(solid, voxels, r);
  // The padding is r + 1 deep, so every boundary cell lies outside the closed solid.
  std::vector<uint8_t> far(solid.size(), 0);
  std::vector<size_t> queue;
  for (int z = 0; z < nz; ++z)
    for (int y = 0; y < ny; ++y)
      for (int x = 0; x < nx; ++x)
        if (x == 0 || y == 0 || z == 0 || x == nx - 1 || y == ny - 1 || z == nz - 1) {
          far[voxels.index(x, y, z)] = 1;
          queue.push_back(voxels.index(x, y, z));
        }
  constexpr int faces[6][3] = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
  auto coordinates = [&](size_t at) {
    return std::array<int, 3>{int(at % nx), int((at / nx) % ny), int(at / (size_t(nx) * ny))};
  };
  auto inside_grid = [&](int x, int y, int z) {
    return x >= 0 && y >= 0 && z >= 0 && x < nx && y < ny && z < nz;
  };
  for (size_t head = 0; head < queue.size(); ++head) {
    const auto [x, y, z] = coordinates(queue[head]);
    for (const auto &f : faces) {
      const int a = x + f[0], b = y + f[1], c = z + f[2];
      if (!inside_grid(a, b, c))
        continue;
      const auto next = voxels.index(a, b, c);
      if (!far[next] && !closed[next]) {
        far[next] = 1;
        queue.push_back(next);
      }
    }
  }
  const auto exterior = grow(std::move(far), voxels, r);
  std::vector<int32_t> label(solid.size(), 0);
  for (size_t at = 0; at < solid.size(); ++at)
    label[at] = solid[at] || exterior[at] ? 0 : -1;
  Json result = Json::array();
  std::ofstream file;
  std::vector<std::byte> bytes;
  int32_t next_label = 0;
  for (size_t seed = 0; seed < label.size(); ++seed) {
    if (label[seed] != -1)
      continue;
    const int32_t id = ++next_label;
    std::vector<size_t> members{seed};
    label[seed] = id;
    std::array<int, 3> first = coordinates(seed), last = first;
    for (size_t head = 0; head < members.size(); ++head) {
      const auto at = coordinates(members[head]);
      for (int axis = 0; axis < 3; ++axis) {
        first[axis] = std::min(first[axis], at[axis]);
        last[axis] = std::max(last[axis], at[axis]);
      }
      for (const auto &f : faces) {
        const int a = at[0] + f[0], b = at[1] + f[1], c = at[2] + f[2];
        if (!inside_grid(a, b, c))
          continue;
        const auto next = voxels.index(a, b, c);
        if (label[next] == -1) {
          label[next] = id;
          members.push_back(next);
        }
      }
    }
    const double volume = double(members.size()) * h * h * h;
    if (volume < minimum)
      continue;
    // Openings: cells outside this interior, not solid, that share a face with it,
    // with the summed outward direction of those faces.
    std::unordered_map<size_t, std::array<double, 3>> opening;
    for (auto at : members) {
      const auto c = coordinates(at);
      for (const auto &f : faces) {
        const int a = c[0] + f[0], b = c[1] + f[1], d = c[2] + f[2];
        const auto next = voxels.index(a, b, d);
        if (solid[next] || label[next] == id)
          continue;
        auto &direction = opening[next];
        for (int axis = 0; axis < 3; ++axis)
          direction[axis] += f[axis];
      }
    }
    Json openings = Json::array();
    // Group in cell order so that the manifest is the same on every bake.
    std::vector<size_t> starts;
    for (const auto &entry : opening)
      starts.push_back(entry.first);
    std::ranges::sort(starts);
    std::unordered_set<size_t> grouped;
    for (const auto start : starts) {
      if (!grouped.insert(start).second)
        continue;
      std::vector<size_t> group{start};
      std::array<int, 3> lo = coordinates(start), hi = lo;
      std::array<double, 3> direction{};
      for (size_t head = 0; head < group.size(); ++head) {
        const auto c = coordinates(group[head]);
        const auto &d = opening.at(group[head]);
        for (int axis = 0; axis < 3; ++axis) {
          lo[axis] = std::min(lo[axis], c[axis]);
          hi[axis] = std::max(hi[axis], c[axis]);
          direction[axis] += d[axis];
        }
        for (int dz = -1; dz <= 1; ++dz)
          for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
              const int a = c[0] + dx, b = c[1] + dy, e = c[2] + dz;
              if (!inside_grid(a, b, e))
                continue;
              const auto next = voxels.index(a, b, e);
              if (opening.contains(next) && grouped.insert(next).second)
                group.push_back(next);
            }
      }
      std::array<double, 3> center, half;
      for (int axis = 0; axis < 3; ++axis) {
        const double a = voxels.origin[axis] + lo[axis] * h;
        const double b = voxels.origin[axis] + (hi[axis] + 1) * h;
        center[axis] = (a + b) / 2;
        // The surface claims up to one voxel of a hole along each side.
        half[axis] = (b - a) / 2 + h;
      }
      const double length = std::hypot(direction[0], direction[1], direction[2]);
      std::array<double, 3> normal{};
      if (length > 1e-9)
        for (int axis = 0; axis < 3; ++axis)
          normal[axis] = direction[axis] / length;
      openings.push_back({{"center", center},
                          {"radius", std::hypot(half[0], half[1], half[2])},
                          {"normal", normal}});
    }
    // Space with no opening is inside solid material or sealed; nothing in it is seen.
    if (openings.empty())
      continue;
    std::array<double, 3> minimum_corner, maximum_corner;
    std::array<uint32_t, 3> size;
    for (int axis = 0; axis < 3; ++axis) {
      minimum_corner[axis] = voxels.origin[axis] + first[axis] * h;
      maximum_corner[axis] = voxels.origin[axis] + (last[axis] + 1) * h;
      size[axis] = uint32_t(last[axis] - first[axis] + 1);
    }
    std::vector<uint8_t> bits((size_t(size[0]) * size[1] * size[2] + 7) / 8, 0);
    for (auto at : members) {
      const auto c = coordinates(at);
      const size_t bit = (size_t(c[2] - first[2]) * size[1] + size_t(c[1] - first[1])) * size[0] +
                         size_t(c[0] - first[0]);
      bits[bit / 8] |= uint8_t(1u << (bit % 8));
    }
    if (!file.is_open()) {
      file.open(out / "interior.bin", std::ios::binary);
      file.write("AMBINT01", 8);
    }
    const std::array<float, 4> header{float(minimum_corner[0]), float(minimum_corner[1]),
                                      float(minimum_corner[2]), float(h)};
    file.write(reinterpret_cast<const char *>(header.data()), sizeof(header));
    file.write(reinterpret_cast<const char *>(size.data()), sizeof(size));
    file.write(reinterpret_cast<const char *>(bits.data()), std::streamsize(bits.size()));
    result.push_back({{"min", minimum_corner},
                      {"max", maximum_corner},
                      {"volume", volume},
                      {"openings", std::move(openings)}});
  }
  if (file.is_open() && !file)
    throw std::runtime_error("Cannot write interior.bin");
  return result;
}

static void compile_mesh(const Json &request, const std::filesystem::path &out,
                         unsigned max_points) {
  const auto vertices = request.at("vertices").get<std::vector<Point>>();
  const auto indices = request.at("indices").get<std::vector<unsigned>>();
  if (vertices.size() < 4 || indices.size() < 12 || indices.size() % 3 != 0)
    throw std::runtime_error("Expected closed nonempty triangle mesh");
  for (const auto &v : vertices)
    for (float value : v)
      if (!std::isfinite(value))
        throw std::runtime_error("Non-finite vertex");
  for (unsigned index : indices)
    if (index >= vertices.size())
      throw std::runtime_error("Triangle index out of range");

  const unsigned grid = request.value("capacity_grid", 0u);
  if (grid > 512)
    throw std::runtime_error("Capacity grid too large");
  auto measured =
      grid ? capacity(vertices, indices, grid) : Json{{"capacity", 0.0}, {"cavity", nullptr}};

  std::filesystem::create_directories(out);
  measured["interiors"] = interiors(vertices, indices, request.at("interior"), out);
  const auto ratios = request.at("lod_ratios").get<std::array<float, 3>>();
  const float relative_error = request.at("lod_relative_error").get<float>();
  // OCCT duplicates positions at face boundaries. Weld and compact them;
  // leaving unused duplicates in the buffer still makes them attribute seams.
  std::vector<unsigned> remap(vertices.size()), welded(indices.size());
  meshopt_generatePositionRemap(remap.data(), vertices[0].data(), vertices.size(), sizeof(Point));
  std::transform(indices.begin(), indices.end(), welded.begin(),
                 [&](unsigned index) { return remap[index]; });
  const auto vertex_count =
      meshopt_optimizeVertexFetchRemap(remap.data(), welded.data(), welded.size(), vertices.size());
  std::vector<Point> compact(vertex_count);
  std::vector<unsigned> original(vertex_count);
  meshopt_remapVertexBuffer(compact.data(), vertices.data(), vertices.size(), sizeof(Point),
                            remap.data());
  meshopt_remapIndexBuffer(welded.data(), welded.data(), welded.size(), remap.data());
  for (unsigned i = 0; i < vertices.size(); ++i)
    if (remap[i] != ~0u)
      original[remap[i]] = i;
  auto lod1 = simplify(compact, welded, ratios[1], relative_error);
  const auto area = projected_area(compact, welded);
  const double max_change = request.at("lod_projected_area_error").get<double>();
  auto render1 =
      render_lod(compact, welded, welded, area, max_change, ratios[1], relative_error, lod1);
  const float far_error = std::numeric_limits<float>::max();
  auto render2 = render_lod(compact, welded, render1, area, max_change, ratios[2], far_error,
                            simplify(compact, welded, ratios[2], far_error));
  for (auto *lod : {&lod1, &render1, &render2})
    for (auto &index : *lod)
      index = original[index];
  std::ofstream(out / "lod-indices.json") << Json{{"lod1", render1}, {"lod2", render2}};

  JPH::VertexList points;
  for (const auto &v : vertices)
    points.emplace_back(v[0], v[1], v[2]);
  JPH::IndexedTriangleList triangles;
  for (size_t i = 0; i < lod1.size(); i += 3)
    triangles.emplace_back(lod1[i], lod1[i + 1], lod1[i + 2], 0);
  auto mesh = JPH::MeshShapeSettings(points, triangles).Create();
  if (mesh.HasError())
    throw std::runtime_error(mesh.GetError().c_str());
  save_shape(mesh.Get().GetPtr(), out / "collision.bin");

  // Support points in evenly distributed directions retain a bounded geometric hull.
  // Axis directions preserve the exact authored bounds; no model identity is involved.
  if (max_points < 6 || max_points > 64)
    throw std::runtime_error("Convex point limit must be between 6 and 64");
  JPH::Array<JPH::Vec3> hull_points;
  auto support = [&](float x, float y, float z) {
    const auto best =
        std::max_element(vertices.begin(), vertices.end(), [&](const Point &a, const Point &b) {
          return a[0] * x + a[1] * y + a[2] * z < b[0] * x + b[1] * y + b[2] * z;
        });
    const JPH::Vec3 point((*best)[0], (*best)[1], (*best)[2]);
    for (const auto &existing : hull_points)
      if (existing == point)
        return;
    hull_points.push_back(point);
  };
  support(1, 0, 0);
  support(-1, 0, 0);
  support(0, 1, 0);
  support(0, -1, 0);
  support(0, 0, 1);
  support(0, 0, -1);
  const auto count = max_points - 6;
  for (unsigned i = 0; i < count; ++i) {
    float z = 1.0f - 2.0f * (float(i) + 0.5f) / float(count);
    float r = std::sqrt(1.0f - z * z), angle = float(i) * 2.39996323f;
    support(r * std::cos(angle), r * std::sin(angle), z);
  }
  auto hull = JPH::ConvexHullShapeSettings(hull_points, 0.0f).Create();
  if (hull.HasError())
    throw std::runtime_error(hull.GetError().c_str());
  save_shape(hull.Get().GetPtr(), out / "convex.bin");

  std::ofstream nav(out / "mesh.bin", std::ios::binary);
  nav.write("AMBMESH1", 8);
  const auto vc = uint32_t(vertices.size()), ic = uint32_t(lod1.size());
  nav.write(reinterpret_cast<const char *>(&vc), sizeof(vc));
  nav.write(reinterpret_cast<const char *>(&ic), sizeof(ic));
  nav.write(reinterpret_cast<const char *>(vertices.data()),
            std::streamsize(vertices.size() * sizeof(Point)));
  nav.write(reinterpret_cast<const char *>(lod1.data()),
            std::streamsize(lod1.size() * sizeof(unsigned)));
  std::ofstream(out / "native-measured.json") << measured;
}

#ifdef AMB_BAKE_LIBRARY
extern "C" int amb_bake_compile(const char *input_path, const char *output_path,
                                unsigned max_points, char *error, size_t error_size) {
  JPH::RegisterDefaultAllocator();
  JPH::Factory::sInstance = new JPH::Factory();
  JPH::RegisterTypes();
  int status = 0;
  try {
    std::ifstream input(input_path);
    compile_mesh(Json::parse(input), output_path, max_points);
  } catch (const std::exception &exception) {
    if (error_size) {
      std::strncpy(error, exception.what(), error_size - 1);
      error[error_size - 1] = 0;
    }
    status = 1;
  }
  JPH::UnregisterTypes();
  delete JPH::Factory::sInstance;
  JPH::Factory::sInstance = nullptr;
  return status;
}
#else
int main(int argc, char **argv) {
  JPH::RegisterDefaultAllocator();
  JPH::Factory::sInstance = new JPH::Factory();
  JPH::RegisterTypes();
  int status = 0;
  try {
    if (argc == 3 && std::string(argv[1]) == "--inspect")
      std::cout << inspect_shape(argv[2]) << '\n';
    else if (argc == 3 && std::string(argv[1]) == "--validate-glb")
      std::cout << validate_glb(argv[2]) << '\n';
    else if (argc == 4) {
      std::ifstream input(argv[1]);
      compile_mesh(Json::parse(input), argv[2], unsigned(std::stoul(argv[3])));
      std::cout << "{\"ok\":true}\n";
    } else
      throw std::runtime_error("Usage: amb_bake_native mesh.json out max_points | --inspect shape "
                               "| --validate-glb file");
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    status = 1;
  }
  JPH::UnregisterTypes();
  delete JPH::Factory::sInstance;
  JPH::Factory::sInstance = nullptr;
  return status;
}
#endif
