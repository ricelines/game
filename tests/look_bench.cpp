// Times space::scan, the visibility half of a look, on a synthetic street.
// Workload: a 100 m street with 20 shops on each side (16 x 20 x 4 m, door and
// window openings, three shelves), K items per shop on the floor and shelves,
// optionally a crowd of standing people. Each sample is one scan from a
// different eye along the street. Excludes action listing, JSON rendering,
// sessions and sockets. Every body is static, so nothing moves between samples.
#include "space_fixture.hpp"

#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <tuple>

namespace {
using Clock = std::chrono::steady_clock;
using testspace::require;
struct Cuboid {
  Vec3 lo, hi;
};
// One mesh made of several cuboids in the object's local frame.
struct Mesh {
  std::vector<std::byte> mesh, hull, triangles;
  sp::Bounds bounds;
  explicit Mesh(std::span<const Cuboid> parts) {
    bounds = {{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
    std::vector<Vec3> vertices;
    std::vector<std::uint32_t> indices;
    static constexpr std::uint32_t faces[36] = {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6,
                                                0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7,
                                                0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5};
    for (const auto &c : parts) {
      const auto base = std::uint32_t(vertices.size());
      for (int i = 0; i < 8; ++i)
        vertices.push_back(
            {i & 1 ? c.hi.x : c.lo.x, i & 2 ? c.hi.y : c.lo.y, i & 4 ? c.hi.z : c.lo.z});
      for (auto f : faces)
        indices.push_back(base + f);
      bounds.min = {std::min(bounds.min.x, c.lo.x), std::min(bounds.min.y, c.lo.y),
                    std::min(bounds.min.z, c.lo.z)};
      bounds.max = {std::max(bounds.max.x, c.hi.x), std::max(bounds.max.y, c.hi.y),
                    std::max(bounds.max.z, c.hi.z)};
    }
    JPH::VertexList points;
    JPH::Array<JPH::Vec3> convex;
    for (auto p : vertices) {
      points.emplace_back(p.x, p.y, p.z);
      convex.emplace_back(p.x, p.y, p.z);
    }
    JPH::IndexedTriangleList list;
    for (std::size_t k = 0; k < indices.size(); k += 3)
      list.emplace_back(indices[k], indices[k + 1], indices[k + 2]);
    auto static_shape = JPH::MeshShapeSettings(points, list).Create();
    auto dynamic_shape = JPH::ConvexHullShapeSettings(convex).Create();
    require(!static_shape.HasError() && !dynamic_shape.HasError(), "bench shapes failed");
    mesh = testspace::saved(static_shape.Get());
    hull = testspace::saved(dynamic_shape.Get());
    triangles.resize(16 + vertices.size() * 12 + indices.size() * 4);
    std::memcpy(triangles.data(), "AMBMESH1", 8);
    auto vc = std::uint32_t(vertices.size()), ic = std::uint32_t(indices.size());
    std::memcpy(triangles.data() + 8, &vc, 4);
    std::memcpy(triangles.data() + 12, &ic, 4);
    std::memcpy(triangles.data() + 16, vertices.data(), vertices.size() * 12);
    std::memcpy(triangles.data() + 16 + vertices.size() * 12, indices.data(), indices.size() * 4);
  }
  sp::GeometrySource source() const { return {mesh, hull, triangles, bounds}; }
};

constexpr int SHOPS_PER_SIDE = 20;
constexpr float SHOP_W = 16, SHOP_D = 20, SHOP_H = 4, WALL = .2f, FRONT_Y = 50, X_START = -160;

struct Street {
  testspace::Scene scene;
  std::map<std::tuple<int, int, int>, sp::GeometryId> item_geometry;
  Handle observer;
  Handle place(const Mesh &mesh, Vec3 at, sp::Motion motion) {
    auto imported = sp::import_geometry(scene.space, mesh.source());
    require(imported.geometry != 0, imported.error.c_str());
    return place(imported.geometry, at, motion);
  }
  Handle place(sp::GeometryId geometry, Vec3 at, sp::Motion motion) {
    ObjectInit init;
    init.model = 1;
    init.material = 1;
    init.position = at;
    init.flags = motion == sp::Motion::Dynamic ? Dynamic : Static;
    auto h = create(scene.objects, init);
    require(sp::add(scene.space, identity(scene.objects), transforms(scene.objects),
                    {h, geometry, motion, {.6f, 0, 0}, 10, false, false, {}})
                    .status == sp::Status::Ok,
            "bench add failed");
    return h;
  }
  // Item sizes are quantized to 10 cm so a few hundred geometries serve them all.
  Handle item(Vec3 size, Vec3 base) {
    const std::tuple key{int(size.x * 10 + .5f), int(size.y * 10 + .5f), int(size.z * 10 + .5f)};
    auto &geometry = item_geometry[key];
    if (!geometry) {
      const Vec3 q{std::get<0>(key) * .1f, std::get<1>(key) * .1f, std::get<2>(key) * .1f};
      const Cuboid c{{-q.x / 2, -q.y / 2, 0}, {q.x / 2, q.y / 2, q.z}};
      geometry = sp::import_geometry(scene.space, Mesh(std::span(&c, 1)).source()).geometry;
      require(geometry != 0, "item geometry failed");
    }
    return place(geometry, base, sp::Motion::Static);
  }
  Street(int items_per_shop, int people, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> size(.2f, .8f), unit(0, 1);
    const Cuboid ground{{-500, -250, -1}, {500, 250, 0}};
    place(Mesh(std::span(&ground, 1)), {}, sp::Motion::Static);
    for (int side : {1, -1})
      for (int i = 0; i < SHOPS_PER_SIDE; ++i) {
        const float x0 = X_START + SHOP_W * i;
        // u runs along the street from x0; d is depth behind the front wall.
        auto box = [&](float u0, float u1, float d0, float d1, float z0, float z1) {
          const float ya = side * (FRONT_Y + d0), yb = side * (FRONT_Y + d1);
          return Cuboid{{x0 + u0, std::min(ya, yb), z0}, {x0 + u1, std::max(ya, yb), z1}};
        };
        const std::array<float, 3> shelf_d{11, 14, 17};
        std::vector<Cuboid> shop{box(0, SHOP_W, 0, SHOP_D, 0, .1f),
                                 box(0, SHOP_W, 0, SHOP_D, SHOP_H, SHOP_H + WALL),
                                 box(0, SHOP_W, SHOP_D - WALL, SHOP_D, 0, SHOP_H),
                                 box(0, WALL, 0, SHOP_D, 0, SHOP_H),
                                 box(SHOP_W - WALL, SHOP_W, 0, SHOP_D, 0, SHOP_H),
                                 box(0, 3, 0, WALL, 0, SHOP_H),
                                 box(3, 4.2f, 0, WALL, 2.2f, SHOP_H),
                                 box(4.2f, 8, 0, WALL, 0, SHOP_H),
                                 box(8, 12, 0, WALL, 0, 1),
                                 box(8, 12, 0, WALL, 2.5f, SHOP_H),
                                 box(12, SHOP_W, 0, WALL, 0, SHOP_H)};
        for (float d : shelf_d)
          shop.push_back(box(2, 14, d, d + .8f, 1.45f, 1.5f));
        place(Mesh(shop), {}, sp::Motion::Static);
        auto put = [&](float u, float d, float z, float max_u, float max_d) {
          const Vec3 s{std::min(size(rng), max_u), std::min(size(rng), max_d), size(rng)};
          const auto c = box(u, u, d, d, z, z);
          item(s, {c.lo.x, c.lo.y, z});
        };
        const int floor_items = items_per_shop / 2, shelf_items = items_per_shop - floor_items;
        if (floor_items) {
          const int cols = std::max(1, int(std::ceil(std::sqrt(floor_items * 14.f / 8))));
          const int rows = (floor_items + cols - 1) / cols;
          const float du = 14.f / cols, dd = 8.f / rows;
          for (int k = 0; k < floor_items; ++k)
            put(1 + du * (k % cols + .5f), 1 + dd * (k / cols + .5f), .1f, du * .9f, dd * .9f);
        }
        for (int k = 0; k < shelf_items; ++k) {
          const int shelf = k % 3, n = (shelf_items - shelf + 2) / 3, j = k / 3;
          const float du = 12.f / n;
          put(2 + du * (j + .5f), shelf_d[shelf] + .4f, 1.5f, du * .9f, .8f);
        }
      }
    const Cuboid person{{-.25f, -.25f, 0}, {.25f, .25f, 1.8f}};
    const auto person_geometry =
        sp::import_geometry(scene.space, Mesh(std::span(&person, 1)).source()).geometry;
    for (int p = 0; p < people; ++p) {
      Vec3 at;
      do
        at = {(unit(rng) * 2 - 1) * 60, (unit(rng) * 2 - 1) * 45, 0};
      while (std::hypot(at.x, at.y) > 60 || std::hypot(at.x, at.y) < 1.5f);
      place(person_geometry, at, sp::Motion::Static);
    }
    observer = scene.character({0, 0, 0});
    scene.space_state.lights = observe::Lights(8);
    // Jolt rebuilds one broadphase tree per step; settle them all before sampling.
    for (int step = 0; step < 4; ++step)
      scene.tick();
  }
};

double us(Clock::duration d) {
  return std::chrono::duration<double, std::micro>(d).count();
}
double percentile(std::vector<double> v, double p) {
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, std::size_t(p * double(v.size())))];
}
void run(const char *name, Street &street, std::function<Vec3(int)> eye, Vec3 forward,
         const observe::Settings &settings, int samples) {
  std::vector<double> gather, scan;
  std::size_t things = 0, far = 0, candidates = 0;
  std::vector<space::Nearby> nearby;
  auto &s = street.scene;
  for (int i = -10; i < samples; ++i) {
    const auto at = eye(i < 0 ? -i : i);
    const auto began = Clock::now();
    space::near(s.space, identity(s.objects), at, settings.far_m, {street.observer, {}, false},
                nearby);
    const auto gathered = Clock::now();
    const auto out = observe::scan(s.objects_state, {street.observer, at, forward, 10}, {},
                                   settings, s.space_state, 1000, 0);
    const auto scanned = Clock::now();
    if (i < 0)
      continue;
    gather.push_back(us(gathered - began));
    scan.push_back(us(scanned - gathered));
    things += out.things.size();
    far += out.far.size();
    candidates += nearby.size();
  }
  std::printf("%s\n  scan p50 %.1f us, p95 %.1f us; near() alone p50 %.1f us, p95 %.1f us\n"
              "  bodies within FAR_M %.0f, things %.1f, far %.1f\n",
              name, percentile(scan, .5), percentile(scan, .95), percentile(gather, .5),
              percentile(gather, .95), double(candidates) / samples, double(things) / samples,
              double(far) / samples);
}
} // namespace

int main(int argc, char **argv) try {
  const auto file = toml::parse_file(AMBER_CONFIG_PATH);
  const auto config = file["perception"];
  auto f = [&](const char *k) { return float(config[k].value<double>().value()); };
  auto n = [&](const char *k) { return std::size_t(config[k].value<std::int64_t>().value()); };
  const observe::Settings settings{f("SIGHT_M"),
                                   f("REACH_M"),
                                   f("FAR_M"),
                                   f("FAR_ANGULAR_DEGREES"),
                                   f("MOVING_M_S"),
                                   config["FAR_SOURCE_LUX"].value<double>().value(),
                                   n("THINGS_MAX"),
                                   n("FAR_MAX"),
                                   n("EVENTS_PER_RESPONSE")};
  const int samples = argc > 1 ? std::atoi(argv[1]) : 200;
  auto along = [](float y) {
    return [y](int i) { return Vec3{-150 + 300.f * float(i % 200) / 200, y, 1.6f}; };
  };
  for (int k : {50, 200}) {
    Street street(k, 0, 7);
    const auto label = "stocked street K=" + std::to_string(k);
    run((label + ", sidewalk eye 4 m from the shop fronts").c_str(), street, along(46), {0, 1, 0},
        settings, samples);
    run((label + ", eye mid-street").c_str(), street, along(0), {0, 1, 0}, settings, samples);
    run((label + ", eye inside a shop").c_str(), street,
        [](int i) { return Vec3{X_START + SHOP_W * float(i % 20) + 8, FRONT_Y + 5, 1.6f}; },
        {0, 1, 0}, settings, samples);
  }
  Street crowd(0, 150, 7);
  run(
      "bare street, 150 standing people within 60 m, eye mid-street", crowd,
      [](int i) { return Vec3{-2 + 4.f * float(i % 50) / 50, 0, 1.6f}; }, {0, 1, 0}, settings,
      samples);
} catch (const std::exception &e) {
  std::fprintf(stderr, "%s\n", e.what());
  return 1;
}
