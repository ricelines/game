// Times space::scan, the visibility half of a look, in worlds built twice: once
// with the interiors the bake would measure for each building (S8.4) and once
// without. The two copies are identical otherwise and are sampled alternately
// from the same eyes; every look's things and far rows are compared, so a
// mismatch is something the culling hid that rays would have shown.
// Workloads: a 300 m street with 20 shops (16 x 20 x 4 m, door, window, three
// shelves) on each side and K items per shop; the same with glass fronts; an
// outdoor market of 40 tables with and without canopies; a garden of 8,000
// plants (MAX_BODIES allows little more); 300 empty buildings; 200 closets; a crowd. Interiors are written by
// hand as the bake writes them. Excludes action listing, JSON rendering,
// sessions and sockets. Every body is static, so nothing moves between samples.
#include "space_fixture.hpp"

#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <tuple>

namespace {
using Clock = std::chrono::steady_clock;
using testspace::Cuboid;
using testspace::require;
using Mesh = testspace::Cuboids;
constexpr float CELL = .25f;

struct World {
  testspace::Scene scene;
  bool interiors;
  std::map<std::tuple<int, int, int>, sp::GeometryId> item_geometry;
  Handle observer;
  std::mt19937 rng;
  explicit World(bool with_interiors, std::uint32_t seed = 7)
      : interiors(with_interiors), rng(seed) {}
  Handle place(const Mesh &mesh, Vec3 at = {}, float transmission = 0) {
    auto imported = sp::import_geometry(scene.space, mesh.source());
    require(imported.geometry != 0, imported.error.c_str());
    return place(imported.geometry, at, transmission);
  }
  Handle place(sp::GeometryId geometry, Vec3 at, float transmission = 0,
               sp::Motion motion = sp::Motion::Static, bool walkable = false) {
    ObjectInit init;
    init.model = 1;
    init.material = 1;
    init.position = at;
    init.flags = motion == sp::Motion::Dynamic ? Dynamic : Static;
    auto h = create(scene.objects, init);
    require(sp::add(scene.space, identity(scene.objects), transforms(scene.objects),
                    {h, geometry, motion, {.6f, 0, transmission}, 10, walkable, walkable, {}})
                    .status == sp::Status::Ok,
            "bench add failed");
    return h;
  }
  std::vector<Handle> goods, shops;
  // Item sizes are quantized to 10 cm so a few hundred geometries serve them all.
  Handle item(Vec3 size, Vec3 base, sp::Motion motion = sp::Motion::Static) {
    const std::tuple key{std::max(1, int(size.x * 10 + .5f)), std::max(1, int(size.y * 10 + .5f)),
                         std::max(1, int(size.z * 10 + .5f))};
    auto &geometry = item_geometry[key];
    if (!geometry) {
      const Vec3 q{std::get<0>(key) * .1f, std::get<1>(key) * .1f, std::get<2>(key) * .1f};
      const Cuboid c{{-q.x / 2, -q.y / 2, 0}, {q.x / 2, q.y / 2, q.z}};
      geometry = sp::import_geometry(scene.space, Mesh(std::span(&c, 1)).source()).geometry;
      require(geometry != 0, "item geometry failed");
    }
    const auto h = place(geometry, base, 0, motion);
    goods.push_back(h);
    return h;
  }
  // An opening as the bake gives it: the sphere around the hole's box, padded by a cell.
  static sp::InteriorOpening opening(Vec3 lo, Vec3 hi, Vec3 normal) {
    const Vec3 half = (hi - lo) * .5f + Vec3{CELL, CELL, CELL};
    return {(lo + hi) * .5f, half.length(), normal};
  }
  void enclose(Mesh &mesh, sp::Bounds room, std::vector<sp::InteriorOpening> openings) {
    if (interiors)
      mesh.enclose(room, CELL, std::move(openings));
  }
  void finish() {
    observer = scene.character({0, 0, 0});
    scene.space_state.lights = observe::Lights(8);
    // Jolt rebuilds one broadphase tree per step; settle them all before sampling.
    for (int step = 0; step < 6; ++step)
      scene.tick();
  }
};

constexpr int SHOPS_PER_SIDE = 20;
constexpr float SHOP_W = 16, SHOP_D = 20, SHOP_H = 4, WALL = .2f, FRONT_Y = 50, X_START = -160;

// Shops along both sides of a street, K items each on the floor and shelves.
// A glass front is a separate pane, as content would build it.
void street(World &w, int items_per_shop, bool glass_front) {
  std::uniform_real_distribution<float> size(.2f, .8f);
  const Cuboid ground{{-500, -250, -1}, {500, 250, 0}};
  w.place(Mesh(std::span(&ground, 1)));
  for (int side : {1, -1})
    for (int i = 0; i < SHOPS_PER_SIDE; ++i) {
      const float x0 = X_START + SHOP_W * i;
      // u runs along the street from x0; d is depth behind the front wall.
      auto box = [&](float u0, float u1, float d0, float d1, float z0, float z1) {
        const float ya = side * (FRONT_Y + d0), yb = side * (FRONT_Y + d1);
        return Cuboid{{x0 + u0, std::min(ya, yb), z0}, {x0 + u1, std::max(ya, yb), z1}};
      };
      const std::array<float, 3> shelf_d{11, 14, 17};
      std::vector<Cuboid> shop{
          box(0, SHOP_W, 0, SHOP_D, 0, .1f), box(0, SHOP_W, 0, SHOP_D, SHOP_H, SHOP_H + WALL),
          box(0, SHOP_W, SHOP_D - WALL, SHOP_D, 0, SHOP_H), box(0, WALL, 0, SHOP_D, 0, SHOP_H),
          box(SHOP_W - WALL, SHOP_W, 0, SHOP_D, 0, SHOP_H)};
      std::vector<sp::InteriorOpening> openings;
      const Vec3 out{0, -float(side), 0};
      if (glass_front) {
        const auto front = box(0, SHOP_W, 0, WALL, 0, SHOP_H);
        w.place(Mesh(std::span(&front, 1)), {}, .9f);
        openings.push_back(World::opening(front.lo, front.hi, out));
      } else {
        for (auto c : {box(0, 3, 0, WALL, 0, SHOP_H), box(3, 4.2f, 0, WALL, 2.2f, SHOP_H),
                       box(4.2f, 8, 0, WALL, 0, SHOP_H), box(8, 12, 0, WALL, 0, 1),
                       box(8, 12, 0, WALL, 2.5f, SHOP_H), box(12, SHOP_W, 0, WALL, 0, SHOP_H)})
          shop.push_back(c);
        const auto door = box(3, 4.2f, 0, WALL, .1f, 2.2f), window = box(8, 12, 0, WALL, 1, 2.5f);
        openings.push_back(World::opening(door.lo, door.hi, out));
        openings.push_back(World::opening(window.lo, window.hi, out));
      }
      for (float d : shelf_d)
        shop.push_back(box(2, 14, d, d + .8f, 1.45f, 1.5f));
      Mesh mesh(shop);
      const auto room = box(.25f, 15.75f, .25f, 19.75f, .25f, 3.75f);
      w.enclose(mesh, {room.lo, room.hi}, openings);
      w.shops.push_back(w.place(mesh));
      auto put = [&](float u, float d, float z, float max_u, float max_d) {
        const Vec3 s{std::min(size(w.rng), max_u), std::min(size(w.rng), max_d), size(w.rng)};
        const auto c = box(u, u, d, d, z, z);
        w.item(s, {c.lo.x, c.lo.y, z});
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
}

// 40 tables in a square of 56 x 35 m around the origin, K small goods on each.
// A canopy on four posts makes the space under it an interior open on all sides.
void market(World &w, int goods, bool canopies) {
  std::uniform_real_distribution<float> size(.1f, .4f), unit(0, 1);
  const Cuboid ground{{-500, -250, -1}, {500, 250, 0}};
  w.place(Mesh(std::span(&ground, 1)));
  for (int i = 0; i < 40; ++i) {
    const Vec3 c{-24.5f + 7.f * float(i % 8), -14 + 7.f * float(i / 8), 0};
    std::vector<Cuboid> stall{{{c.x - 1.5f, c.y - .75f, 0}, {c.x + 1.5f, c.y + .75f, .9f}}};
    if (canopies) {
      for (float sx : {-1.f, 1.f})
        for (float sy : {-1.f, 1.f})
          stall.push_back({{c.x + sx * 1.75f - .05f, c.y + sy * 1.25f - .05f, 0},
                           {c.x + sx * 1.75f + .05f, c.y + sy * 1.25f + .05f, 2.5f}});
      stall.push_back({{c.x - 2, c.y - 1.5f, 2.5f}, {c.x + 2, c.y + 1.5f, 2.6f}});
    }
    Mesh mesh(stall);
    if (canopies)
      w.enclose(mesh, {{c.x - 1.75f, c.y - 1.25f, .25f}, {c.x + 1.75f, c.y + 1.25f, 2.5f}},
                {World::opening({c.x - 2, c.y - 1.5f, 0}, {c.x + 2, c.y + 1.5f, 2.5f}, {})});
    w.place(mesh);
    for (int k = 0; k < goods; ++k)
      w.item({size(w.rng), size(w.rng), size(w.rng)},
             {c.x - 1.3f + 2.6f * unit(w.rng), c.y - .6f + 1.2f * unit(w.rng), .9f});
  }
}

// Small plants spread evenly over a disc as wide as a look reaches.
void garden(World &w) {
  std::uniform_real_distribution<float> size(.1f, .5f), unit(0, 1);
  const Cuboid ground{{-500, -500, -1}, {500, 500, 0}};
  w.place(Mesh(std::span(&ground, 1)));
  for (int k = 0; k < 8000; ++k) {
    const float r = 256 * std::sqrt(unit(w.rng)), a = 6.2831853f * unit(w.rng);
    w.item({size(w.rng), size(w.rng), size(w.rng)}, {r * std::cos(a), r * std::sin(a), 0});
  }
}

// Empty buildings, 10 to 20 m on a side, with a door each; nothing inside.
void buildings(World &w) {
  std::uniform_real_distribution<float> size(10, 20), unit(0, 1);
  const Cuboid ground{{-500, -500, -1}, {500, 500, 0}};
  w.place(Mesh(std::span(&ground, 1)));
  for (int k = 0; k < 300; ++k) {
    const float r = 30 + 220 * std::sqrt(unit(w.rng)), a = 6.2831853f * unit(w.rng);
    const Vec3 c{r * std::cos(a), r * std::sin(a), 0};
    const float sx = size(w.rng), sy = size(w.rng);
    const Vec3 lo{c.x - sx / 2, c.y - sy / 2, 0}, hi{c.x + sx / 2, c.y + sy / 2, 6};
    std::vector<Cuboid> shell{{lo, {hi.x, hi.y, .2f}},
                              {{lo.x, lo.y, 5.8f}, hi},
                              {lo, {lo.x + .2f, hi.y, 6}},
                              {{hi.x - .2f, lo.y, 0}, hi},
                              {{lo.x, hi.y - .2f, 0}, hi},
                              {lo, {c.x - .6f, lo.y + .2f, 6}},
                              {{c.x + .6f, lo.y, 0}, {hi.x, lo.y + .2f, 6}},
                              {{c.x - .6f, lo.y, 2.2f}, {c.x + .6f, lo.y + .2f, 6}}};
    Mesh mesh(shell);
    const float ix = std::floor((sx - .5f) / CELL) * CELL,
                iy = std::floor((sy - .5f) / CELL) * CELL;
    w.enclose(mesh, {{c.x - ix / 2, c.y - iy / 2, .25f}, {c.x + ix / 2, c.y + iy / 2, 5.75f}},
              {World::opening({c.x - .6f, lo.y, .2f}, {c.x + .6f, lo.y + .2f, 2.2f}, {0, -1, 0})});
    w.place(mesh);
  }
}

// Closets 2 x 2 x 2.5 m with a door, 10 small things each, within 60 m.
void closets(World &w) {
  std::uniform_real_distribution<float> size(.1f, .4f), unit(0, 1);
  const Cuboid ground{{-500, -500, -1}, {500, 500, 0}};
  w.place(Mesh(std::span(&ground, 1)));
  std::set<std::pair<int, int>> taken;
  for (int k = 0; k < 200;) {
    const float r = 4 + 56 * std::sqrt(unit(w.rng)), a = 6.2831853f * unit(w.rng);
    const int gx = int(std::round(r * std::cos(a) / 3)), gy = int(std::round(r * std::sin(a) / 3));
    if (!taken.insert({gx, gy}).second)
      continue;
    ++k;
    const Vec3 c{3.f * gx, 3.f * gy, 0};
    const Vec3 lo{c.x - 1, c.y - 1, 0}, hi{c.x + 1, c.y + 1, 2.5f};
    std::vector<Cuboid> shell{{lo, {hi.x, hi.y, .1f}},
                              {{lo.x, lo.y, 2.4f}, hi},
                              {lo, {lo.x + .1f, hi.y, 2.5f}},
                              {{hi.x - .1f, lo.y, 0}, hi},
                              {{lo.x, hi.y - .1f, 0}, hi},
                              {lo, {c.x - .4f, lo.y + .1f, 2.5f}},
                              {{c.x + .4f, lo.y, 0}, {hi.x, lo.y + .1f, 2.5f}},
                              {{c.x - .4f, lo.y, 2}, {c.x + .4f, lo.y + .1f, 2.5f}}};
    Mesh mesh(shell);
    w.enclose(mesh, {{c.x - .75f, c.y - .75f, .25f}, {c.x + .75f, c.y + .75f, 2.25f}},
              {World::opening({c.x - .4f, lo.y, .1f}, {c.x + .4f, lo.y + .1f, 2}, {0, -1, 0})});
    w.place(mesh);
    for (int j = 0; j < 10; ++j)
      w.item({size(w.rng), size(w.rng), size(w.rng)},
             {c.x - .5f + unit(w.rng), c.y - .5f + unit(w.rng), .1f});
  }
}

void crowd(World &w) {
  std::uniform_real_distribution<float> unit(0, 1);
  street(w, 0, false);
  const Cuboid person{{-.25f, -.25f, 0}, {.25f, .25f, 1.8f}};
  const auto geometry =
      sp::import_geometry(w.scene.space, Mesh(std::span(&person, 1)).source()).geometry;
  for (int p = 0; p < 150; ++p) {
    Vec3 at;
    do
      at = {(unit(w.rng) * 2 - 1) * 60, (unit(w.rng) * 2 - 1) * 45, 0};
    while (std::hypot(at.x, at.y) > 60 || std::hypot(at.x, at.y) < 1.5f);
    w.place(geometry, at);
  }
}

double us(Clock::duration d) {
  return std::chrono::duration<double, std::micro>(d).count();
}
double percentile(std::vector<double> v, double p) {
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, std::size_t(p * double(v.size())))];
}
struct Sample {
  double gather, scan;
  std::size_t candidates;
  std::vector<std::uint64_t> seen;
};
Sample look(World &w, Vec3 at, Vec3 forward, const observe::Settings &settings) {
  std::vector<space::Nearby> nearby;
  auto &s = w.scene;
  const auto began = Clock::now();
  space::sight_candidates(s.space, identity(s.objects), at, settings.far_m, {w.observer, {}, false},
                          nearby);
  const auto gathered = Clock::now();
  const auto out = observe::scan(s.objects_state, {w.observer, at, forward, 10}, {}, settings,
                                 s.space_state, 1000, 0);
  const auto scanned = Clock::now();
  Sample result{us(gathered - began), us(scanned - gathered), nearby.size(), {}};
  for (const auto &row : out.things)
    result.seen.push_back(row.object.bits);
  for (const auto &row : out.far)
    result.seen.push_back(row.object.bits | (1ull << 63));
  std::ranges::sort(result.seen);
  return result;
}
void run(const char *name, std::function<void(World &)> build, std::function<Vec3(int)> eye,
         Vec3 forward, const observe::Settings &settings, int samples) {
  World plain(false), enclosed(true);
  build(plain);
  build(enclosed);
  plain.finish();
  enclosed.finish();
  std::array<std::vector<double>, 2> gather, scan;
  std::array<double, 2> candidates{}, seen{};
  int mismatches = 0;
  for (int i = -10; i < samples; ++i) {
    const auto at = eye(i < 0 ? -i : i);
    const auto a = look(plain, at, forward, settings), b = look(enclosed, at, forward, settings);
    if (i < 0)
      continue;
    mismatches += a.seen != b.seen;
    for (int k = 0; k < 2; ++k) {
      const auto &r = k ? b : a;
      gather[k].push_back(r.gather);
      scan[k].push_back(r.scan);
      candidates[k] += double(r.candidates) / samples;
      seen[k] += double(r.seen.size()) / samples;
    }
  }
  std::printf("%s\n", name);
  for (int k = 0; k < 2; ++k)
    std::printf("  %-14s scan p50 %7.1f us, p95 %7.1f us; gather p50 %6.1f us; candidates %6.0f, "
                "seen %4.1f\n",
                k ? "interiors" : "no interiors", percentile(scan[k], .5), percentile(scan[k], .95),
                percentile(gather[k], .5), candidates[k], seen[k]);
  std::printf("  looks whose results differ: %d of %d\n", mismatches, samples);
}
double time_us(const std::function<void()> &work) {
  const auto began = Clock::now();
  work();
  return us(Clock::now() - began);
}
void report(const char *name, const std::array<std::vector<double>, 2> &times, const char *unit) {
  std::printf("%s\n", name);
  for (int k = 0; k < 2; ++k)
    std::printf("  %-14s p50 %9.1f %s, p99 %9.1f %s\n", k ? "interiors" : "no interiors",
                percentile(times[k], .5), unit, percentile(times[k], .99), unit);
}
// What keeping interiors costs outside a look: the physics step with a broadphase
// tree more, and sorting static things when they or their buildings change.
void upkeep(int samples, const observe::Settings &settings) {
  std::array<std::unique_ptr<World>, 2> worlds{std::make_unique<World>(false),
                                               std::make_unique<World>(true)};
  std::array<std::vector<Handle>, 2> loose, walkers;
  for (int k = 0; k < 2; ++k) {
    auto &w = *worlds[k];
    street(w, 50, false);
    const Cuboid patch{{-30, -20, 0}, {30, 20, .05f}};
    w.place(sp::import_geometry(w.scene.space, Mesh(std::span(&patch, 1)).source()).geometry, {}, 0,
            sp::Motion::Static, true);
    std::uniform_real_distribution<float> unit(0, 1);
    for (int i = 0; i < 500; ++i) {
      const int shop = i % 40;
      const float side = shop < 20 ? 1 : -1, x0 = X_START + SHOP_W * float(shop % 20);
      const Vec3 at =
          i < 250 ? Vec3{x0 + 2 + 12 * unit(w.rng), side * (FRONT_Y + 2 + 6 * unit(w.rng)),
                         1 + 2 * unit(w.rng)}
                  : Vec3{-150 + 300 * unit(w.rng), -40 + 80 * unit(w.rng), 1 + 2 * unit(w.rng)};
      loose[k].push_back(w.item({.3f, .3f, .3f}, at, sp::Motion::Dynamic));
    }
    for (int i = 0; i < 300; ++i)
      walkers[k].push_back(
          w.scene.character({-28 + 56 * unit(w.rng), -18 + 36 * unit(w.rng), .05f}));
    w.scene.wait_navigation();
    w.finish();
  }
  std::array<std::vector<double>, 2> step;
  for (int t = 0; t < samples; ++t)
    for (int k = 0; k < 2; ++k) {
      auto &w = *worlds[k];
      std::vector<sp::MoveRequest> moves;
      for (std::size_t i = 0; i < walkers[k].size(); ++i) {
        const float x = (i + t / 100) % 2 ? 28.f : -28.f;
        moves.push_back({walkers[k][i],
                         std::uint64_t(1 + i + 1000 * (t / 100)),
                         sp::PointGoal{{x, -18 + 36 * float(i) / 300, .05f}, .3f},
                         {}});
      }
      // Loose boxes are lifted every 2 s so they keep falling onto shelves and street.
      if (t % 40 == 0)
        for (auto h : loose[k]) {
          auto p = w.scene.objects.position[h.slot()];
          p.z += 2;
          sp::set_pose(w.scene.space, identity(w.scene.objects), transforms(w.scene.objects), h,
                       {p, {}});
        }
      step[k].push_back(time_us([&] { w.scene.tick(moves); }));
    }
  report("step: K=50 street, 300 walkers, 500 loose boxes kept falling, half inside shops", step,
         "us");
  for (std::size_t movers : {100, 1000}) {
    std::array<std::vector<double>, 2> moved;
    for (int t = 0; t < 40; ++t)
      for (int k = 0; k < 2; ++k) {
        auto &w = *worlds[k];
        moved[k].push_back(time_us([&] {
                             for (std::size_t i = 0; i < movers; ++i) {
                               const auto h = w.goods[i];
                               auto p = w.scene.objects.position[h.slot()];
                               p.x += t % 2 ? .01f : -.01f;
                               sp::set_pose(w.scene.space, identity(w.scene.objects),
                                            transforms(w.scene.objects), h, {p, {}});
                             }
                           }) /
                           double(movers));
      }
    report(
        ("scripts move " + std::to_string(movers) + " static things in shops each tick, per move")
            .c_str(),
        moved, "us");
  }
  std::array<std::vector<double>, 2> burst, carried, removed;
  for (int k = 0; k < 2; ++k) {
    auto &w = *worlds[k];
    std::uniform_real_distribution<float> unit(0, 1);
    burst[k].push_back(time_us([&] {
      for (int i = 0; i < 2000; ++i)
        w.item({.2f, .2f, .2f},
               {X_START + 1 + 14 * unit(w.rng), FRONT_Y + 1 + 18 * unit(w.rng), .1f});
    }));
    carried[k].push_back(time_us([&] {
      sp::set_pose(w.scene.space, identity(w.scene.objects), transforms(w.scene.objects),
                   w.shops[0], {{0, .01f, 0}, {}});
    }));
    std::vector<sp::RelationChange> changes;
    removed[k].push_back(time_us([&] {
      sp::remove(w.scene.space, identity(w.scene.objects), w.shops[1], parents(w.scene.objects),
                 space_flags(w.scene.objects), w.scene.relations, changes);
    }));
  }
  report("construction burst: 2,000 things placed in one shop at once, total", burst, "us");
  report("a shop holding 2,050 things moved 1 cm", carried, "us");
  report("a shop holding 50 things removed", removed, "us");
  std::array<std::vector<double>, 2> fitout;
  std::array<std::vector<std::vector<double>>, 2> settle;
  for (int k = 0; k < 2; ++k) {
    World w(k == 1);
    w.observer = w.scene.character({0, 0, 0});
    w.scene.space_state.lights = observe::Lights(8);
    fitout[k].push_back(time_us([&] { street(w, 200, false); }));
    for (int t = 0; t < 8; ++t) {
      w.scene.tick();
      std::vector<double> looks;
      for (int i = 0; i < 20; ++i)
        looks.push_back(look(w, {-150 + 15.f * float(i), 46, 1.6f}, {0, 1, 0}, settings).scan);
      settle[k].push_back(looks);
    }
  }
  report("fit-out: 40 shops and 8,000 things placed at once, total", fitout, "us");
  std::printf("  looks from the pavement on each tick after the fit-out, p50 us:\n");
  for (int k = 0; k < 2; ++k) {
    std::printf("  %-14s", k ? "interiors" : "no interiors");
    for (const auto &looks : settle[k])
      std::printf(" %7.0f", percentile(looks, .5));
    std::printf("\n");
  }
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
  const std::string only = argc > 2 ? argv[2] : "";
  auto along = [](float y) {
    return [y](int i) { return Vec3{-150 + 300.f * float(i % 200) / 200, y, 1.6f}; };
  };
  auto when = [&](const std::string &name) { return only.empty() || name.find(only) == 0; };
  for (int k : {50, 200}) {
    const auto label = "street K=" + std::to_string(k);
    auto build = [k](World &w) { street(w, k, false); };
    if (when(label + " pavement"))
      run((label + " pavement, eye 4 m from the shop fronts").c_str(), build, along(46), {0, 1, 0},
          settings, samples);
    if (when(label + " mid"))
      run((label + " mid-street").c_str(), build, along(0), {0, 1, 0}, settings, samples);
    if (when(label + " inside"))
      run((label + " inside a shop").c_str(), build,
          [](int i) { return Vec3{X_START + SHOP_W * float(i % 20) + 8, FRONT_Y + 5, 1.6f}; },
          {0, 1, 0}, settings, samples);
    if (when(label + " doorway"))
      run((label + " doorway, eye 2 m out from a door looking in").c_str(), build,
          [](int i) { return Vec3{X_START + SHOP_W * float(i % 20) + 3.6f, FRONT_Y - 2, 1.6f}; },
          {0, 1, 0}, settings, samples);
  }
  auto glass = [](World &w) { street(w, 200, true); };
  if (when("glass pavement"))
    run("glass fronts K=200 pavement", glass, along(46), {0, 1, 0}, settings, samples);
  if (when("glass mid"))
    run("glass fronts K=200 mid-street", glass, along(0), {0, 1, 0}, settings, samples);
  auto around = [](float distance) {
    return [distance](int i) {
      const float a = 6.2831853f * float(i % 60) / 60;
      return Vec3{distance * std::cos(a), distance * std::sin(a), 1.6f};
    };
  };
  for (bool canopies : {false, true})
    for (int k : {50, 200}) {
      const auto label =
          std::string("market ") + (canopies ? "canopies" : "open") + " K=" + std::to_string(k);
      auto build = [k, canopies](World &w) { market(w, k, canopies); };
      if (when(label + " centre"))
        run((label + " centre").c_str(), build, around(3), {1, 0, 0}, settings, samples);
      if (when(label + " edge"))
        run((label + " edge, 35 m out").c_str(), build, around(35), {-1, 0, 0}, settings, samples);
      if (when(label + " far"))
        run((label + " 100 m out").c_str(), build, around(100), {-1, 0, 0}, settings, samples);
    }
  if (when("garden"))
    run("garden of 8,000 plants, eye at the centre", garden, around(2), {1, 0, 0}, settings,
        samples);
  if (when("buildings"))
    run("300 empty buildings within 250 m", buildings, around(2), {1, 0, 0}, settings, samples);
  if (when("closets"))
    run("200 closets of 10 things within 60 m", closets, around(1.5f), {1, 0, 0}, settings,
        samples);
  if (when("upkeep"))
    upkeep(samples, settings);
  if (when("crowd"))
    run(
        "crowd, 150 standing people within 60 m, eye mid-street", crowd,
        [](int i) { return Vec3{-2 + 4.f * float(i % 50) / 50, 0, 1.6f}; }, {0, 1, 0}, settings,
        samples);
} catch (const std::exception &e) {
  std::fprintf(stderr, "%s\n", e.what());
  return 1;
}
