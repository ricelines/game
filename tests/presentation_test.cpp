#include "catalog/catalog.hpp"
#include "space_fixture.hpp"
#include "step/step.hpp"

#include <chrono>
#include <iostream>
#include <numbers>

using namespace amber;
namespace bi = amber::net;
namespace re = amber::react;
namespace ca = amber::catalog;
namespace ne = amber::net;
using testspace::require;
struct Fixture {
  amber::ObjectState objects_state;
  ca::State catalog_state;

  Objects &objects = objects_state.objects;
  ca::Models &models = catalog_state.models;
  ca::ParameterBlocks &parameters = catalog_state.parameters;
  ca::Assets &assets = catalog_state.assets;
  ca::ModelTexts &texts = catalog_state.model_text;
  ca::InstanceTexts &instance_texts = catalog_state.instance_text;
  re::Terms terms;
  re::Materials materials;
  re::AssetMeasurements measurements;
  re::Properties properties;
  re::Processes processes;
  re::InstanceSettings instance;
  re::ModelSettings model_settings;
  re::PlotSettings plots;
  re::WorldSettings world;
  re::SharedColumns shared;
  re::RelationsRead relations;
  re::RuntimeMeasurements runtime;
  std::string first = ca::sha256("base"), variant = ca::sha256("variant");
  Fixture() {
    terms.rows.resize(11);
    properties.resize(11);
    processes.resize(11);
    for (TermId id = 1; id < 11; ++id) {
      terms.rows[id].id = id;
      terms.rows[id].name = "invented.q" + std::to_string(id);
      terms.by_name[terms.rows[id].name] = id;
    }
    terms.rows[9].source = re::Source::Measured;
    measurements.rows[1].values[9] = Value(0.1);
    measurements.parameter_rows[1].values[9] = Value(0.2);
    terms.rows[10].measurement = re::MeasurementRole::Mass;
    terms.rows[10].conserved = true;
    measurements.rows[1].volume = .25;
    measurements.parameter_rows[1].volume = .5;
    terms.rows[3].kind = re::Kind::Material;
    terms.rows[4].source = re::Source::Intrinsic;
    terms.rows[5].dimensions = {2, 1, -3, 0, 0, 0, 0, 0};
    terms.rows[6].source = re::Source::Intrinsic;
    terms.rows[6].dimensions = {-3, 1, 0, 0, 0, 0, 0, 0};
    materials.rows[3][4] = Value(.25);
    materials.rows[3][6] = Value(7850.);
    ca::Asset a;
    a.hash = first;
    a.minimum = {0, 0, 0};
    a.maximum = {1, 2, 3};
    a.volume = .25;
    a.capacity = .1;
    a.canonical_params = "{\"height\":3}";
    a.replicated = {1};
    a.manifest = {{"params", {{"height", 3}}}, {"bindings", nlohmann::json::object()}};
    assets.rows[first] = a;
    a.hash = variant;
    a.maximum.z = 5;
    a.volume = .5;
    a.canonical_params = "{\"height\":5}";
    a.manifest["params"]["height"] = 5;
    a.manifest["bindings"]["face_motion"] = true;
    assets.rows[variant] = a;
    models.rows.resize(2);
    models.rows[1].id = 1;
    models.rows[1].asset = first;
    models.rows[1].material = 3;
    texts.rows[1] = {"model claim", "fiction", "label"};
    parameters.rows.push_back({1, 1, variant, a.canonical_params, {}});
  }
  Handle make(Vec3 at = {}, std::uint32_t params = 0) {
    ObjectInit init;
    init.model = 1;
    init.material = 3;
    init.owner = 9;
    init.position = at;
    init.params = params;
    return create(objects, init);
  }
  re::ValueRead values() {
    return {terms,
            identity(objects),
            objects.plot,
            objects.params,
            materials,
            measurements,
            properties,
            processes,
            instance,
            model_settings,
            plots,
            world,
            shared,
            relations,
            runtime,
            6,
            9,
            10};
  }
  bi::ReplicationIndex index() { return bi::ReplicationIndex({32, 2, 3, 65536, 1048576}); }
  void add(bi::ReplicationIndex &index, Handle h) {
    bi::register_replication(index, h, identity(objects), transforms(objects), models, parameters,
                             assets, values());
  }
  ne::Publication publish(bi::ReplicationIndex &index, Step now) {
    return bi::publication(index, identity(objects), transforms(objects), values(), now, 20);
  }
};
void descriptions_and_roles() {
  Fixture f;
  auto h = f.make({}, 1);
  f.properties[1].set(h.slot(), Value(7.));
  f.properties[2].set(h.slot(), Value(99.));
  f.instance_texts.rows[h.bits] = {"", "instance fiction", ""};
  const std::array<TermId, 2> inspected{1, 2};
  auto description = bi::describe_object(h, identity(f.objects), f.catalog_state, f.values(),
                                         f.objects_state.declared_parts, inspected, 0, 20);
  require(description.measured["size_m"][2] == 5 && description.measured["params"]["height"] == 5,
          "effective parameter asset supplies actual geometry measurements");
  require(description.measured["mass_kg"] == 3925 && description.measured["capacity_l"] == 200 &&
              description.measured["material"] == "invented.q3" &&
              !description.measured.contains("capacity_m3"),
          "S5 mass, capacity units and material name come from the actual variant");
  f.materials.rows[3][6] = Value(1000.);
  require(bi::describe_object(h, identity(f.objects), f.catalog_state, f.values(),
                              f.objects_state.declared_parts, inspected, 0, 20)
                  .measured["mass_kg"] == 500,
          "material edits must change measured mass without rebaking");
  require(description.measured["values"]["invented.q1"] == 7 && description.says.name.empty() &&
              description.says.description == "instance fiction",
          "measured truth and intentional empty claims remain separate");
  auto objects = bi::object_metadata(identity(f.objects), authority(f.objects), parents(f.objects),
                                     f.catalog_state, std::span(&h, 1));
  require(objects[0]["owner"] == "p:9" && objects[0]["material"] == 3 &&
              objects[0]["parent"].is_null(),
          "metadata preserves material and owner independently of asset hash");
  const std::array<ModelId, 1> model{1};
  require(bi::model_metadata(f.models, f.texts, model)[0]["bindings"].empty(),
          "default model cannot override variant manifest bindings");
  const std::array<TermId, 1> term{5}, material{3};
  require(bi::term_metadata(f.terms, term)[0]["unit"] == "m^2*kg*s^-3", "SI term units");
  auto appearance = bi::material_metadata(f.terms, f.materials, {4, 0, 0, 0, 0, 0}, material);
  require(appearance[0]["color"][0] == .25 && appearance[0]["roughness"] == .8,
          "material appearance uses explicit intrinsic roles");
  auto &asset = f.assets.rows.at(f.variant);
  asset.manifest["bindings"]["light"] = {
      {"intensity", "invented.q1"}, {"site", {0, 1, 2}}, {"range", 8}};
  asset.manifest["bindings"]["zone"] = {
      {"ambient", 23},
      {"priority", 4},
      {"shape", {{"kind", "box"}, {"size", {4, 6, 2}}, {"offset", {0, 0, 1}}}}};
  asset.manifest["bindings"]["observer"] = {
      {"eye", {0, 0, 1}}, {"forward", {0, 1, 0}}, {"dim_lux", "invented.q2"}};
  auto light = bi::light_binding(asset, f.terms, h, .05f);
  auto zone = bi::zone_binding(asset, f.terms);
  auto observer = bi::observer_binding(asset, f.terms);
  require(light && std::get<TermRef>(light->intensity).id == 1 && light->source_radius_m == .05f &&
              zone && zone->box->size.y == 6,
          "authored light and zone descriptors resolve registered terms");
  f.objects.position[h.slot()] = {4, 5, 6};
  f.objects.rotation[h.slot()] = {0, 0, std::sqrt(.5f), std::sqrt(.5f)};
  auto view = bi::observer(*observer, h, transforms(f.objects), f.values(), 0, 20);
  require((view.eye - Vec3{4, 5, 7}).length() < .001 && view.forward.x < -.99 && view.dim_lux == 99,
          "observer uses actual transformed eye, forward and live threshold");
  f.objects.rotation[h.slot()] = {std::sqrt(.5f), 0, 0, std::sqrt(.5f)};
  view = bi::observer(*observer, h, transforms(f.objects), f.values(), 0, 20);
  const auto eye = bi::observer_eye(asset, h, transforms(f.objects));
  require(eye && (*eye - Vec3{4, 4, 6}).length() < .001 && (view.eye - *eye).length() < .001 &&
              std::isfinite(view.forward.x) && std::isfinite(view.forward.y),
          "listener and observer eyes preserve authored offsets under body rotation");
  require(!bi::observer_eye(f.assets.rows.at(f.first), h, transforms(f.objects)),
          "an asset without an observer has no authored listener eye");
  testspace::Scene scene;
  auto sensor = space::sensor_box_geometry(scene.space, zone->box->size);
  ObjectInit init;
  init.model = 1;
  auto sensor_object = create(scene.objects, init);
  require(
      space::add_volume(scene.space, identity(scene.objects), transforms(scene.objects),
                        {sensor_object, sensor, {zone->box->offset, {}}, space::VolumeKind::Zone})
              .status == space::Status::Ok,
      "authored zone creates real closed Jolt sensor");
  std::vector<Handle> volumes;
  space::volumes_at(scene.space, identity(scene.objects), {0, 0, 1}, space::VolumeKind::Zone,
                    volumes);
  require(volumes == std::vector<Handle>{sensor_object}, "authored sensor containment");
}
void interested_processes_and_lifecycle() {
  Fixture f;
  auto index = f.index();
  auto h = f.make();
  f.processes[1].set(h.slot(), re::Process{0, 0, 1, 0, 2});
  f.properties[2].set(h.slot(), Value(42.));
  f.add(index, h);
  require(f.publish(index, 20).upserts.empty(), "no viewers means nothing is published");
  bi::view_interest(index, 1, {});
  auto first = f.publish(index, 20);
  ne::ReplicatedValue running{1, ne::ReplicatedValue::Process, 0, 0, 0, 1, 0, 2};
  require(first.upserts.size() == 1 &&
              first.upserts[0].states == std::vector<ne::ReplicatedValue>{running},
          "a running process is sent as its parameters and undeclared state is omitted");
  ne::Replicator wire(index.settings);
  wire.set_view(1, {});
  require(!wire.advance(std::move(first)).empty(), "first current keyframe reaches binary stream");
  require(f.publish(index, 40).upserts.empty() && f.publish(index, 60).upserts.empty(),
          "a running process is never resent while it merely runs");
  f.processes[1].set(h.slot(), re::Process{2, 60, -1, 0, 2});
  bi::value_changed(index, h, 1);
  auto changed = f.publish(index, 80);
  require(changed.upserts.size() == 1 && changed.upserts[0].states[0].step0 == 60 &&
              changed.upserts[0].states[0].rate == -1,
          "a changed rate is sent once with its new parameters");
  f.objects.position[h.slot()] = {10000, 0, 0};
  bi::moved(index, h, transforms(f.objects));
  require(f.publish(index, 81).removed == std::vector<Handle>{h},
          "leaving union interest removes the baseline");
  bi::view_interest(index, 2, {10000, 0, 0});
  require(f.publish(index, 90).upserts[0].states[0].value == 2,
          "a new viewer receives the process parameters to evaluate itself");
  f.objects.params[h.slot()] = 1;
  f.add(index, h);
  auto rebound = f.publish(index, 90);
  require(rebound.upserts.size() == 1 && rebound.upserts[0].faces_motion &&
              rebound.upserts[0].asset != ne::AssetHash{},
          "parameter rebind updates actual asset, parameters and manifest bindings");
  bi::retire_replication(index, h);
  destroy(f.objects, h);
  auto replacement = f.make({10000, 0, 0});
  require(replacement.slot() == h.slot() && replacement != h, "fixture reuses retired slot");
  f.processes[1].erase(h.slot());
  f.add(index, replacement);
  auto born = f.publish(index, 91);
  require(born.removed == std::vector<Handle>{h} && born.upserts[0].object == replacement,
          "stale generation cannot inherit stream identity");
  bi::remove_view_interest(index, 1);
  bi::remove_view_interest(index, 2);
  f.publish(index, 92);
  require(index.viewers.empty() && index.interests.empty(),
          "viewer removal prunes all derived interest");
}
void coherent_catalog_publication() {
  using Json = nlohmann::json;
  Fixture f;
  const auto object = f.make(), parent = f.make();
  net::Profiles profiles;
  net::put_profile(profiles, {9,
                              "Presentation observer",
                              object,
                              {},
                              net::modes(net::Mode::Watch),
                              {net::hash_key("presentation-fixture")}});
  net::Sessions sessions(profiles);
  const auto connect = [&](net::SessionId id) {
    sessions.accept(net::Connected{id});
    sessions.accept(net::Control{id, Json{{"t", "hello"},
                                          {"version", 1},
                                          {"key", "presentation-fixture"},
                                          {"mode", "watch"},
                                          {"binary", false}}
                                         .dump()});
    require(sessions.principal(id).has_value(), "actual Sessions authentication failed");
  };
  connect(101);
  connect(102);
  sessions.accept(net::Connected{103});
  std::vector<net::Invocation> requests;
  std::vector<net::SessionNotice> notices;
  std::vector<net::SessionOutput> outputs;
  sessions.drain(requests, notices, outputs);
  outputs.clear();
  auto model = f.models.rows[1];
  model.id = static_cast<ModelId>(f.models.rows.size());
  model.asset = f.variant;
  f.models.rows.push_back(model);
  f.texts.rows[model.id] = {"New definition", "Authored default", ""};
  re::Term term;
  term.name = "p9.live_fact";
  term.owner = 9;
  term.dimensions[0] = 1;
  const auto added = ca::append_term(f.terms, {term}, {0, "Independent publication fact"});
  f.properties.resize(f.terms.rows.size());
  f.processes.resize(f.terms.rows.size());
  f.properties[added].set(object.slot(), Value(123.));
  ca::set_material(f.materials, f.terms, 3, {{4, Value(.75)}});
  f.objects.model[object.slot()] = model.id;
  f.objects.owner[object.slot()] = 10;
  f.objects.parent[object.slot()] = parent;
  step::NativeCompletion changed;
  changed.changed_models = {model.id, model.id};
  changed.changed_terms = {added, added};
  changed.changed_materials = {3, 3};
  step::publish_catalog_changes(sessions, f.models, f.texts, f.terms, f.materials,
                                {4, 0, 0, 0, 0, 0}, Json{{"ambient_lux", 120}, {"ground", nullptr}},
                                changed);
  const std::array object_changes{object, object};
  step::publish_object_changes(sessions, identity(f.objects), authority(f.objects),
                               parents(f.objects), f.catalog_state, object_changes);
  sessions.drain(requests, notices, outputs);
  require(outputs.size() == 8, "four direct deltas did not reach each authenticated observer");
  const auto rows = [&](net::SessionId id, std::string_view field) -> const Json & {
    for (const auto &output : outputs)
      if (const auto *send = std::get_if<net::Send>(&output);
          send && send->session == id && send->message.contains(field))
        return send->message.at(field);
    throw std::runtime_error("expected catalog/metadata delta missing");
  };
  for (const auto id : {101u, 102u}) {
    require(rows(id, "models").size() == 1 && rows(id, "models")[0]["id"] == model.id &&
                rows(id, "models")[0]["asset"] == f.variant && rows(id, "terms").size() == 1 &&
                rows(id, "terms")[0]["id"] == added && rows(id, "materials").size() == 1 &&
                rows(id, "materials")[0]["color"][0] == .75,
            "direct definition publication duplicated or retained old rows");
    require(rows(id, "world")["ambient_lux"] == 120,
            "catalog deltas carry the configured outdoor light");
    const auto &objects = rows(id, "objects");
    require(objects.size() == 1 && objects[0]["h"] == to_string(object) &&
                objects[0]["owner"] == "p:10" && objects[0]["parent"] == to_string(parent) &&
                objects[0]["text"]["name"] == "New definition",
            "object publication lost current authority, parent or model claims");
  }
  for (const auto &output : outputs)
    if (const auto *send = std::get_if<net::Send>(&output))
      require(send->session != 103, "publication reached an unauthenticated transport");
  const std::array inspected{added};
  const auto description =
      net::describe_object(object, identity(f.objects), f.catalog_state, f.values(),
                           f.objects_state.declared_parts, inspected, 0, 20);
  require(description.measured["values"]["p9.live_fact"] == 123,
          "live inspection did not consume the newly appended quantity");

  outputs.clear();
  step::NativeCompletion ambient;
  ambient.world_ambient_changed = true;
  step::publish_catalog_changes(sessions, f.models, f.texts, f.terms, f.materials,
                                {4, 0, 0, 0, 0, 0}, Json{{"ambient_lux", 7}, {"ground", nullptr}},
                                ambient);
  sessions.drain(requests, notices, outputs);
  require(outputs.size() == 2, "world ambient edit must notify authenticated renderers");
  for (const auto id : {101u, 102u})
    require(rows(id, "world")["ambient_lux"] == 7,
            "renderer did not receive the new world ambient without a model edit");
  for (const auto &output : outputs) {
    const auto &message = std::get<net::Send>(output).message;
    require(message == Json{{"t", "catalog"}, {"world", {{"ambient_lux", 7}, {"ground", nullptr}}}},
            "world ambient edit republished unrelated catalog data");
  }
}
void world_ground_publication() {
  using Json = nlohmann::json;
  Fixture f;
  re::State react_state{{4096, 50, 5, 64}};
  auto &terms = react_state.terms;
  terms.rows.resize(3);
  for (TermId id = 1; id < 3; ++id) {
    terms.rows[id].id = id;
    terms.rows[id].source = re::Source::Setting;
  }
  terms.rows[1].name = "base.outdoor_lux";
  terms.rows[2].name = "base.ground_model";
  terms.by_name = {{"base.outdoor_lux", 1}, {"base.ground_model", 2}};
  const Json surface = {{"albedo", ca::sha256("grass")}, {"patches", ca::sha256("sand")}};
  f.assets.rows.at(f.models.rows[1].asset).manifest["bindings"]["surface"] = surface;
  react_state.world_settings.values[1] = Value(90.);
  require(step::world_view(react_state, f.catalog_state) ==
              Json{{"ambient_lux", 90.}, {"sun_direction", {0., 0., 1.}}, {"ground", nullptr}},
          "an unset ground setting must leave the terrain bare");
  react_state.world_settings.values[2] = Value(std::int64_t{1});
  const auto world = step::world_view(react_state, f.catalog_state);
  require(world["ground"]["model"] == 1 &&
              world["ground"]["material"] == f.models.rows[1].material &&
              world["ground"]["surface"] == surface,
          "the ground must carry the named model's current surface binding");
  react_state.world_settings.values[2] = Value(std::int64_t{99});
  require(step::world_view(react_state, f.catalog_state)["ground"].is_null(),
          "a ground setting naming no model must leave the terrain bare");

  net::Profiles profiles;
  net::put_profile(profiles, {9,
                              "Ground observer",
                              {},
                              {},
                              net::modes(net::Mode::Watch),
                              {net::hash_key("ground-fixture")}});
  net::Sessions sessions(profiles);
  sessions.accept(net::Connected{101});
  sessions.accept(net::Control{101, Json{{"t", "hello"},
                                         {"version", 1},
                                         {"key", "ground-fixture"},
                                         {"mode", "watch"},
                                         {"binary", false}}
                                        .dump()});
  std::vector<net::Invocation> requests;
  std::vector<net::SessionNotice> notices;
  std::vector<net::SessionOutput> outputs;
  sessions.drain(requests, notices, outputs);
  outputs.clear();
  step::NativeCompletion ground;
  ground.world_ground_changed = true;
  step::publish_catalog_changes(sessions, f.models, f.texts, f.terms, f.materials,
                                {4, 0, 0, 0, 0, 0}, world, ground);
  sessions.drain(requests, notices, outputs);
  require(outputs.size() == 1 &&
              std::get<net::Send>(outputs[0]).message == Json{{"t", "catalog"}, {"world", world}},
          "a ground change must reach renderers without other catalog rows");
}
void benchmark() {
  Fixture f;
  auto index = f.index();
  for (unsigned i = 0; i < 100000; ++i) {
    auto h = f.make({10000.f + float(i % 1000) * 2, 10000.f + float(i / 1000) * 2, 0});
    f.processes[1].set(h.slot(), re::Process{0, 0, 1, 0, 100000});
    f.add(index, h);
  }
  for (unsigned i = 0; i < 32; ++i) {
    auto h = f.make({float(i % 8), float(i / 8), 0});
    f.processes[1].set(h.slot(), re::Process{0, 0, 1, 0, 100000});
    f.add(index, h);
  }
  f.publish(index, 0);
  for (unsigned i = 1; i <= 500; ++i)
    bi::view_interest(index, i, {});
  require(f.publish(index, 0).upserts.size() == 32, "only union-interest objects are published");
  std::vector<double> samples;
  std::size_t sent = 0;
  for (unsigned step = 1; step <= 1000; ++step) {
    auto begin = std::chrono::steady_clock::now();
    auto frame = f.publish(index, step);
    samples.push_back(
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin)
            .count());
    sent += frame.upserts.size();
  }
  require(sent == 0, "running processes are never resent while they merely run");
  std::sort(samples.begin(), samples.end());
  std::cout << "replication_100k_offscreen_processes_32_visible_500_viewers us p50=" << samples[500]
            << " p95=" << samples[950] << " max=" << samples.back() << '\n';
}
int main(int argc, char **argv) {
  descriptions_and_roles();
  interested_processes_and_lifecycle();
  coherent_catalog_publication();
  world_ground_publication();
  if (argc > 1 && std::string_view(argv[1]) == "--bench")
    benchmark();
  std::cout << "presentation and interested replication checks passed\n";
}
