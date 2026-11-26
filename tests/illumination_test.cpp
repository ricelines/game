#include "runtime_fixture.hpp"
#include "space_fixture.hpp"
#include "step/action_private.hpp"
#include "step/step.hpp"

#include <cmath>

namespace {
using namespace amber;
namespace bi = step;
namespace ob = observe;
namespace re = react;
using bi::Json;
using testspace::require;
void architect_solar_controls() {
  react::Terms terms;
  react::NativeActions actions;
  bi::declare_solar_clock(terms, actions);
  const auto &schema = actions.rows.at(terms.by_name.at("engine.solar_clock")).inputs_schema;
  for (const Json &invalid : {Json{{"hour", 24}}, Json{{"hour", -1}}, Json{{"paused", 1}},
                              Json{{"day_seconds", 0}}, Json{{"speed", 5}}})
    require(!bi::check_input(schema, invalid).empty(), "solar clock rejects invalid input");

  bi::SolarClock solar{0, 91., 120., false};
  bi::NativeCall call{{PlayerId{1}, 0, {}, {}}, {{"hour", 0}}, {}, 30, 20., {}};
  require(!bi::set_solar_clock(solar, call, false).reply.at("ok").get<bool>(),
          "an ordinary player cannot change the clock");
  call.request.caller = ScriptHolder{1, {}};
  require(!bi::set_solar_clock(solar, call, true).reply.at("ok").get<bool>() &&
              solar.anchor_step == 0,
          "a script cannot borrow the architect role");
  call.request.caller = PlayerId{1};
  auto edit = [&](Step now, Json args) {
    require(bi::check_input(schema, args).empty(), "solar action inputs match the declared schema");
    call.step = now;
    call.arguments = std::move(args);
    return bi::set_solar_clock(solar, call, true);
  };
  require(edit(30, {{"hour", 0}}).changed && solar.days_at(30, 20.) == 90.5 &&
              solar.sample_step(31, 20., 100) == 30 && solar.days_at(630, 20.) == 90.75,
          "set midnight on the same calendar date and advance to dawn");
  require(edit(630, {{"day_seconds", 60}}).changed && solar.days_at(630, 20.) == 90.75 &&
              solar.days_at(930, 20.) == 91.,
          "a running speed change preserves the phase and uses the new rate");
  require(edit(930, {{"paused", true}}).changed && solar.days_at(10000, 20.) == 91.,
          "pausing holds the entire solar calendar while simulation steps advance");
  require(edit(10000, {{"hour", 18.5}, {"day_seconds", 24}}).changed && solar.paused &&
              solar.sample_step(11000, 20., 100) == 10000,
          "a paused clock can be repositioned and retimed without starting it");
  require(!edit(11000, {{"hour", 18.5}}).changed,
          "repeating the same fractional hour while paused leaves the clock alone");
  const auto at_dusk = solar.days_at(11000, 20.);
  const auto status = edit(11000, Json::object());
  require(!status.changed && std::abs(status.reply.at("hour").get<double>() - 18.5) < 1e-10 &&
              status.reply.at("paused") == true && status.reply.at("day_seconds") == 24,
          "the clock reports its effective settings");
  require(edit(12000, {{"paused", false}}).changed && solar.days_at(12000, 20.) == at_dusk &&
              std::abs(edit(12120, Json::object()).reply.at("hour").get<double>() - .5) < 1e-10,
          "resuming advances from dusk across midnight at the selected rate");
}
void solar_calendar_and_daylight_watches() {
  const auto sun = [](double days) { return bi::solar_direction(days, 25.04); };
  const auto noon = sun(0);
  require(std::abs(noon.length() - 1) < 1e-6 && std::abs(noon.z - 0.906) < 0.001 && noon.y < 0 &&
              std::abs(noon.x) < 1e-6,
          "Kunming equinox noon is about 65 degrees high, due south");
  require(sun(.25).x < -.99 && sun(.5).z < -.9 && sun(.75).x > .99 && sun(1).z > .9,
          "a solar day passes sunset in the west, midnight, sunrise in the east and noon");
  require(sun(91).z > .99 && sun(274).z < .7 && sun(91.25).z > 0 && sun(274.25).z < 0,
          "Kunming summer has a higher noon and later sunset than winter");

  test_runtime::Fixture f;
  f.terms.rows[1].source = re::Source::Setting;
  f.world.daylight_term = 1;
  f.world.values[1] = Value(1.);
  f.instance_settings.columns.resize(2);
  f.instance_settings.columns[1].set(f.b.slot(), Value(.5));
  f.terms.by_name["base.outdoor_lux"] = 2;
  f.world.values[2] = Value(120.);
  auto script = f.add(R"(return {kind='instance', watches={'novel.heat'}, on={
    ['novel.heat']=function(self) self.state.daylight=self:setting('novel.heat') end}})");
  re::set_instances(f.installed, f.b, std::span(&script, 1), f.scripts);
  re::project_instance(f.triggers, f.installed, f.scripts, f.terms, f.b);
  f.baseline(f.b);
  const bi::Clock clock{.step = 100, .hz = 20};
  auto sample = [&](Vec3 direction, bool initializing = false) {
    re::DeferredEffects effects;
    bi::update_sun(f.react_state, f.values(), clock, direction, effects, initializing);
    std::size_t watches = 0;
    for (const auto &effect : effects.ordered)
      if (const auto *work = std::get_if<re::WatchWork>(&effect)) {
        require(work->source.subject == f.b && work->source.term == 1,
                "only the installed daylight watch needs waking");
        auto runs = f.changed(work->source);
        require(runs.size() == 1, "changed solar intensity invokes the real Luau watch");
        f.run(runs);
        ++watches;
      }
    return watches;
  };
  auto received = [&] {
    return std::get<double>(f.states.at({f.b, script}).values.at(std::string{"daylight"}));
  };
  require(sample(noon, true) == 1 && std::abs(received() - noon.z * .5) < 1e-6 &&
              bi::outdoor_lux(f.react_state) > 100,
          "restore updates a stale daylight answer and preserves local shade");
  require(sample({1, 0, 0}) == 1 && received() == 0 && bi::outdoor_lux(f.react_state) > 0,
          "diffuse twilight remains when horizontal solar collection reaches zero");
  require(sample(sun(.5)) == 0 && received() == 0 && bi::outdoor_lux(f.react_state) == 0,
          "both outdoor light and the consumer's effective setting reach zero at night");
  require(sample(sun(.55)) == 0 && sample(sun(.55), true) == 0,
          "night and a matching restored sample leave settled collectors asleep");
  require(sample(sun(1)) == 1 && received() > 0 && bi::outdoor_lux(f.react_state) > 100,
          "the next sunrise restores lighting and wakes the consumer");
}
void world_ambient_edits_refresh_lighting() {
  test_runtime::Fixture f;
  space::State space_state(testspace::settings(), 8);
  f.terms.rows[2].source = re::Source::Measured;
  f.terms.rows[2].measurement = re::MeasurementRole::Runtime;
  re::Term ambient;
  ambient.id = static_cast<TermId>(f.terms.rows.size());
  ambient.name = "base.outdoor_lux";
  ambient.source = re::Source::Setting;
  f.terms.rows.push_back(ambient);
  f.terms.by_name[ambient.name] = ambient.id;
  f.world.values[ambient.id] = Value(1.0);
  f.objects.position[f.b.slot()] = {0, 5, 0};
  testspace::Box box({1, 1, 2});
  const auto geometry = space::import_geometry(space_state.space, box.source());
  require(space::add(space_state.space, identity(f.objects), transforms(f.objects),
                     {f.b, geometry.geometry, space::Motion::Static, {}, 10, false, false, {}})
                  .status == space::Status::Ok,
          "world ambient test uses actual visible geometry");
  const auto watcher = f.add(R"(return {kind='model',watches={'novel.result'},
    on={['novel.result']=function(self)end}})");
  f.models.rows[1].script = watcher;
  re::project_model(f.triggers, f.models, f.scripts, f.terms, 1);
  f.baseline(f.b);
  auto &points = space_state.light_subscriptions;
  bi::sync_illuminance_reads(points, f.react_state, f.values(), f.scripts, transforms(f.objects), 2,
                             std::span(&f.b, 1), {.step = 10, .hz = 20});
  const auto sample = [&] {
    f.effects = {};
    bi::sample_illuminance(points, space_state.space, identity(f.objects), space_state.lights,
                           space_state.zones, f.runtime, bi::outdoor_lux(f.react_state), f.effects);
    return re::read(f.values(), f.b, 2, 10, 20).value.numeric();
  };
  const auto visible = [&] {
    const ob::Settings settings{30, 1.5f, 256, 1, .1f, .1, 40, 8, 40};
    const auto scan = ob::scan(f.objects_state, {f.a, {0, 0, 1}, {0, 1, 0}, 10}, {}, settings,
                               space_state, bi::outdoor_lux(f.react_state), 0);
    const auto found = std::ranges::find(scan.things, f.b, &ob::Seen::object);
    require(found != scan.things.end(), "the stationary object remains observable");
    return found->lit;
  };
  require(sample() == 1 && !visible(), "initial ambient reaches runtime sampling and observation");
  const auto edit = [&](double lux) {
    const std::array<std::string, 1> roles{"architect"};
    const perm::Players players;
    const bi::NativeCall call{
        {PlayerId{1}, 0, {}, {}}, {{"values", {{"base.outdoor_lux", lux}}}}, {}, 10, 20, {}};
    return bi::native_values(players, f.models, f.values(), f.react_state, {}, roles,
                             re::ValueAction::WorldSetting, call);
  };
  require(!edit(1).world_ambient_changed && ob::take_dirty(points).empty(),
          "repeating ambient must not invalidate settled illumination");
  const auto changed = edit(120);
  require(changed.reply.at("ok") && changed.world_ambient_changed,
          "actual architect edit did not identify the changed ambient");
  bi::invalidate_world_illumination(space_state);
  require(sample() == 120 && !f.effects.ordered.empty() && visible(),
          "stationary runtime samples and light-dependent observation retained the old ambient");
  require(!edit(120).world_ambient_changed, "unchanged ambient requested another global refresh");
}
void actual_lighting_watch_sampling() {
  test_runtime::Fixture f;
  space::State space_state(testspace::settings(), 8);
  auto &world = space_state.space;
  f.terms.rows[2].source = re::Source::Measured;
  f.terms.rows[2].measurement = re::MeasurementRole::Runtime;
  f.terms.rows[5].kind = re::Kind::Quantity;
  f.objects.position[f.a.slot()] = {30, 0, 1};
  f.objects.position[f.b.slot()] = {8, 4, 0};
  f.objects.position[f.c.slot()] = {0, 0, 1};
  testspace::Box wall({1, 2, 3});
  const auto shape = space::import_geometry(world, wall.source());
  require(
      space::add(world, identity(f.objects), transforms(f.objects),
                 {f.b, shape.geometry, space::Motion::Kinematic, {1, 0, 0}, 10, false, false, {}})
              .status == space::Status::Ok,
      "real illumination occluder");
  space_flags(f.objects).set(f.b.slot(), ScriptedMotion);
  ObjectInit init;
  init.model = 1;
  init.position = {30, 0, 0};
  const auto zone = create(f.objects, init);
  const auto zone_shape = space::sensor_box_geometry(world, {4, 4, 4});
  require(space::add_volume(world, identity(f.objects), transforms(f.objects),
                            {zone, zone_shape, {}, space::VolumeKind::Zone})
                  .status == space::Status::Ok,
          "actual ambient zone sensor");
  f.state(f.c, 1, 9000);
  f.state(zone, 5, 2);
  const auto watcher = f.add(R"(return {kind='model',watches={'novel.result'},
    on={['novel.result']=function(self)end}})");
  f.models.rows[1].script = watcher;
  re::project_model(f.triggers, f.models, f.scripts, f.terms, 1);
  f.baseline(f.a);
  auto &points = space_state.light_subscriptions;
  auto &lights = space_state.lights;
  auto &zones = space_state.zones;
  auto values = f.values();
  bi::IlluminationSources sources;
  f.models.rows.resize(4);
  f.objects.model[f.c.slot()] = 2;
  f.objects.model[zone.slot()] = 3;

  auto &assets = f.catalog_state.assets;
  for (ModelId id = 1; id <= 3; ++id) {
    f.models.rows[id].id = id;
    f.models.rows[id].asset = std::to_string(id);
    assets.rows[std::to_string(id)].manifest["bindings"] = nlohmann::json::object();
  }
  assets.rows["2"].manifest["bindings"]["light"] = {
      {"site", {0, 0, 0}}, {"intensity", "novel.heat"}, {"range", 40}};
  assets.rows["3"].manifest["bindings"]["zone"] = {{"ambient", "novel.ready"}, {"priority", 1}};
  auto install = [&](Handle object, Step now) {
    bi::register_illumination(sources, space_state, transforms(f.objects), f.catalog_state, values,
                              std::span(&object, 1), .1f,
                              amber::step::Clock{.step = now, .hz = 20});
  };
  install(f.c, 0);
  install(zone, 0);
  bi::sync_illuminance_reads(points, f.react_state, f.values(), f.scripts, transforms(f.objects), 2,
                             std::span(&f.a, 1), {.step = 0, .hz = 20});
  require(points.rows.size() == 1, "actual watched runtime term creates one sample point");
  auto sample = [&](Step now) {
    f.effects = {};
    bi::sample_illuminance(points, world, identity(f.objects), lights, zones, f.runtime, 1,
                           f.effects);
    return re::read(values, f.a, 2, now, 20).value.numeric();
  };
  auto near = [](double a, double b) { return std::abs(a - b) < .001; };
  require(near(sample(0), 12),
          "actual runtime lux combines authored ambient and inverse square light");
  require(!f.effects.ordered.empty(), "illumination publishes normal derived-fact watch effects");
  auto move_wall = [&](Vec3 position) {
    require(space::set_pose(world, identity(f.objects), transforms(f.objects), f.b, {position, {}})
                    .status == space::Status::Ok,
            "actual occluder move");
    space::StepResult physics;
    space::PhysicalRelations relations;
    space::step(world, f.objects_state, relations, 1, .05f, {}, physics);
    ob::dirty_geometry(points, lights, physics.dirty_bounds);
  };
  move_wall({8, 0, 0});
  require(near(sample(1), 2),
          "near-source occluder invalidates and shadows receiver three cells away");
  move_wall({8, 4, 0});
  require(near(sample(2), 12), "moving actual occluder away restores subscribed lux");
  const auto changed = [&](Handle object, TermId term, Step now) {
    const FactKey fact{object, term};
    bi::illumination_values_changed(sources, space_state, values, std::span(&fact, 1), now, 20);
  };
  const auto advance = [&](Step now) {
    bi::advance_illumination(sources, space_state, values, now, 20);
  };
  re::set_rate(f.react_state, f.terms.rows[1], f.c, -9000, 0, 9000, 0, 20, f.effects);
  install(f.c, 0);
  require(sources.running_lights.contains(f.c.bits),
          "restored active light process is indexed without needing a new state mutation");
  changed(f.c, 1, 0);
  advance(20);
  require(sources.running_lights.empty() && near(sample(20), 2),
          "terminal process sample publishes darkness before stopping periodic work");
  re::set_rate(f.react_state, f.terms.rows[1], f.c, 9000, 0, 9000, 20, 20, f.effects);
  changed(f.c, 1, 20);
  advance(30);
  require(!sources.running_lights.empty() && near(sample(30), 7),
          "reversing a clamped light process rearms visible sampling");
  advance(40);
  require(sources.running_lights.empty() && near(sample(40), 12), "positive terminal light sample");
  f.state(zone, 5, 20, 40);
  changed(zone, 5, 40);
  require(near(sample(40), 30), "live zone ambient state invalidates its real sensor region");
  re::set_rate(f.react_state, f.terms.rows[5], zone, 20, 0, 40, 40, 20, f.effects);
  install(zone, 40);
  require(sources.running_zones.contains(zone.bits),
          "restored or rebound ambient process is indexed from current binding");
  changed(zone, 5, 40);
  advance(60);
  require(sources.running_zones.empty() && near(sample(60), 50),
          "live ambient process samples its terminal bound and stops");
  std::vector<space::RelationChange> changes;
  space::PhysicalRelations relations;
  space::remove(world, identity(f.objects), zone, parents(f.objects), space_flags(f.objects),
                relations, changes);
  bi::retire_illumination(sources, lights, zones, points, world, std::span(&zone, 1));
  space::StepResult physics;
  space::step(world, f.objects_state, relations, 61, .05f, {}, physics);
  ob::dirty_geometry(points, lights, physics.dirty_bounds);
  require(near(sample(61), 11), "removing real ambient sensor restores world ambient");
  bi::retire_illuminance_reads(points, f.runtime, 2, std::span(&f.a, 1));
  require(points.rows.empty() && !f.runtime.values.contains({f.a, 2}),
          "retirement removes exact-generation subscription and runtime answer");
  const auto second = f.add(R"(return {kind='model', watches={'novel.result'},
    on={['novel.result']=function(self)end}})");
  f.models.rows[2].script = second;
  re::project_model(f.triggers, f.models, f.scripts, f.terms, 2);
  f.baseline(f.c);
  bi::sync_illuminance_reads(points, f.react_state, f.values(), f.scripts, transforms(f.objects), 2,
                             std::span(&f.c, 1), {.step = 61, .hz = 20});
  require(points.rows.contains({f.c.bits, 2}), "own runtime watch creates its actual sample point");
  f.models.rows[2].script = 0;
  re::project_model(f.triggers, f.models, f.scripts, f.terms, 2);
  bi::sync_illuminance_reads(points, f.react_state, f.values(), f.scripts, transforms(f.objects), 2,
                             std::span(&f.c, 1), {.step = 61, .hz = 20});
  require(points.rows.empty(), "removing own runtime watch removes its sample point");
}
void rule_lighting_tracks_current_applicability() {
  test_runtime::Fixture f;
  space::State space_state(testspace::settings(), 8);
  f.terms.rows[2].source = re::Source::Measured;
  f.terms.rows[2].measurement = re::MeasurementRole::Runtime;
  const auto local = f.add(R"(return {kind='instance',watches={'novel.result'},
    on={['novel.result']=function(self)end}})");
  re::set_instances(f.installed, f.c, std::span(&local, 1), f.scripts);
  re::project_instance(f.triggers, f.installed, f.scripts, f.terms, f.c);
  f.baseline(f.c);
  auto &points = space_state.light_subscriptions;
  const step::Clock clock{.step = 0, .hz = 20};
  const auto sync = [&](Handle object) {
    bi::sync_illuminance_reads(points, f.react_state, f.values(), f.scripts, transforms(f.objects),
                               2, std::span(&object, 1), clock);
  };
  const auto flag = [&](Handle object, bool value) {
    re::set_state(f.properties, f.processes, f.terms.rows[5], object, Value(value), 0, 20,
                  f.effects);
  };
  sync(f.c);
  flag(f.a, true);
  const auto rule = f.add(R"(return {kind='rule',applies_to={flag='novel.ready'},
    watches={'novel.result'},on={['novel.result']=function(self)end},
    tests={{when={steps=0},expect={subject='target',term='novel.result',equals=7}}}})");
  std::deque<re::BackgroundItem> background;
  re::update_rule(f.scripts, f.react_state, background, f.values(), rule, re::RuleMode::Enable, {},
                  f.effects);
  bi::refresh_illuminance_reads(points, f.react_state, f.values(), f.scripts, transforms(f.objects),
                                2, clock, true);
  require(points.rows.size() == 2 && points.rows.contains({f.a.bits, 2}) &&
              points.rows.contains({f.c.bits, 2}),
          "activating a light watch samples matching existing objects and keeps installed watches");
  bi::sample_illuminance(points, space_state.space, identity(f.objects), space_state.lights,
                         space_state.zones, f.runtime, 7, f.effects);
  require(re::read(f.values(), f.a, 2, 0, 20).value.numeric() == 7,
          "a newly applicable rule receives the current light measurement");
  flag(f.b, true);
  sync(f.b);
  flag(f.a, false);
  sync(f.a);
  require(points.rows.size() == 2 && points.rows.contains({f.b.bits, 2}) &&
              points.rows.contains({f.c.bits, 2}),
          "ordinary flag changes add and remove only the changed object's light sampling");
  re::update_rule(f.scripts, f.react_state, background, f.values(), rule, re::RuleMode::Disable, {},
                  f.effects);
  bi::refresh_illuminance_reads(points, f.react_state, f.values(), f.scripts, transforms(f.objects),
                                2, clock, false);
  require(points.rows.size() == 1 && points.rows.contains({f.c.bits, 2}),
          "disabling a world rule stops its sampling and preserves the installed instance watch");
}
} // namespace
int main() {
  try {
    architect_solar_controls();
    solar_calendar_and_daylight_watches();
    world_ambient_edits_refresh_lighting();
    actual_lighting_watch_sampling();
    rule_lighting_tracks_current_applicability();
    std::cout
        << "Actual geometry, light/ambient processes and runtime watch sampling checks passed.\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
