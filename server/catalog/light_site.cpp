#include "catalog.hpp"
#include <DetourCommon.h>
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#include <cmath>
#include <limits>
#include <memory>

namespace amber::catalog {
// The baker writes a single embedded, untransformed mesh in glTF Y-up coordinates.
// Measure against its full-detail triangles, including gaps between disconnected solids.
Vec3 light_site(const std::filesystem::path &lod, Vec3 requested, float margin) {
  cgltf_options options{};
  cgltf_data *raw = nullptr;
  if (cgltf_parse_file(&options, lod.c_str(), &raw) != cgltf_result_success)
    throw std::runtime_error("cannot read emitting surface");
  std::unique_ptr<cgltf_data, decltype(&cgltf_free)> mesh(raw, cgltf_free);
  if (mesh->meshes_count != 1 || mesh->buffers_count != 1 || mesh->buffers[0].uri ||
      cgltf_load_buffers(&options, raw, nullptr) != cgltf_result_success ||
      cgltf_validate(raw) != cgltf_result_success)
    throw std::runtime_error("light requires a baked emitting surface");

  const float site[]{requested.x, requested.z, -requested.y};
  double nearest_sq = std::numeric_limits<double>::infinity();
  Vec3 resolved{};
  bool outside = false;
  for (const auto &primitive :
       std::span(mesh->meshes[0].primitives, mesh->meshes[0].primitives_count)) {
    const auto *position = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
    if (!position || !primitive.indices || primitive.type != cgltf_primitive_type_triangles ||
        primitive.indices->count % 3)
      throw std::runtime_error("invalid emitting surface triangles");
    for (cgltf_size i = 0; i < primitive.indices->count; i += 3) {
      float vertices[3][3];
      for (unsigned j = 0; j < 3; ++j) {
        const auto index = cgltf_accessor_read_index(primitive.indices, i + j);
        if (!cgltf_accessor_read_float(position, index, vertices[j], 3))
          throw std::runtime_error("invalid emitting surface vertex");
      }
      float ab[3], ac[3], normal[3];
      dtVsub(ab, vertices[1], vertices[0]);
      dtVsub(ac, vertices[2], vertices[0]);
      dtVcross(normal, ab, ac);
      if (dtVdot(normal, normal) == 0)
        continue;
      float point[3];
      dtClosestPtPointTriangle(point, site, vertices[0], vertices[1], vertices[2]);
      const double dx = double(site[0]) - point[0];
      const double dy = double(site[1]) - point[1];
      const double dz = double(site[2]) - point[2];
      const double distance_sq = dx * dx + dy * dy + dz * dz;
      if (distance_sq < nearest_sq) {
        float offset[3];
        dtVsub(offset, site, point);
        outside = dtVdot(normal, offset) >= 0;
        nearest_sq = distance_sq;
        resolved = {point[0], -point[2], point[1]};
      }
    }
  }
  if (!std::isfinite(nearest_sq))
    throw std::runtime_error("light requires a nonempty emitting surface");
  // A small stand-off lets a flat diffuser shine from its outward face.
  return outside && nearest_sq <= double(margin) * margin ? requested : resolved;
}
} // namespace amber::catalog
