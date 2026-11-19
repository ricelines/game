#pragma once

#include <Jolt/Jolt.h>

#include "space.hpp"

#include <DetourCrowd.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/UnorderedSet.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/Shape/SubShapeIDPair.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <cassert>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace amber::space {
inline JPH::Vec3 jv(Vec3 v) {
  return {v.x, v.y, v.z};
}
inline Vec3 av(JPH::Vec3Arg v) {
  return {v.GetX(), v.GetY(), v.GetZ()};
}
inline JPH::Quat jq(Quat q) {
  return {q.x, q.y, q.z, q.w};
}
inline Quat aq(JPH::QuatArg q) {
  return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()};
}
inline Vec3 nav(Vec3 v) {
  return {v.x, v.z, -v.y};
}
inline Vec3 world(Vec3 v) {
  return {v.x, -v.z, v.y};
}
inline Pose compose(Pose a, Pose b) {
  return {a.position + av(jq(a.rotation) * jv(b.position)), aq(jq(a.rotation) * jq(b.rotation))};
}
inline Pose relative(Pose parent, Pose child) {
  auto inverse = jq(parent.rotation).Conjugated();
  return {av(inverse * jv(child.position - parent.position)), aq(inverse * jq(child.rotation))};
}
inline bool overlaps(Bounds a, Bounds b) {
  return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y &&
         a.min.z <= b.max.z && a.max.z >= b.min.z;
}
// A space a model encloses and where sight can enter it (S8.4), in model space:
// one bit per cell of edge `cell` over `bounds`.
struct Interior {
  Bounds bounds;
  float cell, volume;
  std::array<std::uint32_t, 3> size;
  std::vector<std::uint8_t> bits;
  std::vector<InteriorOpening> openings;
  bool contains(Vec3 local) const;
  // Every cell the box overlaps.
  bool covers(Bounds local) const;
};
struct Geometry {
  JPH::ShapeRefC mesh, hull;
  std::vector<Vec3> vertices;
  std::vector<int> indices;
  Bounds bounds;
  std::vector<Interior> interiors;
};
struct Mirror;
// The object that owns each native body, by Jolt body index, and for a static
// body the building and room whose interior holds it (S5.3); a stale or unused
// index owns nothing.
class BodyOwners {
public:
  struct Row {
    std::uint32_t id = 0;
    Handle owner, building;
    // The owner's mirror while this is the mirror's own body; null for query,
    // sensor and unbound bodies.
    Mirror *mirror = nullptr;
    std::uint32_t room = 0;
    // The body is a building: static, opaque and with interiors; and how many
    // static bodies its interiors hold.
    bool encloses = false;
    std::uint32_t held = 0;
  };
  const Row *row(JPH::BodyID id) const {
    const auto index = id.GetIndex();
    return index < rows.size() && rows[index].id == id.GetIndexAndSequenceNumber() &&
                   rows[index].owner
               ? &rows[index]
               : nullptr;
  }
  Row *row(JPH::BodyID id) { return const_cast<Row *>(std::as_const(*this).row(id)); }
  Handle find(JPH::BodyID id) const {
    const auto *found = row(id);
    return found ? found->owner : Handle{};
  }
  void set(JPH::BodyID id, Handle owner) {
    if (id.GetIndex() >= rows.size())
      rows.resize(id.GetIndex() + 1);
    auto &row = rows[id.GetIndex()] = Row{};
    row.id = id.GetIndexAndSequenceNumber();
    row.owner = owner;
  }
  void erase(JPH::BodyID id) {
    if (find(id))
      rows[id.GetIndex()] = {};
  }
  // Records where a mirror is stored, by its own body. A mirror that takes a
  // new body binds it; its old body is destroyed or unbound.
  void bind(Mirror &body);
  void unbind(JPH::BodyID id) {
    if (auto *found = row(id))
      found->mirror = nullptr;
  }
  // The mirror whose own body this is, without hashing the owner or reading
  // the mirror.
  Mirror *measured(JPH::BodyID id) const;

private:
  std::vector<Row> rows;
};
struct Mirror {
  struct MembershipPrediction {
    Step sampled = 0, due = 0;
    Vec3 center, velocity;
    std::uint64_t volumes = 0;
    bool reconcile_zones = true, containers_dirty = true;
  } membership;
  BodySpec spec;
  Pose pose;
  JPH::BodyID body;
  std::unique_ptr<JPH::CharacterVirtual> character;
  int agent = -1;
  std::uint64_t intent = 0;
  std::vector<Vec3> route;
  std::vector<TravelBoundary> forbidden;
  Bounds route_bounds;
  bool route_dirty = true;
  std::size_t waypoint = 0;
  float stuck_s = 0;
  // A grounded character with no intent on unmoving ground skips its update
  // until something wakes it (dirty_objects) or it is asked to move.
  bool resting = false;
  Vec3 last_goal;
  PathStatus path_status = PathStatus::NoSurface;
  std::optional<Pose> kinematic_start;
  std::vector<Handle> compound_parts;
  struct OwnGeometry {
    BodySpec spec;
    JPH::BodyID query_body;
  };
  std::optional<OwnGeometry> own_geometry;
};
inline void BodyOwners::bind(Mirror &body) {
  if (auto *found = row(body.body))
    found->mirror = &body;
}
inline Mirror *BodyOwners::measured(JPH::BodyID id) const {
  const auto *found = row(id);
  assert(!found || !found->mirror || found->mirror->body == id);
  return found ? found->mirror : nullptr;
}
struct Volume {
  VolumeSpec spec;
  Pose world;
  JPH::BodyID body;
};
struct NavInstance {
  std::shared_ptr<const Geometry> geometry;
  Pose pose;
  bool walkable;
};
struct NavJob {
  Tile tile;
  std::uint64_t revision;
  std::vector<NavInstance> instances;
};
struct NavResult {
  Tile tile;
  std::uint64_t revision;
  std::vector<unsigned char> bytes;
  std::string error;
};
// Object layers: 0 static, 1 moving, 2 sensor, 3 character inner body, 4 attached,
// non-solid and query bodies, 5 static inside an interior (S5.3).
// Broadphase trees: 0 static, 1 other bodies and sensors, 2 free characters'
// inner bodies, which the physics system pairs only with moving bodies, and 3
// statics inside interiors, which a look searches only through openings.
inline bool static_layer(JPH::ObjectLayer layer) {
  return layer == 0 || layer == 5;
}
class Layers final : public JPH::BroadPhaseLayerInterface {
public:
  JPH::uint GetNumBroadPhaseLayers() const override { return 4; }
  JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
    return JPH::BroadPhaseLayer(layer == 0 ? 0 : layer == 3 ? 2 : layer == 5 ? 3 : 1);
  }
};
// Sensors (layer 2) live in tree 1, so a sensor query searches only that tree.
inline const JPH::SpecifiedBroadPhaseLayerFilter sensor_tree{JPH::BroadPhaseLayer(1)};
class BroadFilter final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
  bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broad) const override {
    const auto tree = broad.GetValue();
    if (layer == 4)
      return false;
    if (layer == 2 || layer == 3)
      return tree == 1;
    if (tree == 2)
      return layer == 1;
    return !static_layer(layer) || tree == 1;
  }
};
class PairFilter final : public JPH::ObjectLayerPairFilter {
public:
  bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
    // Layer 4 (attached, non-solid and query bodies) pairs with nothing; sensors
    // (2) pair only with moving solid bodies (1). See add_volume.
    if (a == 4 || b == 4)
      return false;
    if (a == 2 || b == 2)
      return a == 1 || b == 1;
    return !(static_layer(a) && static_layer(b)) && !(a == 3 && b == 3);
  }
};
struct CachedContact : Contact {
  std::optional<VolumeKind> sensor;
};
struct Space::Native {
  Settings settings;
  Layers layers;
  BroadFilter broad_filter;
  PairFilter pair_filter;
  JPH::PhysicsSystem physics;
  JPH::TempAllocatorImpl temp;
  JPH::JobSystemSingleThreaded jobs;
  std::vector<std::shared_ptr<Geometry>> geometries{nullptr};
  std::shared_ptr<Geometry> terrain_geometry;
  std::unordered_map<std::uint64_t, Mirror> bodies;
  std::unordered_set<std::uint64_t> character_handles, logical_roots;
  // Sensor volumes by owner, at most one of each kind; a sensor body's handle
  // entry names its owner, so a body finds its volume without a search.
  std::unordered_map<std::uint64_t, std::vector<Volume>> volumes;
  std::unordered_map<std::uint64_t, Attachment> attachments;
  std::unordered_map<std::uint64_t, std::uint64_t> compound_parent;
  std::unordered_map<std::uint64_t, GeometryId> compound_geometry;
  std::vector<GeometryId> free_compound_geometry;
  // Open addressing keeps each step's inserts and clear free of node allocations.
  JPH::UnorderedSet<std::uint64_t> dirty_objects;
  std::vector<Bounds> dirty_bounds;
  std::vector<Contact> contacts;
  std::vector<RelationChange> zone_changes;
  // Buffers reused by near() and visibility() on the step thread; no result
  // lives in them between calls.
  struct SightHit {
    Handle object;
    float fraction, transmission;
  };
  std::vector<JPH::BodyID> near_bodies;
  std::vector<SightHit> sight_hits;
  BodyOwners handles;
  // Bodies moved into the interior tree so far; it is rebalanced at doublings, as
  // add() rebalances the others.
  std::size_t interior_moves = 0;
  struct Listener final : JPH::ContactListener {
    Native &state;
    std::map<JPH::SubShapeIDPair, CachedContact> pairs;
    explicit Listener(Native &n) : state(n) {}
    void add(const JPH::Body &, const JPH::Body &, const JPH::ContactManifold &, bool);
    void OnContactAdded(const JPH::Body &, const JPH::Body &, const JPH::ContactManifold &,
                        JPH::ContactSettings &) override;
    void OnContactPersisted(const JPH::Body &, const JPH::Body &, const JPH::ContactManifold &,
                            JPH::ContactSettings &) override;
    void OnContactRemoved(const JPH::SubShapeIDPair &) override;
  } listener;
  struct CharacterListener final : JPH::CharacterContactListener {
    Native &state;
    using Key = std::tuple<std::uint64_t, std::uint32_t, std::uint32_t>;
    std::map<Key, CachedContact> pairs;
    explicit CharacterListener(Native &n) : state(n) {}
    void add(const JPH::CharacterVirtual *, const JPH::CharacterContact &, bool);
    void OnContactAdded(const JPH::CharacterVirtual *, const JPH::CharacterContact &,
                        JPH::CharacterContactSettings &) override;
    void OnContactPersisted(const JPH::CharacterVirtual *, const JPH::CharacterContact &,
                            JPH::CharacterContactSettings &) override;
    void OnContactRemoved(const JPH::CharacterVirtual *, const JPH::BodyID &,
                          const JPH::SubShapeID &) override;
  } character_listener;
  dtNavMesh *mesh = nullptr;
  dtNavMeshQuery *query = nullptr;
  dtCrowd *crowd = nullptr;
  std::uint64_t revision = 0, geometry_revision = 0;
  struct Connectivity {
    std::uint64_t revision = std::numeric_limits<std::uint64_t>::max();
    std::unordered_map<dtPolyRef, std::uint32_t> labels;
    std::deque<dtPolyRef> frontier;
    std::uint32_t component = 0;
    int tile = 0, polygon = 0;
    bool complete = false;
  } connectivity;
  std::uint64_t volume_revision = 1;
  std::map<Tile, std::uint64_t> dirty_tiles, scheduled_tiles;
  std::mutex nav_mutex;
  std::condition_variable nav_condition;
  std::deque<NavJob> nav_jobs;
  std::deque<NavResult> nav_results;
  bool stopping = false;
  std::vector<std::thread> nav_workers;
  explicit Native(const Settings &);
  ~Native();
  Bounds world_bounds(const Mirror &) const;
  Bounds world_bounds(const Mirror &, Pose) const;
  void changed(Handle, Bounds old, Bounds current, bool navigation);
  void dirty_navigation(Bounds);
  void wake(Bounds);
};
void remove_volumes(Space::Native &, Handle owner);
const Volume *volume_of(const Space::Native &, JPH::BodyID);
const Volume *volume_of(const Space::Native &, Handle owner, VolumeKind);
NavResult build_tile(const NavJob &, const NavSettings &);
void start_navigation_workers(Space::Native &);
void stop_navigation_workers(Space::Native &);
bool travel_blocked(Vec3 from, Vec3 to, std::span<const TravelBoundary>);
void request_corner(Space::Native &, Mirror &);
void edge(Edges &, RelationKind, Handle, Handle, bool, std::vector<RelationChange> &);
void erase_edges(Edges &, RelationKind, Handle, std::vector<RelationChange> &);
OperationResult update_motion(Space::Native &, Mirror &, Motion);
JPH::ObjectLayer layer(Motion);
Bounds shape_bounds(const JPH::Shape *, Pose);
Bounds current_bounds(const Space::Native &, const Mirror &);
// near() over the broadphase trees the filter allows, also listing the bodies
// found that are buildings, when asked.
void near(const Space &, IdentityRead, Vec3, float radius_m, QueryFilter,
          const JPH::BroadPhaseLayerFilter &, std::vector<Nearby> &,
          std::vector<const Mirror *> *buildings = nullptr);
// The geometry of a static opaque body whose model has interiors; one that
// passes light hides nothing.
const Geometry *building(const Space::Native &, const Mirror &);
std::vector<Interior> decode_interiors(std::span<const std::byte>,
                                       std::span<const std::vector<InteriorOpening>>);
// Puts a static body in or out of the interior layer, and when the object has
// interiors, the static bodies around it too (S5.3).
void sort_interiors(Space::Native &, Handle object, Bounds old, Bounds current);
bool navigates(const Mirror &);
void native_pose(Space::Native &, Mirror &, Pose);
JPH::BodyID create_rigid(Space::Native &, const Mirror &, Motion);
void destroy_rigid(Space::Native &, JPH::BodyID);
void query_shape(Space::Native &, Mirror &, bool query);
void extract_native(Space::Native &, Handle);
void remove_compound_member(Space &, IdentityRead, SpaceFlags, Handle);
void flags_for(SpaceFlags, Handle, Motion, bool held = false);
void sensor_contact_changed(Space::Native &, const CachedContact &, bool added);
bool has_sensor_contact(const Space::Native &, const CachedContact &);
OperationResult can_release_occupants(const Space &, Handle, std::span<const Handle>,
                                      bool retiring_body, bool stay_static = false);
OperationResult release_occupants(Space &, IdentityRead, Handle, std::span<const Handle>,
                                  ParentWrite, SpaceFlags, PhysicalRelations &,
                                  std::vector<RelationChange> &, bool stay_static = false);
} // namespace amber::space
