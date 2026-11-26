#include "catalog/catalog.hpp"
#include "editing_private.hpp"
#include "start_private.hpp"

namespace amber::step::start {
void install_profiles(const Json &plan, const Symbols &symbols, net::Profiles &profiles,
                      perm::Players &players, const std::filesystem::path &key_root) {
  for (const auto &row : plan.at("profiles")) {
    net::Profile profile;
    profile.id = row.at("id").get<PlayerId>();
    profile.name = row.at("name").get<std::string>();
    profile.roles = row.at("roles").get<std::vector<std::string>>();
    profile.connection_modes = 0;
    for (const auto &value : row.at("modes")) {
      const auto mode = value.get<std::string>();
      if (mode == "play")
        profile.connection_modes |= net::modes(net::Mode::Play);
      else if (mode == "watch")
        profile.connection_modes |= net::modes(net::Mode::Watch);
      else if (mode == "debug")
        profile.connection_modes |= net::modes(net::Mode::Debug);
      else
        throw std::invalid_argument("unknown initial connection mode");
    }
    if (row.contains("body"))
      profile.body = symbols.objects.at(row.at("body").get<std::string>());
    const auto path = key_root / row.at("key_file").get<std::string>();
    std::filesystem::create_directories(path.parent_path());
    profile.key_hashes.push_back(std::filesystem::exists(path) ? net::hash_key_file(path)
                                                               : net::create_key_file(path));
    players.rows.resize(std::max(players.rows.size(), std::size_t(profile.id) + 1));
    net::put_profile(profiles, std::move(profile));
  }
}
void install_land(const Json &plan, perm::State &perm, space::State &space,
                  const perm::LandSettings &settings) {
  auto &groups = perm.groups;
  auto &players = perm.players;
  for (const auto &row : plan.at("groups")) {
    const auto id = row.at("id").get<GroupId>();
    groups.rows.resize(std::max(groups.rows.size(), std::size_t(id) + 1));
    groups.rows[id] = {id, row.at("controller").get<PlayerId>(), row.at("name").get<std::string>()};
    for (const auto &value : row.value("members", Json::array())) {
      const auto player = value.get<PlayerId>();
      players.rows.resize(std::max(players.rows.size(), std::size_t(player) + 1));
      players.rows[player].groups.push_back(id);
    }
  }
  for (auto &player : players.rows)
    std::sort(player.groups.begin(), player.groups.end());
  if (!settings.way_group || settings.way_group >= groups.rows.size() ||
      !groups.rows[settings.way_group].id)
    throw std::invalid_argument("unknown way group");
  if (groups.rows[settings.way_group].controller)
    throw std::invalid_argument("the way group must be controlled by root");
  const auto &layout = plan.at("land");
  if (layout.contains("survey") && !layout.at("survey").empty())
    survey_layout(perm, space, settings, layout.at("survey"));
  for (const auto &row : layout.value("lots", Json::array())) {
    const auto at = row.at("at").get<std::array<float, 2>>();
    const auto find_plot = [&] {
      return std::ranges::find_if(perm.plots.rows, [&](const auto &plot) {
        return plot.id && plot.kind == perm::PlotKind::Lot && plot.bounds[0] == at[0] &&
               plot.bounds[1] == at[1];
      });
    };
    auto found = find_plot();
    if (found == perm.plots.rows.end()) {
      const auto depth =
          int(std::floor((std::abs(at[1]) - settings.street_width_m / 2) / settings.block_m)) + 1;
      if (depth < 1)
        throw std::invalid_argument("initial lot is on the Street");
      survey_block(perm, space, settings,
                   {int(std::floor(at[0] / settings.block_m)), at[1] >= 0 ? depth : -depth});
      found = find_plot();
    }
    if (found == perm.plots.rows.end())
      throw std::invalid_argument("initial lot must name a lot's minimum corner");
    perm::set_plot_owner(perm.plots, found->id, row.at("owner").get<PlayerId>());
    if (row.contains("preset"))
      found->preset = step::rights(row.at("preset"), perm::ScopeKind::Plot);
    found->auction_pool = !found->owner && !(found->preset & 1);
  }
  fill_pool(perm, space, settings);
}
void install_money(const Json &plan, const Symbols &symbols, IdentityRead identity,
                   AuthorityRead authority, const perm::Players &players,
                   const perm::Groups &groups, perm::Ledger &ledger) {
  std::set<perm::Account> initialized;
  for (const auto &row : plan.at("balances")) {
    auto reference = row.at("holder");
    if (const auto found = symbols.objects.find(reference.get<std::string>());
        found != symbols.objects.end())
      reference = to_string(found->second);
    const auto account = step::account(reference, identity, authority, players, groups).account;
    if (!row.at("amount").is_number_integer())
      throw std::invalid_argument("initial balance must be whole units");
    if (account == perm::Account::player(0))
      throw std::invalid_argument("root never stores a balance");
    const auto amount = row.at("amount").get<std::int64_t>();
    if (amount < 0 || !initialized.insert(account).second)
      throw std::invalid_argument("invalid or duplicate initial balance");
    ledger.balance[account] = amount;
  }
}
void install_grants(const Json &plan, const Symbols &symbols,
                    const amber::ObjectState &objects_state, amber::perm::State &perm_state,
                    const amber::catalog::State &catalog_state,
                    const amber::react::State &react_state, const amber::step::Clock &clock) {
  const auto values = react::value_read(objects_state, catalog_state, react_state);
  const auto authority = amber::authority(objects_state.objects);

  const auto now = clock.step;
  const auto hz = clock.hz;

  auto &limits = perm_state.owner_limits;
  auto &models = catalog_state.models;
  auto &scripts = catalog_state.scripts;
  auto &instances = react_state.installations;
  auto &triggers = react_state.triggers;
  auto &plots = perm_state.plots;
  auto &grants = perm_state.grants;
  auto &players = perm_state.players;
  auto &groups = perm_state.groups;

  const auto holder = [&](const Json &row) -> perm::HolderControl {
    if (row.is_string()) {
      const auto id = detail::account(row);
      if (id >= players.rows.size())
        throw std::invalid_argument("unknown initial player grant holder");
      return {perm::Holder::player(id), id, true};
    }
    const auto script = symbols.scripts.at(row.at("script").get<std::string>());
    if (row.at("on") == "world")
      return {perm::Holder::script(script, {}), 0,
              react::world_script(react_state.world_scripts, script) != nullptr};
    const auto object = symbols.objects.at(row.at("on").get<std::string>());
    if (!values.identity.valid(object) || !script || script >= scripts.rows.size())
      throw std::invalid_argument("unknown initial script grant holder");
    auto installed = react::installed_scripts(models, instances, values.identity, object);
    const auto applicable = react::rule_scripts(triggers, values, object, now, hz);
    installed.insert(installed.end(), applicable.begin(), applicable.end());
    const bool exists = std::find(installed.begin(), installed.end(), script) != installed.end();
    return {perm::Holder::script(script, object), authority.owner[object.slot()], exists};
  };
  for (const auto &row : plan.at("grants")) {
    const auto recipient = holder(row.at("holder"));
    const auto issuer = row.at("issuer").get<PlayerId>();
    auto scope = row.at("scope");
    if (scope.contains("plot_at")) {
      const auto at = scope.at("plot_at").get<std::array<float, 2>>();
      const auto found = std::ranges::find_if(plots.rows, [&](const auto &plot) {
        return plot.id && plot.kind == perm::PlotKind::Lot && plot.bounds[0] == at[0] &&
               plot.bounds[1] == at[1];
      });
      if (found == plots.rows.end())
        throw std::invalid_argument("initial grant names no surveyed lot");
      scope = {{"plot", found->id}};
    }
    for (const char *field : {"object", "avatar"})
      if (scope.contains(field))
        scope[field] = to_string(symbols.objects.at(scope.at(field).get<std::string>()));
    if (scope.contains("owned_on_plot") && scope["owned_on_plot"]["owner"].is_number_integer())
      scope["owned_on_plot"]["owner"] =
          "p:" + std::to_string(scope["owned_on_plot"]["owner"].get<PlayerId>());
    if (scope.contains("account"))
      if (const auto found = symbols.objects.find(scope.at("account").get<std::string>());
          found != symbols.objects.end())
        scope["account"] = to_string(found->second);
    const auto control =
        issuer == 0 && scope.size() == 1 && scope.value("all_land", false)
            ? perm::ScopeControl{perm::Scope::all_land(), 0, perm::all_land_rights}
            : step::scope(scope, values.identity, authority, limits, players, plots, groups);
    const auto duration = detail::steps(row.value("expires_s", 0.), hz);
    const perm::GrantRequest request{issuer,
                                     recipient.holder,
                                     control.scope,
                                     step::rights(row.at("rights"), control.scope.kind),
                                     row.value("cap", std::int64_t{}),
                                     detail::steps(row.value("period_s", 0.), hz),
                                     duration ? now + duration : 0};
    const auto created = issuer == 0
                             ? perm::create_root_grant(grants, players, request, recipient, now)
                             : perm::create_grant(grants, players, perm::Holder::player(issuer),
                                                  request, control, recipient, now);
    if (!created)
      throw std::invalid_argument("initial grant denied by ordinary permissions: " +
                                  std::string(perm::reason_text(created.reason)));
  }
}
void provision_body_grants(const Json &installs, const Symbols &symbols,
                           const catalog::State &catalog, const ObjectState &objects,
                           perm::State &permissions, const NativeCall &call) {
  const auto identity = amber::identity(objects.objects);
  const auto authority = amber::authority(objects.objects);
  const auto script = catalog.models.rows.at(identity.model[call.body.slot()]).script;
  const auto &source = catalog.scripts.rows.at(script);
  std::set<std::string> filled;
  for (auto choices : installs) {
    for (auto &choice : choices) {
      auto &scope = choice.at("scope");
      for (const char *field : {"object", "avatar"})
        if (scope.contains(field)) {
          const auto &name = scope.at(field).get_ref<const std::string &>();
          scope[field] = to_string(name == "$body" ? call.body : symbols.objects.at(name));
        }
      if (scope.contains("owned") && scope.at("owned") == "$player")
        scope["owned"] = "p:" + std::to_string(std::get<PlayerId>(call.request.caller));
      if (scope.contains("owned_on_plot") && scope["owned_on_plot"]["owner"].is_number_integer())
        scope["owned_on_plot"]["owner"] =
            "p:" + std::to_string(scope["owned_on_plot"]["owner"].get<PlayerId>());
    }
    const auto requested =
        editing::detail::slot_choices(choices, source, objects, permissions, call);
    const auto granted = editing::detail::fill_slots(source, requested, authority,
                                                     permissions.players, permissions.grants, call);
    if (granted.reply.at("grants").size() != choices.size())
      throw std::invalid_argument("starting body slot grant denied: " +
                                  granted.reply.at("unfilled_slots").dump());
    for (const auto &choice : choices)
      filled.insert(choice.at("slot").get<std::string>());
  }
  for (const auto &slot : source.declaration.slots)
    if (!filled.contains(slot))
      throw std::invalid_argument("starting body has no authored choice for slot: " + slot);
}
void provision_body_grants(const Json &plan, const Symbols &symbols, const catalog::State &catalog,
                           const ObjectState &objects, perm::State &permissions,
                           const net::Profiles &profiles, Step now, double hz) {
  const auto identity = amber::identity(objects.objects);
  const auto authority = amber::authority(objects.objects);
  for (const auto &row : plan.at("profiles")) {
    if (!row.contains("body") ||
        std::find(row.at("modes").begin(), row.at("modes").end(), "play") == row.at("modes").end())
      continue;
    const auto player = row.at("id").get<PlayerId>();
    const auto body = symbols.objects.at(row.at("body").get<std::string>());
    if (!identity.valid(body) || !(identity.flags[body.slot()] & Body) ||
        authority.owner[body.slot()] != player || profiles.rows.at(player).body != body)
      throw std::invalid_argument("starting body must be the configured player's own Body");
    const auto script = catalog.models.rows.at(identity.model[body.slot()]).script;
    if (!script || catalog.scripts.rows.at(script).declaration.slots.empty())
      continue;
    if (!row.contains("body_installs") || !row.at("body_installs").is_array())
      throw std::invalid_argument("starting body needs authored body_installs for its slots");
    NativeCall call;
    call.request.caller = player;
    call.request.target = body;
    call.body = body;
    call.step = now;
    call.hz = hz;
    provision_body_grants(row.at("body_installs"), symbols, catalog, objects, permissions, call);
  }
}
} // namespace amber::step::start
