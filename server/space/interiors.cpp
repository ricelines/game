#include "private.hpp"

#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseQuery.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace amber::space {
namespace {
// Statics inside interiors live in broadphase tree 3 (private.hpp).
class OutsideTrees final : public JPH::BroadPhaseLayerFilter {
  bool ShouldCollide(JPH::BroadPhaseLayer tree) const override { return tree.GetValue() != 3; }
} const outside_trees;
class StaticTrees final : public JPH::BroadPhaseLayerFilter {
  bool ShouldCollide(JPH::BroadPhaseLayer tree) const override {
    return tree.GetValue() == 0 || tree.GetValue() == 3;
  }
} const static_trees;
const JPH::SpecifiedBroadPhaseLayerFilter inside_tree{JPH::BroadPhaseLayer(3)};

float dot(Vec3 a, Vec3 b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}
Bounds box_of(std::span<const Vec3, 8> corners) {
  Bounds result{corners[0], corners[0]};
  for (auto p : corners) {
    result.min = {std::min(result.min.x, p.x), std::min(result.min.y, p.y),
                  std::min(result.min.z, p.z)};
    result.max = {std::max(result.max.x, p.x), std::max(result.max.y, p.y),
                  std::max(result.max.z, p.z)};
  }
  return result;
}
std::array<Vec3, 8> corners(Bounds b) {
  std::array<Vec3, 8> result;
  for (int i = 0; i < 8; ++i)
    result[i] = {i & 1 ? b.max.x : b.min.x, i & 2 ? b.max.y : b.min.y, i & 4 ? b.max.z : b.min.z};
  return result;
}
// The box around a world box in a pose's local frame, and the reverse.
Bounds local_box(Pose pose, Bounds world) {
  auto points = corners(world);
  for (auto &p : points)
    p = relative(pose, {p, {}}).position;
  return box_of(points);
}
Bounds world_box(Pose pose, Bounds local) {
  auto points = corners(local);
  for (auto &p : points)
    p = compose(pose, {p, {}}).position;
  return box_of(points);
}
const Geometry *geometry_of(const Space::Native &n, const Mirror &body) {
  const auto id = body.spec.geometry;
  return id && id < n.geometries.size() ? n.geometries[id].get() : nullptr;
}
std::vector<JPH::BodyID> bodies_in(const Space::Native &n, Bounds box,
                                   const JPH::BroadPhaseLayerFilter &trees) {
  JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> found;
  n.physics.GetBroadPhaseQuery().CollideAABox({jv(box.min), jv(box.max)}, found, trees);
  return {found.mHits.begin(), found.mHits.end()};
}
bool solid_static(const Space::Native &n, const Mirror &body) {
  return !body.character && body.spec.motion == Motion::Static && body.spec.collision_solid &&
         !n.compound_parent.contains(body.spec.object.bits);
}
bool within(Bounds inner, Bounds outer) {
  return inner.min.x >= outer.min.x && inner.min.y >= outer.min.y && inner.min.z >= outer.min.z &&
         inner.max.x <= outer.max.x && inner.max.y <= outer.max.y && inner.max.z <= outer.max.z;
}
struct Room {
  std::uint32_t index;
  float volume;
};
// The smallest room of a building that holds the box, shrunk by one cell so a
// thing resting on the floor or against a wall counts.
std::optional<Room> holding_room(const Geometry &geometry, Pose pose, Bounds box) {
  std::optional<Room> best;
  const auto local = local_box(pose, box);
  const auto mid = (local.min + local.max) * .5f;
  for (std::uint32_t room = 0; room < geometry.interiors.size(); ++room) {
    const auto &interior = geometry.interiors[room];
    if (best && interior.volume >= best->volume)
      continue;
    const Vec3 margin{interior.cell, interior.cell, interior.cell};
    const auto low = local.min + margin, high = local.max - margin;
    const Bounds shrunk{
        {std::min(low.x, mid.x), std::min(low.y, mid.y), std::min(low.z, mid.z)},
        {std::max(high.x, mid.x), std::max(high.y, mid.y), std::max(high.z, mid.z)}};
    if (interior.covers(shrunk))
      best = Room{room, interior.volume};
  }
  return best;
}
BodyOwners::Row *row_of(Space::Native &n, Handle object) {
  const auto found = n.bodies.find(object.bits);
  return found == n.bodies.end() ? nullptr : n.handles.row(found->second.body);
}
// Puts a static body in a building's room, or outside with no building, keeping
// each building's count of what it holds.
void place(Space::Native &n, BodyOwners::Row &row, const Mirror &body, Handle building,
           std::uint32_t room) {
  if (row.building != building) {
    if (auto *before = row_of(n, row.building); before && before->held)
      --before->held;
    if (auto *after = row_of(n, building))
      ++after->held;
  }
  row.building = building;
  row.room = room;
  if (!solid_static(n, body))
    return;
  auto &bodies = n.physics.GetBodyInterface();
  const JPH::ObjectLayer wanted = building ? 5 : 0;
  if (bodies.GetObjectLayer(body.body) == wanted)
    return;
  bodies.SetObjectLayer(body.body, wanted);
  if (building && std::has_single_bit(++n.interior_moves))
    n.physics.OptimizeBroadPhase();
}
void sort_one(Space::Native &n, Mirror &body) {
  auto *row = n.handles.row(body.body);
  if (!row)
    return;
  row->encloses = building(n, body) != nullptr;
  Handle chosen;
  std::optional<Room> best;
  if (solid_static(n, body)) {
    const auto box = n.world_bounds(body);
    for (auto id : bodies_in(n, box, static_trees)) {
      const auto *other = n.handles.row(id);
      if (!other || !other->encloses || other->owner == body.spec.object)
        continue;
      const auto found = n.bodies.find(other->owner.bits);
      if (found == n.bodies.end() || found->second.body != id)
        continue;
      const auto *geometry = building(n, found->second);
      if (!geometry)
        continue;
      if (auto room = holding_room(*geometry, found->second.pose, box);
          room && (!best || room->volume < best->volume)) {
        best = room;
        chosen = other->owner;
      }
    }
  }
  place(n, *row, body, chosen, best ? best->index : 0);
}
// Can a line from the eye through the opening's sphere reach the thing's sphere?
// The angle between their centers must be within the sum of their angular radii.
bool through(Vec3 eye, Vec3 opening, float opening_radius, Vec3 thing, float thing_radius) {
  const auto a = opening - eye, b = thing - eye;
  const float da = a.length(), db = b.length();
  if (da <= opening_radius || db <= thing_radius)
    return true;
  const float sin_a = opening_radius / da, sin_b = thing_radius / db;
  const float cos_a = std::sqrt(1 - sin_a * sin_a), cos_b = std::sqrt(1 - sin_b * sin_b);
  return dot(a, b) >= (cos_a * cos_b - sin_a * sin_b) * da * db;
}
// The box around the part of the cone from the eye through the opening's sphere
// that lies between the opening and `far` from the eye.
Bounds cone_box(Vec3 eye, Vec3 opening, float opening_radius, float far) {
  const auto axis = opening - eye;
  const float d = axis.length();
  const auto u = axis * (1 / d);
  const float sin_a = opening_radius / d, tan_a = sin_a / std::sqrt(1 - sin_a * sin_a);
  Bounds box{{INFINITY, INFINITY, INFINITY}, {-INFINITY, -INFINITY, -INFINITY}};
  for (const float t : {d - opening_radius, std::max(far, d)}) {
    const auto center = eye + u * t;
    const float r = t * tan_a;
    const Vec3 half{r * std::sqrt(std::max(0.f, 1 - u.x * u.x)),
                    r * std::sqrt(std::max(0.f, 1 - u.y * u.y)),
                    r * std::sqrt(std::max(0.f, 1 - u.z * u.z))};
    box.min = {std::min(box.min.x, center.x - half.x), std::min(box.min.y, center.y - half.y),
               std::min(box.min.z, center.z - half.z)};
    box.max = {std::max(box.max.x, center.x + half.x), std::max(box.max.y, center.y + half.y),
               std::max(box.max.z, center.z + half.z)};
  }
  return box;
}
Bounds intersect(Bounds a, Bounds b) {
  return {{std::max(a.min.x, b.min.x), std::max(a.min.y, b.min.y), std::max(a.min.z, b.min.z)},
          {std::min(a.max.x, b.max.x), std::min(a.max.y, b.max.y), std::min(a.max.z, b.max.z)}};
}
bool empty(Bounds b) {
  return b.min.x > b.max.x || b.min.y > b.max.y || b.min.z > b.max.z;
}
float distance(Vec3 p, Bounds b) {
  const Vec3 q{std::clamp(p.x, b.min.x, b.max.x), std::clamp(p.y, b.min.y, b.max.y),
               std::clamp(p.z, b.min.z, b.max.z)};
  return (q - p).length();
}
} // namespace

const Geometry *building(const Space::Native &n, const Mirror &body) {
  const auto *geometry = geometry_of(n, body);
  if (!geometry || geometry->interiors.empty() || body.body.IsInvalid() || body.character ||
      body.spec.motion != Motion::Static || !body.spec.collision_solid ||
      !body.compound_parts.empty() || body.spec.surface.transmission != 0)
    return nullptr;
  return geometry;
}
bool Interior::contains(Vec3 p) const {
  const auto at = (p - bounds.min) * (1 / cell);
  const std::array<float, 3> c{std::floor(at.x), std::floor(at.y), std::floor(at.z)};
  for (int axis = 0; axis < 3; ++axis)
    if (!(c[axis] >= 0 && c[axis] < float(size[axis])))
      return false;
  const auto bit = (std::size_t(c[2]) * size[1] + std::size_t(c[1])) * size[0] + std::size_t(c[0]);
  return bits[bit / 8] >> (bit % 8) & 1;
}
bool Interior::covers(Bounds local) const {
  const auto low = (local.min - bounds.min) * (1 / cell),
             high = (local.max - bounds.min) * (1 / cell);
  const std::array<float, 3> lo{std::floor(low.x), std::floor(low.y), std::floor(low.z)},
      hi{std::floor(high.x), std::floor(high.y), std::floor(high.z)};
  for (int axis = 0; axis < 3; ++axis)
    if (!(lo[axis] >= 0 && hi[axis] < float(size[axis])))
      return false;
  for (auto z = std::size_t(lo[2]); z <= std::size_t(hi[2]); ++z)
    for (auto y = std::size_t(lo[1]); y <= std::size_t(hi[1]); ++y)
      for (auto x = std::size_t(lo[0]); x <= std::size_t(hi[0]); ++x) {
        const auto bit = (z * size[1] + y) * size[0] + x;
        if (!(bits[bit / 8] >> (bit % 8) & 1))
          return false;
      }
  return true;
}

std::vector<Interior> decode_interiors(std::span<const std::byte> bytes,
                                       std::span<const std::vector<InteriorOpening>> openings) {
  std::vector<Interior> result;
  if (bytes.empty() && openings.empty())
    return result;
  if (bytes.size() < 8 || std::memcmp(bytes.data(), "AMBINT01", 8) != 0)
    throw std::runtime_error("invalid AMBINT01 header");
  std::size_t at = 8;
  for (const auto &opening : openings) {
    if (bytes.size() - at < 28)
      throw std::runtime_error("truncated AMBINT01");
    std::array<float, 4> header;
    Interior interior;
    std::memcpy(header.data(), bytes.data() + at, sizeof(header));
    std::memcpy(interior.size.data(), bytes.data() + at + 16, sizeof(interior.size));
    at += 28;
    interior.cell = header[3];
    const auto cells = std::size_t(interior.size[0]) * interior.size[1] * interior.size[2];
    if (!(interior.cell > 0) || !cells ||
        cells / interior.size[0] / interior.size[1] != interior.size[2])
      throw std::runtime_error("invalid AMBINT01 grid");
    const auto length = (cells + 7) / 8;
    if (bytes.size() - at < length)
      throw std::runtime_error("truncated AMBINT01");
    interior.bits.resize(length);
    std::memcpy(interior.bits.data(), bytes.data() + at, length);
    at += length;
    interior.bounds.min = {header[0], header[1], header[2]};
    interior.bounds.max =
        interior.bounds.min +
        Vec3{float(interior.size[0]), float(interior.size[1]), float(interior.size[2])} *
            interior.cell;
    std::size_t count = 0;
    for (auto byte : interior.bits)
      count += std::popcount(byte);
    interior.volume = float(count) * interior.cell * interior.cell * interior.cell;
    interior.openings = opening;
    for (const auto &o : interior.openings)
      if (!(o.radius > 0))
        throw std::runtime_error("invalid interior opening");
    result.push_back(std::move(interior));
  }
  if (at != bytes.size())
    throw std::runtime_error("AMBINT01 does not match its openings");
  return result;
}

void sort_interiors(Space::Native &n, Handle object, Bounds old, Bounds current) {
  const auto it = n.bodies.find(object.bits);
  const Geometry *geometry = nullptr;
  if (it != n.bodies.end()) {
    sort_one(n, it->second);
    const auto *own = geometry_of(n, it->second);
    if (!own || own->interiors.empty())
      return;
    geometry = building(n, it->second);
  }
  // The object has interiors, or had them and is gone. Only what fits in its old
  // or new box can have been or be in it, and only its rooms changed: a thing
  // stays in it while one of its rooms still holds it, and moves into it when
  // its room is smaller than the one that held the thing before.
  const Bounds around{{std::min(old.min.x, current.min.x), std::min(old.min.y, current.min.y),
                       std::min(old.min.z, current.min.z)},
                      {std::max(old.max.x, current.max.x), std::max(old.max.y, current.max.y),
                       std::max(old.max.z, current.max.z)}};
  std::uint32_t held = 0;
  for (auto id : bodies_in(n, around, static_trees)) {
    auto *row = n.handles.row(id);
    if (!row || row->owner == object)
      continue;
    const auto found = n.bodies.find(row->owner.bits);
    if (found == n.bodies.end() || found->second.body != id)
      continue;
    auto &body = found->second;
    const auto box = n.world_bounds(body);
    if (!within(box, old) && !within(box, current))
      continue;
    const auto room = geometry && solid_static(n, body)
                          ? holding_room(*geometry, it->second.pose, box)
                          : std::nullopt;
    if (row->building == object) {
      if (room)
        place(n, *row, body, object, room->index);
      else
        sort_one(n, body);
    } else if (room) {
      const auto *before = row->building ? row_of(n, row->building) : nullptr;
      const auto holder = row->building ? n.bodies.find(row->building.bits) : n.bodies.end();
      const auto *held_by = holder == n.bodies.end() ? nullptr : building(n, holder->second);
      if (!before || !held_by || room->volume < held_by->interiors[row->room].volume)
        place(n, *row, body, object, room->index);
    }
    held += row->building == object;
  }
  if (auto *own = it == n.bodies.end() ? nullptr : n.handles.row(it->second.body))
    own->held = held;
}

void sight_candidates(const Space &space, IdentityRead identity, Vec3 eye, float radius,
                      QueryFilter filter, std::vector<Nearby> &out) {
  const auto &n = *space.native;
  std::vector<const Mirror *> buildings;
  near(space, identity, eye, radius, filter, outside_trees, out, &buildings);
  struct Opening {
    Vec3 center;
    float radius;
  };
  std::vector<Opening> usable;
  JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> found;
  // Buildings found inside are searched too: a kiosk in a hall has its own interiors.
  for (std::size_t next = 0; next < buildings.size(); ++next) {
    const auto &enclosing = *buildings[next];
    const auto *geometry = building(n, enclosing);
    // A building that holds nothing has nothing to show.
    if (const auto *own = n.handles.row(enclosing.body); !own || !own->held)
      continue;
    const auto local_eye = relative(enclosing.pose, {eye, {}}).position;
    for (std::uint32_t room = 0; room < geometry->interiors.size(); ++room) {
      const auto &interior = geometry->interiors[room];
      const auto room_box = world_box(enclosing.pose, interior.bounds);
      if (distance(eye, room_box) > radius)
        continue;
      const bool within = interior.contains(local_eye);
      found.Reset();
      usable.clear();
      if (within)
        n.physics.GetBroadPhaseQuery().CollideAABox({jv(room_box.min), jv(room_box.max)}, found,
                                                    inside_tree);
      else {
        float farthest = 0;
        for (auto corner : corners(room_box))
          farthest = std::max(farthest, (corner - eye).length());
        for (const auto &opening : interior.openings) {
          // An eye behind the opening's plane cannot look in through it.
          if (dot(local_eye - opening.center, opening.normal) < -opening.radius)
            continue;
          const auto center = compose(enclosing.pose, {opening.center, {}}).position;
          usable.push_back({center, opening.radius});
          const auto box = (center - eye).length() <= opening.radius
                               ? room_box
                               : intersect(room_box, cone_box(eye, center, opening.radius,
                                                              std::min(farthest, radius)));
          if (!empty(box))
            n.physics.GetBroadPhaseQuery().CollideAABox({jv(box.min), jv(box.max)}, found,
                                                        inside_tree);
        }
        // Openings whose cones overlap find the same body more than once.
        if (usable.size() > 1) {
          std::sort(found.mHits.begin(), found.mHits.end());
          found.mHits.erase(std::unique(found.mHits.begin(), found.mHits.end()), found.mHits.end());
        }
      }
      for (auto id : found.mHits) {
        const auto *row = n.handles.row(id);
        if (!row || row->building != enclosing.spec.object || row->room != room)
          continue;
        const auto h = row->owner;
        if (!identity.valid(h) || h == filter.ignore_a || h == filter.ignore_b ||
            std::ranges::find(filter.ignore, h) != filter.ignore.end())
          continue;
        const auto *rigid = n.physics.GetBodyLockInterfaceNoLock().TryGetBody(id);
        if (!rigid)
          continue;
        const Bounds b{av(rigid->GetWorldSpaceBounds().mMin),
                       av(rigid->GetWorldSpaceBounds().mMax)};
        const auto d = distance(eye, b);
        if (d > radius)
          continue;
        if (!within) {
          const auto center = (b.min + b.max) * .5f;
          const float reach = (b.max - b.min).length() * .5f;
          if (std::ranges::none_of(usable, [&](const Opening &o) {
                return through(eye, o.center, o.radius, center, reach);
              }))
            continue;
        }
        out.push_back({h, d, b});
        if (row->encloses)
          if (const auto inner = n.bodies.find(h.bits); inner != n.bodies.end())
            buildings.push_back(&inner->second);
      }
    }
  }
}
} // namespace amber::space
