#include "action_private.hpp"
#include "catalog/catalog.hpp"
#include "commerce_private.hpp"
#include "replacement_private.hpp"
#include "settings.hpp"
#include <stdexcept>

namespace amber::step {
NativeCompletion native_mechanics(const amber::catalog::State &catalog_state,
                                  amber::ObjectState &objects_state,
                                  amber::react::State &react_state,
                                  const amber::perm::State &perm_state,
                                  amber::space::State &space_state,
                                  PhysicalRelationTerms physical_terms, float reach_m,
                                  react::MechanicAction operation, const NativeCall &call) {
  auto &space = space_state.space;

  auto &plots = perm_state.plots;

  auto identity = amber::identity(std::as_const(objects_state.objects));

  NativeCompletion out;
  switch (operation) {
  case react::MechanicAction::Grasp: {
    out = grasp_action(objects_state, space_state, physical_terms, reach_m, plots, call);
    break;
  }
  case react::MechanicAction::Release: {
    out = release_action(objects_state, space_state, physical_terms, perm_state, call);
    break;
  }
  case react::MechanicAction::Attach: {
    out = attach_action(objects_state, space_state, physical_terms, perm_state, reach_m, call);
    break;
  }
  case react::MechanicAction::Impulse: {
    out = impulse_action(space, identity, call);
    break;
  }
  case react::MechanicAction::Transfer: {
    out = transfer_action(catalog_state, react_state, objects_state, perm_state, call);
    break;
  }
  }
  return out;
}
NativeCompletion native_construction(amber::ObjectState &objects_state,
                                     amber::catalog::State &catalog_state,
                                     amber::react::State &react_state,
                                     amber::perm::State &perm_state, const GeometryAssets &geometry,
                                     amber::space::State &space_state,
                                     PhysicsDefaults physics_defaults, ModelId newcomer,
                                     react::ConstructionAction operation, const NativeCall &call) {
  const auto &physics = catalog_state.mechanical.values.at("physics");
  const PhysicsRoles physics_roles{
      physics.at("density").get<TermId>(), physics.at("transmission").get<TermId>(),
      physics.value("friction", TermId{}), physics.value("restitution", TermId{})};
  const auto &relations = catalog_state.mechanical.values.at("relations");
  const std::array<TermId, 4> relation_terms{
      relations.at("contains").get<TermId>(), relations.at("supports").get<TermId>(),
      relations.at("attached_to").get<TermId>(), relations.at("in_zone").get<TermId>()};
  const auto &measurements = catalog_state.mechanical.values.at("measurements");
  const catalog::MeasurementBindings measurement_roles{measurements.at("volume").get<TermId>(),
                                                       measurements.at("capacity").get<TermId>()};

  const auto values = amber::react::value_read(objects_state, catalog_state, react_state);

  auto &objects = objects_state.objects;
  auto &parts = objects_state.parts;

  auto &models = catalog_state.models;
  auto &scripts = catalog_state.scripts;

  auto &ledger = perm_state.ledger;

  const auto authority_read = authority(std::as_const(objects));
  const auto attribution_read = attribution(objects);
  NativeCompletion out;
  if ((operation == react::ConstructionAction::Create ||
       operation == react::ConstructionAction::Reconfigure) &&
      call.arguments.contains("model")) {
    // Placing a model, new or as a different binding, needs the right to use it;
    // changing an owned object's parameters does not.
    const auto model = structural_detail::instance_binding(call.arguments, models,
                                                           catalog_state.parameters, values.terms)
                           .model;
    const auto target = call.request.target;
    const bool same = operation == react::ConstructionAction::Reconfigure &&
                      values.identity.valid(target) &&
                      values.identity.model[target.slot()] == model;
    const auto receiver = structural_detail::native_input(call).receiver;
    const auto player = std::holds_alternative<PlayerId>(call.request.caller)
                            ? std::get<PlayerId>(call.request.caller)
                        : values.identity.valid(receiver) ? authority_read.owner[receiver.slot()]
                                                          : PlayerId{};
    const auto &players = perm_state.players.rows;
    if (!same && player < players.size() &&
        !catalog::may_place(models.rows[model], player, players[player].groups))
      return structural_detail::structural_denied(
          "place", "m:" + std::to_string(model),
          "this model is private to its author and its group",
          "place a public model, or one you or your group made");
  }
  switch (operation) {
  case react::ConstructionAction::Create: {
    out = create_instance(objects_state, catalog_state, geometry, values, space_state, perm_state,
                          physics_roles, physics_defaults, call);
    break;
  }
  case react::ConstructionAction::Destroy: {
    out = remove_instance(parts, values, authority_read, attribution_read, ledger, models, scripts,
                          call);
    break;
  }
  case react::ConstructionAction::Reconfigure: {
    out = replace_instance(objects_state, catalog_state, geometry, values, space_state, perm_state,
                           physics_defaults, call);
    break;
  }
  case react::ConstructionAction::RemoveModels:
    return remove_models(objects, catalog_state, react_state, newcomer, call);
  case react::ConstructionAction::ReviseModel: {
    out = revise_model(objects_state, catalog_state, react_state, measurement_roles, geometry,
                       space_state, perm_state, physics_defaults, call);
    break;
  }
  case react::ConstructionAction::PlaceExisting: {
    out = place_existing(objects_state, space_state, relation_terms, perm_state, geometry,
                         catalog_state, physics_roles, physics_defaults, react_state, call);
    break;
  }
  }
  return out;
}
NativeCompletion native_exchange(amber::ObjectState &objects_state, amber::perm::State &perm_state,
                                 space::State &space_state, const DeliveryTargets &delivery,
                                 const amber::Settings &settings, react::ExchangeAction operation,
                                 const NativeCall &call, TermId plot_changed,
                                 const net::Profiles &profiles) {
  const bool architect = commerce_detail::architect(profiles, commerce_detail::actor(call));
  const auto &space = space_state.space;
  const auto mailbox_max = settings.mailbox_max;
  auto &parts = objects_state.parts;

  auto &players = perm_state.players;
  auto &groups = perm_state.groups;
  auto &grants = perm_state.grants;
  auto &ledger = perm_state.ledger;

  auto &offers = perm_state.offers;
  auto &trades = perm_state.trades;
  auto identity = amber::identity(std::as_const(objects_state.objects));
  auto authority_read = amber::authority(std::as_const(objects_state.objects));

  auto permission_bits = amber::permission_flags(objects_state.objects);

  NativeCompletion out;
  switch (operation) {
  case react::ExchangeAction::Survey: {
    out = survey_land(perm_state, objects_state, space_state, settings.land, call, plot_changed,
                      architect);
    break;
  }
  case react::ExchangeAction::DedicatePlot:
    out = dedicate_plot(perm_state, objects_state, space_state, settings.land, call, plot_changed,
                        architect);
    break;
  case react::ExchangeAction::AbandonPlot: {
    out =
        abandon_plot(perm_state, objects_state, delivery, space, settings.land, call, plot_changed);
    break;
  }
  case react::ExchangeAction::SplitPlot: {
    out = split_plot(perm_state, objects_state, settings.land, call, plot_changed);
    break;
  }
  case react::ExchangeAction::JoinPlots: {
    out = join_plots(perm_state, objects_state, settings.land, call, plot_changed);
    break;
  }
  case react::ExchangeAction::ReturnGoods: {
    out = return_goods(perm_state, objects_state, delivery, space, settings.land.way_group, call);
    break;
  }
  case react::ExchangeAction::OfferPlot: {
    out = offer_plot(perm_state, call, architect);
    break;
  }
  case react::ExchangeAction::SetOfferPrice: {
    out = set_offer_price(offers, call);
    break;
  }
  case react::ExchangeAction::Notify: {
    out = script_notice(perm_state, call);
    break;
  }
  case react::ExchangeAction::Pay: {
    out = step::pay(ledger, grants, players, identity, authority_read, groups, call);
    break;
  }
  case react::ExchangeAction::Balance: {
    out = step::balance(ledger, players, identity, authority_read, groups, call);
    break;
  }
  case react::ExchangeAction::Inventory: {
    out = inventory(players, call);
    break;
  }
  case react::ExchangeAction::Give: {
    out = give(perm_state, objects_state, space, delivery, mailbox_max, call);
    break;
  }
  case react::ExchangeAction::Offer: {
    out = offer(perm_state, objects_state, space, call);
    break;
  }
  case react::ExchangeAction::Offers: {
    out = step::offers(offers, players, identity, authority_read, call);
    break;
  }
  case react::ExchangeAction::Accept: {
    out = step::accept(perm_state, objects_state, space_state, delivery, settings, call,
                       plot_changed, profiles);
    break;
  }
  case react::ExchangeAction::CancelOffer: {
    out = cancel_offer(perm_state, objects_state, call, architect);
    break;
  }
  case react::ExchangeAction::TradeOpen: {
    out = trade_open(trades, players, identity, delivery, call);
    break;
  }
  case react::ExchangeAction::TradeChange: {
    out = trade_change(perm_state, objects_state, space, call);
    break;
  }
  case react::ExchangeAction::TradeConfirm: {
    out = trade_confirm(perm_state, objects_state, space, delivery, call);
    break;
  }
  case react::ExchangeAction::TradeCancel: {
    out = trade_cancel(trades, offers, permission_bits, identity, parts, call);
    break;
  }
  }
  return out;
}
NativeCompletion native_permissions(amber::catalog::State &catalog_state,
                                    const amber::react::State &react_state,
                                    amber::perm::State &perm_state,
                                    amber::ObjectState &objects_state,
                                    const perm::LandSettings &settings, bool architect,
                                    react::PermissionAction operation, const NativeCall &call) {

  auto &players = perm_state.players;
  auto &groups = perm_state.groups;
  auto &grants = perm_state.grants;

  auto &object_presets = objects_state.objects.preset;

  NativeCompletion out;
  switch (operation) {
  case react::PermissionAction::Grant: {
    out = grant(perm_state, objects_state, catalog_state, react_state, call);
    break;
  }
  case react::PermissionAction::Revoke: {
    out = revoke(perm_state, objects_state, architect, call);
    break;
  }
  case react::PermissionAction::ListGrants: {
    out = list_grants(grants, players, call);
    break;
  }
  case react::PermissionAction::Preset: {
    out = preset(objects_state, object_presets, perm_state, call);
    break;
  }
  case react::PermissionAction::GroupCreate: {
    out = group_create(groups, players, call);
    break;
  }
  case react::PermissionAction::GroupMember: {
    out = group_member(groups, players, call);
    break;
  }
  case react::PermissionAction::PlotPermissions: {
    out = plot_permissions(perm_state, settings, call,
                           react_state.terms.by_name.at("base.plot_changed"));
    break;
  }
  case react::PermissionAction::ModelShare: {
    out = model_share(catalog_state.models, groups, players, call);
    break;
  }
  }
  return out;
}
NativeCompletion native_scripts(amber::catalog::State &catalog_state,
                                amber::react::State &react_state, amber::perm::State &perm_state,
                                const amber::ObjectState &objects_state, TermId start_event,
                                react::ScriptAction operation, const NativeCall &call) {
  const auto values = amber::react::value_read(objects_state, catalog_state, react_state);

  NativeCompletion out;
  switch (operation) {
  case react::ScriptAction::Install: {
    out = editing::install_script(call, react_state, catalog_state, objects_state, perm_state,
                                  start_event);
    break;
  }
  case react::ScriptAction::Uninstall: {
    out = editing::uninstall_script(call, react_state, values, catalog_state, perm_state,
                                    start_event);
    break;
  }
  case react::ScriptAction::ModelScript: {
    out = editing::model_script(call, react_state, values, catalog_state, perm_state, start_event);
    break;
  }
  }
  return out;
}
NativeCompletion native_values(const perm::Players &players, const catalog::Models &models,
                               const react::ValueRead &values, amber::react::State &react_state,
                               std::array<TermId, 4> relation_terms,
                               std::span<const std::string> roles, react::ValueAction operation,
                               const NativeCall &call) {
  auto &properties = react_state.properties;
  auto &processes = react_state.processes;
  auto &authored_relations = react_state.authored_relations;
  auto &relations = react_state.relations;

  NativeCompletion out;
  switch (operation) {
  case react::ValueAction::SetSetting: {
    out = editing::set_setting(call, react_state, values);
    break;
  }
  case react::ValueAction::ModelSetting: {
    out = editing::model_setting(call, react_state, values, models, players);
    break;
  }
  case react::ValueAction::WorldSetting: {
    const auto before = outdoor_lux(react_state);
    const auto ground_before = ground_model(react_state);
    out = editing::world_setting(call, react_state, values, roles);
    out.world_ambient_changed = outdoor_lux(react_state) != before;
    out.world_ground_changed = ground_model(react_state) != ground_before;
    break;
  }
  case react::ValueAction::PatchState: {
    out = editing::patch_state(call, properties, processes, values, roles);
    break;
  }
  case react::ValueAction::Relate: {
    out = editing::relate(call, authored_relations, relations, values, relation_terms);
    break;
  }
  }
  return out;
}
NativeCompletion native_writing(catalog::State &catalog_state, react::State &react_state,
                                const perm::Players &players, IdentityRead identity,
                                react::WritingAction operation, const NativeCall &call) {
  NativeCompletion out;
  switch (operation) {
  case react::WritingAction::EditText: {
    out = call.request.target ? editing::edit_text(call, catalog_state.instance_text,
                                                   catalog_state.model_text, identity)
                              : editing::world_text(call, react_state.world_scripts);
    break;
  }
  case react::WritingAction::ModelText: {
    out = editing::model_text(call, catalog_state.model_text, catalog_state.models, identity,
                              players);
    break;
  }
  case react::WritingAction::EditDetail: {
    out = editing::edit_detail(call, catalog_state.authored_text);
    break;
  }
  }
  return out;
}
NativeCompletion native_registry(amber::catalog::State &catalog_state,
                                 amber::react::State &react_state,
                                 const std::filesystem::path &registry_directory,
                                 const react::ValueRead &values, const GeometryAssets &geometry,
                                 amber::space::State &space_state, PhysicsDefaults physics_defaults,
                                 std::span<const std::string> roles,
                                 react::RegistryAction operation, const NativeCall &call) {
  auto &space = space_state.space;
  const auto &physics = catalog_state.mechanical.values.at("physics");
  const PhysicsRoles physics_roles{
      physics.at("density").get<TermId>(), physics.at("transmission").get<TermId>(),
      physics.value("friction", TermId{}), physics.value("restitution", TermId{})};

  auto &terms = react_state.terms;
  auto &materials = react_state.materials;
  auto &mechanical = catalog_state.mechanical;
  auto &registry = catalog_state.registry;
  auto &rules = react_state.rules;

  NativeCompletion out;
  switch (operation) {
  case react::RegistryAction::DefineTerm: {
    out = editing::define_term(call, roles, terms, materials, rules, mechanical, registry,
                               registry_directory);
    break;
  }
  case react::RegistryAction::DefineMaterial: {
    out = editing::define_material(call, roles, react_state, values, catalog_state, geometry, space,
                                   physics_roles, physics_defaults, registry_directory);
    break;
  }
  }
  return out;
}
NativeCompletion native_elaboration(amber::catalog::State &catalog_state,
                                    const react::ValueRead &values,
                                    amber::react::State &react_state, amber::net::State &net_state,
                                    WorkQueues &queues, amber::elaborate::State &elaborate_state,
                                    elaborate::FixtureWorker &fixture_worker,
                                    elaborate::FixtureLimits fixture_limits,
                                    react::ElaborationAction operation, const NativeCall &call) {
  std::span<const std::string> roles;
  if (const auto *player = std::get_if<PlayerId>(&call.request.caller);
      player && *player < net_state.profiles.rows.size())
    roles = net_state.profiles.rows[*player].roles;
  const bool architect = std::ranges::find(roles, "architect") != roles.end();
  const bool elaborator = std::ranges::find(roles, "elaborator") != roles.end();

  auto &scripts = catalog_state.scripts;
  auto &authored_text = catalog_state.authored_text;

  auto &profiles = net_state.profiles;
  auto &requests = elaborate_state.requests;

  auto &gap_counts = elaborate_state.gap_counts;
  auto &last_gaps = elaborate_state.last_gaps;

  NativeCompletion out;
  switch (operation) {
  case react::ElaborationAction::RequestModel: {
    out = request_model(requests, last_gaps, call);
    break;
  }
  case react::ElaborationAction::Requests: {
    out = step::requests(requests, gap_counts, elaborator, call.hz, call);
    break;
  }
  case react::ElaborationAction::Claim: {
    out = claim(requests, elaborator, call);
    break;
  }
  case react::ElaborationAction::RuleActivation: {
    out = rule_activation(scripts, react_state, queues, values, architect || elaborator, call);
    break;
  }
  case react::ElaborationAction::Answer:
  case react::ElaborationAction::Refuse: {
    const auto close = [&](AnswerCompletion completion) {
      if (completion.notification) {
        const auto &notice = *completion.notification;
        completion.action.notices.emplace_back(
            notice.requester, Json{{"kind", notice.kind},
                                   {"request", "request:" + std::to_string(notice.request)},
                                   {"text", notice.text}});
        const auto target = requests.rows.at(notice.request).target;
        completion.action.changed_objects.push_back(target);
      }
      return std::move(completion.action);
    };
    if (operation == react::ElaborationAction::Refuse)
      out = close(refuse(requests, authored_text, elaborator, call));
    else if (call.arguments.at("kind") == "patch")
      out = close(answer_patch(requests, elaborator, call));
    else if (call.arguments.at("kind") == "detail")
      out = close(answer_detail(requests, authored_text, elaborator, call));
    else {
      const auto id = identifier(call.arguments.at("request"), "request:");
      const auto requester = requests.rows.at(id).requester;
      const auto body =
          requester && requester < profiles.rows.size() ? profiles.rows[requester].body : Handle{};
      out = answer_rule(elaborate_state, scripts, fixture_worker, runtime_version, fixture_limits,
                        elaborator, body, call);
    }
    break;
  }
  }
  return out;
}
} // namespace amber::step
