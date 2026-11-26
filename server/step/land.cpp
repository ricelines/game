#include "step.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace amber::step {
namespace {
using ParcelBounds = std::array<float, 4>;
using perm::PlotKind;

bool overlaps(const ParcelBounds &a, const ParcelBounds &b) {
  return a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3];
}
ParcelBounds off_street(float x0, float y0, float x1, float y1, int side) {
  return side < 0 ? ParcelBounds{x0, -y1, x1, -y0} : ParcelBounds{x0, y0, x1, y1};
}
ParcelBounds block_bounds(const perm::LandSettings &s, Block block) {
  const float x = block.i * s.block_m;
  const float y = s.street_width_m / 2 + (std::abs(block.j) - 1) * s.block_m;
  return off_street(x, y, x + s.block_m, y + s.block_m, block.j);
}
bool occupied(const perm::Plots &plots, const ParcelBounds &b) {
  return std::ranges::any_of(perm::plots_touching(plots, b),
                             [&](auto id) { return overlaps(b, plots.rows[id].bounds); });
}
PlotId add_plot(perm::Plots &plots, space::State &space, const perm::LandSettings &s, PlotKind kind,
                const ParcelBounds &bounds) {
  const bool way = kind != perm::PlotKind::Lot;
  const auto id = perm::add_plot(
      plots,
      {0, 0, way ? s.way_group : 0, way ? perm::Rights(6 | (1 << 8)) : 2, bounds, {}, kind, !way});
  space::ensure_terrain(space, bounds);
  return id;
}
std::unordered_set<std::uint64_t> stored_objects(const ObjectState &objects,
                                                 const perm::Players &players) {
  const auto ids = identity(objects.objects);
  std::unordered_set<std::uint64_t> stored;
  for (const auto &player : players.rows)
    for (const auto *goods : {&player.inventory, &player.mailbox})
      for (auto root : *goods)
        for (auto object : lifecycle::collect(objects.parts, ids, root))
          stored.insert(object.bits);
  return stored;
}
} // namespace
bool apply_street_width(ObjectState &objects_state, perm::State &permissions, State &step_state,
                        const perm::LandSettings &settings) {
  const float width = settings.street_width_m;
  auto &plots = permissions.plots;
  const auto street = std::ranges::find_if(
      plots.rows, [](const auto &p) { return p.id && p.kind == perm::PlotKind::Street; });
  if (street == plots.rows.end() || street->bounds[3] * 2 == width)
    return false;
  const float previous_half = street->bounds[3], half = width / 2;
  const auto displacement = [&](float y) {
    return y >= previous_half - settings.way_m    ? half - previous_half
           : y <= -previous_half + settings.way_m ? previous_half - half
                                                  : 0.0f;
  };
  auto &objects = objects_state.objects;
  const auto ids = identity(objects);
  const auto stored = stored_objects(objects_state, permissions.players);
  std::vector<Handle> visible;
  for (std::uint32_t slot = 1; slot < objects.model.size(); ++slot) {
    const auto root = ids.at(slot);
    if (!ids.valid(root) || stored.contains(root.bits))
      continue;
    visible.push_back(root);
    if (objects.parent[slot])
      continue;
    float offset = displacement(objects.position[slot].y);
    const auto plot = objects.plot[slot];
    if (plot && plots.rows[plot].kind != perm::PlotKind::Street)
      offset = (plots.rows[plot].bounds[1] + plots.rows[plot].bounds[3] > 0 ? 1 : -1) *
               (half - previous_half);
    // Positions are world-space, including parts; translate the assembly once.
    for (auto object : lifecycle::collect(objects_state.parts, ids, root))
      objects.position[object.slot()].y += offset;
  }
  for (auto &plot : plots.rows) {
    if (!plot.id)
      continue;
    if (plot.kind == perm::PlotKind::Street) {
      plot.bounds[1] = -half;
      plot.bounds[3] = half;
    } else {
      const float offset = (plot.bounds[1] + plot.bounds[3] > 0 ? 1 : -1) * (half - previous_half);
      plot.bounds[1] += offset;
      plot.bounds[3] += offset;
    }
  }
  perm::rebuild_plot_index(plots);
  perm::update_plots(objects, plots, visible, true);
  for (auto &[body, intent] : step_state.intents.moving) {
    (void)body;
    if (auto *goal = std::get_if<Vec3>(&intent.goal))
      goal->y += displacement(goal->y);
  }
  return true;
}
void survey_block(perm::State &perm, space::State &space, const perm::LandSettings &s,
                  Block block) {
  if (!block.j)
    throw std::invalid_argument("a land block cannot lie on the Street");
  perm.plots.cell_m = s.block_m;
  if (occupied(perm.plots, block_bounds(s, block)))
    return;
  const float x = block.i * s.block_m;
  const float y = s.street_width_m / 2 + (std::abs(block.j) - 1) * s.block_m;
  auto add = [&](perm::PlotKind kind, std::array<float, 4> bounds) {
    if (kind != PlotKind::Street)
      bounds = off_street(bounds[0], bounds[1], bounds[2], bounds[3], block.j);
    add_plot(perm.plots, space, s, kind, bounds);
  };
  const ParcelBounds street{x, -s.street_width_m / 2, x + s.block_m, s.street_width_m / 2};
  if (!occupied(perm.plots, street))
    add(PlotKind::Street, street);
  add(perm::PlotKind::Alley, {x, y, x + s.way_m, y + s.block_m});
  add(perm::PlotKind::Alley, {x + s.way_m, y + s.block_m - s.way_m, x + s.block_m, y + s.block_m});
  const auto depth = (s.block_m - s.way_m) / 2;
  for (int row = 0; row < 2; ++row)
    for (float front = s.way_m; front < s.block_m; front += s.lot_front_m)
      add(perm::PlotKind::Lot,
          {x + front, y + row * depth, x + front + s.lot_front_m, y + (row + 1) * depth});
}

std::vector<PlotId> survey_layout(perm::State &perm, space::State &space,
                                  const perm::LandSettings &s, const Json &rows) {
  if (!rows.is_array() || rows.empty() || rows.size() > s.survey_max_plots)
    throw std::invalid_argument("survey must contain between 1 and SURVEY_MAX_PLOTS plots");
  auto &plots = perm.plots;
  plots.cell_m = s.block_m;
  struct Parcel {
    PlotKind kind;
    ParcelBounds bounds;
    bool has_access = false;
  };
  std::vector<Parcel> plan;
  const auto half = s.street_width_m / 2;
  const auto minimum = s.lot_min_m;
  ParcelBounds extent{INFINITY, INFINITY, -INFINITY, -INFINITY};
  for (const auto &row : rows) {
    const auto kind = row.at("kind").get<std::string>();
    const auto &coordinates = row.at("bounds");
    if (!coordinates.is_array() || coordinates.size() != 4)
      throw std::invalid_argument("survey bounds must be [min x, min y, max x, max y]");
    ParcelBounds b{};
    for (std::size_t i = 0; i < b.size(); ++i) {
      const auto metres = coordinates[i].get<double>();
      b[i] = static_cast<float>(metres);
      if (!std::isfinite(b[i]) || b[i] != metres || std::floor(metres) != metres)
        throw std::invalid_argument("survey bounds must use whole metres");
    }
    if (b[2] - b[0] < minimum || b[3] - b[1] < minimum)
      throw std::invalid_argument("survey parcels must be at least LOT_MIN_M wide and deep");
    for (int i : {0, 1}) {
      extent[i] = std::min(extent[i], b[i]);
      extent[i + 2] = std::max(extent[i + 2], b[i + 2]);
      if (extent[i + 2] - extent[i] > s.survey_max_span_m)
        throw std::invalid_argument("survey exceeds SURVEY_MAX_SPAN_M");
    }
    PlotKind type;
    if (kind == "street") {
      type = PlotKind::Street;
      if (b[1] != -half || b[3] != half || std::fmod(b[0], s.block_m) || std::fmod(b[2], s.block_m))
        throw std::invalid_argument("Street pieces must span the Street and align with its grid");
    } else {
      if (kind == "alley")
        type = PlotKind::Alley;
      else if (kind == "lot")
        type = PlotKind::Lot;
      else
        throw std::invalid_argument("survey kind must be street, alley or lot");
      if (b[1] < half && b[3] > -half)
        throw std::invalid_argument("lots and alleys must lie outside the Street");
    }
    if (occupied(plots, b) ||
        std::ranges::any_of(plan, [&](const auto &p) { return overlaps(b, p.bounds); }))
      throw std::invalid_argument("survey parcels overlap");
    plan.push_back({type, b, perm::public_frontage(plots, b, minimum) != "none"});
  }
  if (plots.rows.size() == 1)
    for (auto &p : plan)
      if (p.kind == PlotKind::Street && p.bounds[0] <= 0 && p.bounds[2] > 0)
        p.has_access = true;
  // Growth may add junctions and bends, but every new public way must be reachable
  // without walking through someone else's lot.
  bool extended;
  do {
    extended = false;
    for (auto &p : plan)
      if (p.kind != perm::PlotKind::Lot && !p.has_access &&
          std::ranges::any_of(plan, [&](const auto &way) {
            return way.kind != perm::PlotKind::Lot && way.has_access &&
                   perm::shared_edge_m(p.bounds, way.bounds) >= minimum;
          })) {
        p.has_access = true;
        extended = true;
      }
  } while (extended);
  for (const auto &p : plan)
    if (!p.has_access &&
        (p.kind != perm::PlotKind::Lot || !std::ranges::any_of(plan, [&](const auto &way) {
           return way.kind != perm::PlotKind::Lot && way.has_access &&
                  perm::shared_edge_m(p.bounds, way.bounds) >= minimum;
         })))
      throw std::invalid_argument("every survey parcel must connect to the public ways");
  std::vector<PlotId> added;
  for (const auto &p : plan)
    added.push_back(add_plot(plots, space, s, p.kind, p.bounds));
  return added;
}

std::vector<Handle> assign_surveyed_plots(ObjectState &objects_state, const perm::State &perm,
                                          PlotId first) {
  if (first == perm.plots.rows.size())
    return {};
  // Terrain tiles can extend beyond the surveyed land. Include stationary
  // objects already standing there while leaving hidden inventory in storage.
  auto &objects = objects_state.objects;
  const auto ids = identity(objects);
  std::vector<Handle> arrived;
  for (std::uint32_t slot = 1; slot < objects.model.size(); ++slot) {
    const auto object = ids.at(slot);
    if (!ids.valid(object) || objects.plot[slot])
      continue;
    if (const auto *plot = perm::plot_at(perm.plots, objects.position[slot]);
        plot && plot->id >= first)
      arrived.push_back(object);
  }
  if (arrived.empty())
    return {};
  const auto stored = stored_objects(objects_state, perm.players);
  std::erase_if(arrived, [&](auto object) { return stored.contains(object.bits); });
  return perm::update_plots(objects, perm.plots, arrived, true);
}

void fill_pool(perm::State &perm, space::State &space, const perm::LandSettings &s) {
  const auto starter_area = s.lot_front_m * (s.block_m - s.way_m) / 2;
  const auto public_build = perm::Rights{1} << unsigned(perm::LandVerb::Build);
  perm.plots.cell_m = s.block_m;
  int distance = 0;
  for (;;) {
    std::size_t street = 0, back = 0;
    for (const auto &p : perm.plots.rows) {
      const auto &b = p.bounds;
      if (!p.auction_pool || (p.preset & public_build) ||
          (b[2] - b[0]) * (b[3] - b[1]) > starter_area)
        continue;
      const auto fronts = perm::public_frontage(perm.plots, b, s.lot_min_m);
      if (fronts == "street")
        ++street;
      else if (fronts != "none")
        ++back;
    }
    if (street >= s.pool_lots_min && back >= s.pool_lots_min)
      return;
    // The Street already supplies access to small plots. Leave the inland
    // frontier for layouts that can space routes to suit larger projects.
    bool added = false;
    for (; !added; ++distance)
      for (int side : {1, -1})
        for (int i : {distance, -distance - 1}) {
          const Block block{i, side};
          if (!added && !occupied(perm.plots, block_bounds(s, block))) {
            survey_block(perm, space, s, block);
            added = true;
          }
        }
    --distance;
  }
}
} // namespace amber::step
