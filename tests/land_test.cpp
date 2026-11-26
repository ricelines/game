#include "settings.hpp"
#include "space_fixture.hpp"
#include "step/start_private.hpp"
#include <iostream>
using namespace amber;
using testspace::require;
namespace {
void layout_and_pool() {
  const auto settings = read_settings(AMBER_CONFIG_PATH);
  perm::State permissions;
  space::State world(settings.space, settings.light_cell_m);
  auto land = settings.land;
  land.way_group = 1;
  land.street_width_m = 100;
  step::fill_pool(permissions, world, land);
  const auto &plots = permissions.plots.rows;
  require(plots.size() == 12, "one forage block creates three ways and eight lots");
  require(permissions.plots.by_owner.at(0) ==
              std::vector<PlotId>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
          "surveyed plots are owned by root");
  require(plots[1].kind == perm::PlotKind::Street &&
              plots[1].bounds == std::array<float, 4>{0, -50, 72, 50},
          "Street piece bounds");
  require(plots[2].kind == perm::PlotKind::Alley &&
              plots[2].bounds == std::array<float, 4>{0, 50, 8, 122},
          "alley bounds");
  require(plots[3].bounds == std::array<float, 4>{8, 114, 72, 122}, "back way bounds");
  require(plots[4].bounds == std::array<float, 4>{8, 50, 24, 82} &&
              plots[11].bounds == std::array<float, 4>{56, 82, 72, 114},
          "two rows of lots");
  require(plots[1].owner == 0 && plots[1].group == 1 && plots[1].preset == (6 | (1 << 8)) &&
              plots[4].preset == 2,
          "ways and lots have their specified rights");
  require(world.terrain == std::set<std::pair<std::int32_t, std::int32_t>>{{0, -1}, {0, 0}},
          "terrain covers every plot");
  const auto first = perm::plot_record(permissions.plots, permissions.grants, 4, land, 0);
  require(first["fronts"] == "street" && first["area_m2"] == 512 && first["port"] == 0,
          "lot record measures frontage, area and nearest port");
  for (PlotId id = 4; id <= 11; ++id)
    require(perm::plot_record(permissions.plots, permissions.grants, id, land, 0)["fronts"] ==
                (id <= 7 ? "street" : "back way"),
            "every surveyed lot fronts its row's street or back way, including alley corners");
  for (PlotId id = 4; id <= 7; ++id)
    perm::set_plot_owner(permissions.plots, id, 2);
  step::fill_pool(permissions, world, land);
  require(plots.size() == 23 && plots[12].bounds == std::array<float, 4>{-72, -50, 0, 50} &&
              plots[15].bounds == std::array<float, 4>{-64, 50, -48, 82},
          "next deficient Street pool surveys north before south and assigns ids in order");
  snap::Buffer bytes;
  snap::Output out{bytes};
  perm::write_players(out, permissions.players, permissions.ledger, permissions.plots,
                      permissions.groups);
  bytes.resize(out.adapter().writtenBytesCount());
  perm::State restored;
  restored.plots.cell_m = land.block_m;
  snap::Input in{bytes.data(), bytes.size()};
  perm::read_players(in, restored.players, restored.ledger, restored.plots, restored.groups);
  require(restored.plots.by_owner == permissions.plots.by_owner,
          "restore reconstructs each owner's plots");
  snap::check_complete(in);
  space::State rebuilt(settings.space, settings.light_cell_m);
  for (const auto &plot : restored.plots.rows)
    if (plot.id)
      space::ensure_terrain(rebuilt, plot.bounds);
  require(rebuilt.terrain == world.terrain, "restored plots rebuild the same terrain tiles");
}
void restored_land_follows_width() {
  const auto settings = read_settings(AMBER_CONFIG_PATH);
  perm::State permissions;
  space::State world(settings.space, settings.light_cell_m);
  ObjectState objects;
  step::State runtime;
  auto land = settings.land;
  land.street_width_m = 100;
  land.way_group = 1;
  step::survey_block(permissions, world, land, {0, 1});
  step::survey_block(permissions, world, land, {0, -1});
  perm::set_plot_owner(permissions.plots, 4, 2);
  const auto north = create(
      objects.objects,
      {.position = {16, 60, 0}, .rotation = {}, .model = 1, .owner = 2, .plot = 4, .parent = {}});
  const auto part = create(objects.objects, {.position = {16, 61, 2},
                                             .rotation = {},
                                             .model = 2,
                                             .owner = 2,
                                             .plot = 4,
                                             .parent = north});
  objects.parts.set(north.slot(), std::vector<lifecycle::NamedPart>{{"roof", part}});
  const auto south =
      create(objects.objects, {.position = {16, -60, 0}, .rotation = {}, .model = 1, .parent = {}});
  const auto entrance =
      create(objects.objects, {.position = {16, 49, 0}, .rotation = {}, .model = 1, .parent = {}});
  const auto station =
      create(objects.objects, {.position = {0, -6, 0}, .rotation = {}, .model = 1, .parent = {}});
  const auto stored =
      create(objects.objects, {.position = {16, 60, 0}, .rotation = {}, .model = 1, .parent = {}});
  permissions.players.rows.resize(3);
  permissions.players.rows[2].inventory.push_back(stored);
  step::Intent walking{};
  walking.id = 1;
  walking.goal = Vec3{18, 62, 0};
  runtime.intents.moving[north.bits] = walking;
  land.street_width_m = 48;
  require(step::apply_street_width(objects, permissions, runtime, land), "land width changes");
  require(permissions.plots.rows[4].bounds == std::array<float, 4>{8, 24, 24, 56},
          "front plot directly abuts narrowed Street");
  require(permissions.plots.rows[4].owner == 2, "relayout preserves ownership");
  require(perm::plot_at(permissions.plots, {16, 25, 0})->id == 4,
          "spatial index follows relocated plot");
  require(objects.objects.position[north.slot()].y == 34 &&
              objects.objects.position[part.slot()].y == 35 &&
              objects.objects.position[south.slot()].y == -34,
          "buildings, parts and southern objects move together");
  require(objects.objects.position[entrance.slot()].y == 23,
          "entrance fixtures follow their frontage onto the new Street edge");
  require(objects.objects.position[station.slot()].y == -6 &&
              objects.objects.position[stored.slot()].y == 60,
          "station and stored inventory stay in place");
  require(std::get<Vec3>(runtime.intents.moving[north.bits].goal).y == 36,
          "pending walking destination follows land");
  require(!step::apply_street_width(objects, permissions, runtime, land),
          "subsequent restart does not move land twice");
  land.street_width_m = 48;
  step::survey_block(permissions, world, land, {1, 1});
  require(perm::plot_at(permissions.plots, {80, 25, 0})->bounds[1] == 24,
          "new surveys use the same frontage");
}
void planned_routes_leave_room_for_large_sites() {
  const auto settings = read_settings(AMBER_CONFIG_PATH);
  auto land = settings.land;
  land.way_group = 1;
  perm::State permissions;
  space::State world(settings.space, settings.light_cell_m);
  step::fill_pool(permissions, world, land);
  const auto layout = nlohmann::json::parse(R"([
    {"kind":"lot", "bounds":[8,120,392,440]},
    {"kind":"alley", "bounds":[8,112,392,120]},
    {"kind":"alley", "bounds":[8,96,16,112]}
  ])");
  const auto start = permissions.plots.rows.size();
  try {
    auto detached = layout;
    detached.erase(2);
    step::survey_layout(permissions, world, land, detached);
    require(false, "a disconnected public way should be refused");
  } catch (const std::invalid_argument &) {
  }
  require(permissions.plots.rows.size() == start, "invalid layout added some parcels");
  const auto ids = step::survey_layout(permissions, world, land, layout);
  const auto large = perm::plot_facts(permissions.plots, ids.front(), land);
  require(large.fronts == "back way" && large.owner == 0 && large.auction_pool &&
              perm::plot_at(permissions.plots, {380, 427, 0})->id == large.id,
          "large parcel keeps public frontage and spans several survey cells");
  try {
    step::survey_layout(permissions, world, land, layout);
    require(false, "a survey should refuse to overwrite existing parcels");
  } catch (const std::invalid_argument &) {
  }
  for (PlotId id = 4; id <= 11; ++id)
    perm::set_plot_owner(permissions.plots, id, 2);
  step::fill_pool(permissions, world, land);
  require(permissions.plots.rows.size() > start + ids.size() &&
              perm::plot_at(permissions.plots, {380, 427, 0})->id == large.id,
          "large parcel neither counts as starter stock nor gets subdivided for it");
}
void terrain_supports_bodies_and_navigation() {
  testspace::Scene scene;
  space::add_terrain(scene.space_state, 0, 0);
  space::add_terrain(scene.space_state, 0, 0);
  const auto body = scene.character({10, 10, 1});
  for (int tick = 0; tick < 40; ++tick)
    scene.tick();
  require(std::abs(scene.objects.position[body.slot()].z) < .1f, "body stands on terrain at zero");
  react::State lighting({4096, 50, 5, 64});
  lighting.terms.by_name["base.outdoor_lux"] = 1;
  lighting.world_settings.values[1] = Value(120.0);
  require(space::illuminance(scene.space, identity(scene.objects), body, {10, 10, 1},
                             step::outdoor_lux(lighting), {}) == 120,
          "outdoor objects receive the world setting's 120 lux");
  scene.wait_navigation();
  const auto route = space::shortest_open(space::routes(scene.space_state, identity(scene.objects),
                                                        body, space::PointGoal{{20, 20, 0}, .1f}),
                                          {});
  require(route.status == space::PathStatus::Ready, "navigation crosses terrain");
  require(scene.result.contacts.empty(), "terrain has no object contact events");
}
} // namespace
int main() {
  try {
    layout_and_pool();
    restored_land_follows_width();
    planned_routes_leave_room_for_large_sites();
    terrain_supports_bodies_and_navigation();
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
