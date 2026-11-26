#include "catalog/catalog.hpp"
#include "editing_private.hpp"

#include <algorithm>
#include <numbers>

namespace amber::step {
void declare_solar_clock(react::Terms &terms, react::NativeActions &native) {
  catalog::declare_native(
      native, terms, "engine.solar_clock",
      "As an architect, set local solar time in 24-hour decimal hours, pause or resume the sun, "
      "or change the length of a solar day in simulation seconds. Omitted fields keep their "
      "values.",
      "", false,
      {{"type", "object"},
       {"properties",
        {{"hour", {{"type", "number"}, {"minimum", 0}, {"exclusiveMaximum", 24}}},
         {"paused", {{"type", "boolean"}}},
         {"day_seconds", {{"type", "number"}, {"minimum", 1}}}}},
       {"additionalProperties", false},
       {"examples", Json::array({Json{{"hour", 18.5}, {"paused", false}, {"day_seconds", 7200}}})}},
      react::SolarAction::SetTime);
}
double SolarClock::days_at(Step step, double hz) const {
  return anchor_days + (paused ? 0. : double(step - anchor_step) / hz / day_seconds);
}
Step SolarClock::sample_step(Step step, double hz, Step interval) const {
  if (paused)
    return anchor_step;
  // On accelerated days, sample at least once per solar hour, down to one simulation step.
  const auto stride = static_cast<Step>(std::clamp(day_seconds * hz / 24., 1., double(interval)));
  return step - (step - anchor_step) % stride;
}
NativeCompletion set_solar_clock(SolarClock &solar, const NativeCall &call, bool architect) {
  using namespace editing::detail;
  try {
    player(call);
    if (!architect)
      throw PolicyDenied("architect", "world", "changing the solar clock requires an architect",
                         "ask an architect to change the solar clock");
    const auto days = solar.days_at(call.step, call.hz);
    const auto civil_day = std::floor(days + .5);
    const auto hour = (days + .5 - civil_day) * 24.;
    const auto &args = call.arguments;
    const auto new_hour = args.value("hour", hour);
    const auto new_days = new_hour == hour ? days : civil_day + new_hour / 24. - .5;
    const auto seconds = args.value("day_seconds", solar.day_seconds);
    const auto paused = args.value("paused", solar.paused);
    const bool changed = days != new_days || seconds != solar.day_seconds || paused != solar.paused;
    if (changed)
      solar = {call.step, new_days, seconds, paused};
    return result(changed, {{"hour", new_hour}, {"paused", paused}, {"day_seconds", seconds}});
  } catch (const std::exception &error) {
    return failed(error);
  }
}
// Step zero is local solar noon on the March equinox. Local solar time already
// includes longitude. A circular orbit is sufficient for a seasonal gameplay cycle.
Vec3 solar_direction(double elapsed_days, double latitude_degrees) {
  constexpr double rad = std::numbers::pi / 180;
  const double latitude = latitude_degrees * rad;
  const double hour = 2 * std::numbers::pi * std::fmod(elapsed_days, 1.);
  const double orbit = 2 * std::numbers::pi * std::fmod(elapsed_days, 365.2422) / 365.2422;
  const double sin_decl = std::sin(23.44 * rad) * std::sin(orbit);
  const double cos_decl = std::sqrt(1 - sin_decl * sin_decl);
  const double meridian = cos_decl * std::cos(hour);
  return {float(-cos_decl * std::sin(hour)),
          float(std::cos(latitude) * sin_decl - std::sin(latitude) * meridian),
          float(std::sin(latitude) * sin_decl + std::cos(latitude) * meridian)};
}
void update_sun(react::State &state, const react::ValueRead &values, const Clock &clock,
                Vec3 direction, react::DeferredEffects &effects, bool initializing) {
  auto &world = state.world_settings;
  const auto previous = std::max(0.f, world.sun_direction.z);
  world.sun_direction = direction;
  const auto daylight = std::max(0.f, direction.z);
  if ((!initializing && previous == daylight) || !world.daylight_term)
    return;
  // A newly installed rule may have no saved watch answer for this object yet.
  for (std::uint32_t slot = 1; slot < values.identity.model.size(); ++slot) {
    const FactKey fact{values.identity.at(slot), world.daylight_term};
    if (!values.identity.valid(fact.subject))
      continue;
    const auto previous_answer = state.watch_answers.find(fact);
    if (previous_answer == state.watch_answers.end()) {
      if (initializing ||
          react::dispatch(state.triggers, values, fact.subject, fact.term, clock.step, clock.hz)
              .empty())
        continue;
    } else if (std::get<react::Answer>(previous_answer->second) ==
               react::read(values, fact.subject, fact.term, clock.step, clock.hz)) {
      continue;
    }
    effects.ordered.emplace_back(react::WatchWork{fact, {}});
  }
  react::reconcile_priority(values, state,
                            {react::SettingKey::Scope::World, 0, world.daylight_term}, effects,
                            clock.step, clock.hz);
  if (initializing)
    return;
  if (const auto authored = world.values.find(world.daylight_term); authored != world.values.end())
    effects.ordered.emplace_back(react::EventWork{
        {}, {}, world.daylight_term, world.effective(world.daylight_term, authored->second), {}});
}
double outdoor_lux(const react::State &state) {
  const auto term = state.terms.by_name.find("base.outdoor_lux");
  if (term == state.terms.by_name.end())
    return 0;
  const auto value = state.world_settings.values.find(term->second);
  if (value == state.world_settings.values.end())
    return 0;
  // Diffuse sky light spans civil twilight (six degrees below the horizon) to zenith.
  const double twilight_depth = std::sin(6. * std::numbers::pi / 180.);
  const double diffuse = std::clamp(
      (state.world_settings.sun_direction.z + twilight_depth) / (1. + twilight_depth), 0., 1.);
  return value->second.numeric() * diffuse;
}
void invalidate_world_illumination(space::State &state) {
  for (const auto &[key, point] : state.light_subscriptions.rows) {
    (void)point;
    state.light_subscriptions.dirty.insert(key);
  }
}

namespace {
void dirty_light(observe::LightSubscriptions &points, const observe::Lights &lights,
                 Handle source) {
  const auto found = lights.rows.find(source.bits);
  if (found == lights.rows.end())
    return;
  const auto &light = found->second;
  observe::dirty_light(points, light.position, light.binding.radius_m);
}
void dirty_zone(observe::LightSubscriptions &points, const space::Space &world, Handle zone) {
  if (const auto bounds = space::volume_bounds(world, zone, space::VolumeKind::Zone))
    observe::dirty_points(points, std::span{&*bounds, 1});
}
const react::Process *process(const react::Processes &processes, Handle object, TermId term) {
  return term < processes.size() ? processes[term].get(object.slot()) : nullptr;
}
bool advances(const react::Process *p, Step now, double hz) {
  if (!p || p->rate == 0)
    return false;
  const auto value = react::process_value(*p, now, hz);
  return p->rate > 0 ? value < p->hi : value > p->lo;
}
double sampled(const react::ValueRead &values, Handle object, TermId term, Step now, double hz) {
  const auto answer = react::read(values, object, term, now, hz);
  return answer.present && answer.value.is_numeric() ? answer.value.numeric() : 0;
}
void light_changed(IlluminationSources &sources, amber::space::State &space_state,
                   const react::ValueRead &values, Handle object, TermId term, Step now,
                   double hz) {
  auto &lights = space_state.lights;
  auto &points = space_state.light_subscriptions;

  auto found = lights.rows.find(object.bits);
  if (found == lights.rows.end()) {
    sources.running_lights.erase(object.bits);
    return;
  }
  const auto value = sampled(values, object, term, now, hz);
  if (found->second.binding.intensity_cd != value) {
    found->second.binding.intensity_cd = value;
    dirty_light(points, lights, object);
  }
  if (advances(process(values.processes, object, term), now, hz))
    sources.running_lights.insert(object.bits);
  else
    sources.running_lights.erase(object.bits);
}
void zone_changed(IlluminationSources &sources, amber::space::State &space_state,
                  const react::ValueRead &values, Handle object, TermId term, Step now, double hz) {
  auto &world = space_state.space;

  auto &zones = space_state.zones;
  auto &points = space_state.light_subscriptions;

  auto *zone = zones.rows.get(object.slot());
  if (!zone || zone->zone != object) {
    sources.running_zones.erase(object.bits);
    return;
  }
  const auto value = sampled(values, object, term, now, hz);
  if (zone->ambient_lux != value) {
    zone->ambient_lux = value;
    dirty_zone(points, world, object);
  }
  if (advances(process(values.processes, object, term), now, hz))
    sources.running_zones.insert(object.bits);
  else
    sources.running_zones.erase(object.bits);
}
} // namespace
void register_illumination(IlluminationSources &sources, amber::space::State &space_state,
                           TransformRead transforms, const amber::catalog::State &catalog_state,
                           const react::ValueRead &values, std::span<const Handle> objects,
                           float source_radius, const amber::step::Clock &clock) {
  auto &world = space_state.space;
  const auto now = clock.step;
  const auto hz = clock.hz;

  auto &lights = space_state.lights;
  auto &zones = space_state.zones;
  auto &points = space_state.light_subscriptions;
  auto &models = catalog_state.models;
  auto &parameters = catalog_state.parameters;
  auto &assets = catalog_state.assets;

  for (const auto object : objects) {
    const auto &asset = assets.rows.at(catalog::resolve_asset(models, parameters,
                                                              values.identity.model[object.slot()],
                                                              values.params[object.slot()])
                                           .hash);
    dirty_light(points, lights, object);
    sources.lights.erase(object.bits);
    sources.running_lights.erase(object.bits);
    if (const auto role = net::light_binding(asset, values.terms, object, source_radius)) {
      const auto value = net::binding_value(role->intensity, object, values, now, hz);
      observe::set_light(lights,
                         {object, role->local_site, value, role->radius_m, role->source_radius_m},
                         transforms);
      if (const auto *term = std::get_if<TermRef>(&role->intensity)) {
        sources.lights.emplace(object.bits, term->id);
        if (advances(process(values.processes, object, term->id), now, hz))
          sources.running_lights.insert(object.bits);
      }
    } else
      observe::remove_light(lights, object);
    dirty_light(points, lights, object);
    dirty_zone(points, world, object);
    sources.zones.erase(object.bits);
    sources.running_zones.erase(object.bits);
    if (const auto role = net::zone_binding(asset, values.terms)) {
      observe::set_zone(zones, {object, net::binding_value(role->ambient, object, values, now, hz),
                                role->priority});
      if (const auto *term = std::get_if<TermRef>(&role->ambient)) {
        sources.zones.emplace(object.bits, term->id);
        if (advances(process(values.processes, object, term->id), now, hz))
          sources.running_zones.insert(object.bits);
      }
    } else
      observe::remove_zone(zones, object);
  }
}
void move_illumination(observe::Lights &lights, observe::LightSubscriptions &points,
                       TransformRead transforms, std::span<const Handle> objects) {
  for (auto object : objects) {
    dirty_light(points, lights, object);
    observe::move_light(lights, object, transforms);
    dirty_light(points, lights, object);
  }
}
void retire_illumination(IlluminationSources &sources, observe::Lights &lights,
                         observe::ZoneAmbients &zones, observe::LightSubscriptions &points,
                         const space::Space &world, std::span<const Handle> objects) {
  for (auto object : objects) {
    dirty_light(points, lights, object);
    dirty_zone(points, world, object);
    observe::remove_light(lights, object);
    observe::remove_zone(zones, object);
    sources.lights.erase(object.bits);
    sources.zones.erase(object.bits);
    sources.running_lights.erase(object.bits);
    sources.running_zones.erase(object.bits);
  }
}
void illumination_values_changed(IlluminationSources &sources, amber::space::State &space_state,
                                 const react::ValueRead &values, std::span<const FactKey> facts,
                                 Step now, double hz) {

  for (const auto fact : facts) {
    if (const auto found = sources.lights.find(fact.subject.bits);
        found != sources.lights.end() && found->second == fact.term)
      light_changed(sources, space_state, values, fact.subject, fact.term, now, hz);
    if (const auto found = sources.zones.find(fact.subject.bits);
        found != sources.zones.end() && found->second == fact.term)
      zone_changed(sources, space_state, values, fact.subject, fact.term, now, hz);
  }
}
void advance_illumination(IlluminationSources &sources, amber::space::State &space_state,
                          const react::ValueRead &values, Step now, double hz) {
  auto &world = space_state.space;

  auto &lights = space_state.lights;
  auto &zones = space_state.zones;
  auto &points = space_state.light_subscriptions;

  // Update only sources with a running process; dormant geometry costs no work.
  std::erase_if(sources.running_lights, [&](std::uint64_t bits) {
    const auto term = sources.lights.find(bits);
    const auto row = lights.rows.find(bits);
    if (term == sources.lights.end() || row == lights.rows.end())
      return true;
    const auto value = sampled(values, Handle{bits}, term->second, now, hz);
    if (row->second.binding.intensity_cd != value) {
      row->second.binding.intensity_cd = value;
      dirty_light(points, lights, Handle{bits});
    }
    return !advances(process(values.processes, Handle{bits}, term->second), now, hz);
  });
  std::erase_if(sources.running_zones, [&](std::uint64_t bits) {
    const auto term = sources.zones.find(bits);
    auto *row = zones.rows.get(Handle{bits}.slot());
    if (term == sources.zones.end() || !row || row->zone.bits != bits)
      return true;
    const auto value = sampled(values, Handle{bits}, term->second, now, hz);
    if (row->ambient_lux != value) {
      row->ambient_lux = value;
      dirty_zone(points, world, Handle{bits});
    }
    return !advances(process(values.processes, Handle{bits}, term->second), now, hz);
  });
}
void sync_illuminance_reads(observe::LightSubscriptions &points, const react::State &react_state,
                            const react::ValueRead &values, const catalog::Scripts &scripts,
                            TransformRead transforms, TermId illuminance,
                            std::span<const Handle> consumers, const Clock &clock) {
  for (auto object : consumers) {
    if (values.identity.valid(object) &&
        react::has_watch(react_state, values, scripts, {object, illuminance}, clock.step,
                         clock.hz)) {
      if (!points.rows.contains({object.bits, illuminance}))
        observe::subscribe(points, {object, transforms.position[object.slot()], illuminance});
    } else
      observe::unsubscribe(points, object, illuminance);
  }
}
void refresh_illuminance_reads(observe::LightSubscriptions &points, const react::State &react_state,
                               const react::ValueRead &values, const catalog::Scripts &scripts,
                               TransformRead transforms, TermId illuminance, const Clock &clock,
                               bool discover) {
  if (discover) {
    for (std::uint32_t slot = 1; slot < values.identity.model.size(); ++slot)
      if (values.identity.model[slot]) {
        const auto object = values.identity.at(slot);
        sync_illuminance_reads(points, react_state, values, scripts, transforms, illuminance,
                               std::span(&object, 1), clock);
      }
  } else {
    for (auto row = points.rows.begin(); row != points.rows.end();) {
      const auto point = (row++)->second;
      if (point.measured_term == illuminance)
        sync_illuminance_reads(points, react_state, values, scripts, transforms, illuminance,
                               std::span(&point.subject, 1), clock);
    }
  }
}
void move_illuminance_reads(observe::LightSubscriptions &points, TransformRead transforms,
                            TermId illuminance, std::span<const Handle> moved) {
  for (auto object : moved)
    if (points.rows.contains({object.bits, illuminance}))
      observe::subscribe(points, {object, transforms.position[object.slot()], illuminance});
}
void retire_illuminance_reads(observe::LightSubscriptions &points,
                              react::RuntimeMeasurements &measurements, TermId illuminance,
                              std::span<const Handle> objects) {
  for (auto object : objects) {
    observe::unsubscribe(points, object, illuminance);
    measurements.values.erase({object, illuminance});
  }
}
void sample_illuminance(observe::LightSubscriptions &points, const space::Space &world,
                        IdentityRead identity, const observe::Lights &lights,
                        const observe::ZoneAmbients &ambients,
                        react::RuntimeMeasurements &measurements, double world_lux,
                        react::DeferredEffects &effects) {
  std::vector<Handle> zones;
  std::vector<space::LightSample> samples;
  for (const auto &point : observe::take_dirty(points)) {
    if (!identity.valid(point.subject))
      continue;
    space::volumes_at(world, identity, point.position, space::VolumeKind::Zone, zones);
    observe::light_samples(lights, identity, point.position, samples);
    const auto answer =
        observe::illuminate(world, identity, point.subject, point.position,
                            observe::ambient_at(ambients, zones, world_lux), samples);
    react::apply_derived_fact(measurements,
                              {{point.subject, point.measured_term}, Value(answer), {}}, effects);
  }
}
react::DeferredEffects
update_frame_illumination(State &step_state, space::State &space_state, TransformRead transforms,
                          const react::ValueRead &values, react::State &react_state,
                          const catalog::Scripts &scripts, const space::StepResult &physics,
                          TermId illuminance) {
  react::DeferredEffects effects;
  const auto &moved = physics.moved;
  const auto &dirty_bounds = physics.dirty_bounds;
  auto &sources = step_state.illumination_sources;
  const auto &changed = step_state.mutated;
  const auto &clock = step_state.clock;

  auto &world = space_state.space;
  const auto now = clock.step;
  const auto hz = clock.hz;

  auto &lights = space_state.lights;
  auto &zones = space_state.zones;
  auto &points = space_state.light_subscriptions;
  auto &measurements = react_state.runtime_measurements;

  move_illumination(lights, points, transforms, moved);
  move_illuminance_reads(points, transforms, illuminance, moved);
  observe::dirty_geometry(points, lights, dirty_bounds);
  std::vector<Handle> changed_sources;
  changed_sources.reserve(changed.size());
  for (const auto fact : changed)
    changed_sources.push_back(fact.subject);
  std::sort(changed_sources.begin(), changed_sources.end());
  changed_sources.erase(std::unique(changed_sources.begin(), changed_sources.end()),
                        changed_sources.end());
  sync_illuminance_reads(points, react_state, values, scripts, transforms, illuminance,
                         changed_sources, clock);
  illumination_values_changed(sources, space_state, values, changed, now, hz);
  advance_illumination(sources, space_state, values, now, hz);
  sample_illuminance(points, world, values.identity, lights, zones, measurements,
                     outdoor_lux(react_state), effects);
  return effects;
}
} // namespace amber::step
