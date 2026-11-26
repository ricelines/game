#include "catalog/catalog.hpp"
#include "start_private.hpp"

#include <fstream>
#include <set>

namespace amber::step::start {
Json read_plan(const std::filesystem::path &path) {
  std::ifstream input(path);
  auto plan = Json::parse(input);
  if (plan.at("version") != 1)
    throw std::invalid_argument("unsupported start plan version");
  return plan;
}
catalog::RegistryDocument load_registry(const Json &plan, const std::filesystem::path &root,
                                        react::Terms &terms, react::Materials &materials,
                                        catalog::MechanicalBindings &mechanical) {
  const auto &data = plan.at("registry");
  const catalog::RegistryDocument source{catalog::sha256(data.dump()), data};
  catalog::load_terms(source, terms);
  catalog::load_materials(source, terms, materials);
  mechanical.values = data.at("mechanical");
  const auto hash = catalog::save_registry(root, terms, materials, {}, mechanical);
  return catalog::read_registry(root, hash);
}
std::vector<PreparedSeedScript> prepare_scripts(const Json &plan, const react::Terms &terms,
                                                const catalog::Hash &registry,
                                                const catalog::RuntimePins &pins,
                                                react::VmSettings limits) {
  const react::RightsDeclaration rights{
      {"use", "take", "move", "edit", "copy", "transfer", "destroy"},
      {"spend", "build", "enter", "run_scripts", "return", "animate", "camera"}};
  std::vector<PreparedSeedScript> result;
  std::set<std::string> keys;
  for (const auto &row : plan.at("scripts")) {
    const auto key = row.at("key").get<std::string>();
    if (!keys.insert(key).second)
      throw std::invalid_argument("duplicate start script key");
    auto prepared = catalog::prepare_script(row.at("source").get<std::string>(), terms, rights,
                                            registry, pins, limits);
    prepared.declaration.approved = false;
    prepared.declaration.active = prepared.declaration.kind != react::ScriptDeclaration::Kind::Rule;
    result.push_back({key, row.at("author").get<PlayerId>(), row.at("world_rule").get<bool>(),
                      std::move(prepared)});
  }
  return result;
}
void install_scripts(std::vector<PreparedSeedScript> prepared, catalog::Scripts &scripts,
                     react::Vm &vm, Symbols &symbols, std::span<const SeedRuleApproval> approvals) {
  for (auto &row : prepared) {
    const auto found = std::find_if(approvals.begin(), approvals.end(), [&](const auto &approval) {
      return approval.key == row.key && !approval.evidence.empty();
    });
    auto &declaration = row.artifact.declaration;
    if (row.requested_rule != (declaration.kind == react::ScriptDeclaration::Kind::Rule))
      throw std::invalid_argument("initial world_rule request disagrees with derived declaration");
    if (row.requested_rule && found != approvals.end()) {
      declaration.approved = true;
      declaration.active = true;
    }
    auto compiled = std::move(row.artifact.compiled);
    const auto id = catalog::import_script(scripts, std::move(row.artifact), row.author, 0);
    const auto loaded = react::load_script(vm, compiled, scripts.rows[id].declaration);
    if (loaded.status != react::RunOutcome::Status::Ok)
      throw std::runtime_error("initial script failed actual VM loading: " + loaded.error);
    if (!symbols.scripts.emplace(row.key, id).second)
      throw std::invalid_argument("duplicate installed script symbol");
  }
}
std::vector<catalog::Asset> prepare_assets(const Json &plan, const std::filesystem::path &root,
                                           const catalog::RuntimePins &pins,
                                           const react::Terms &terms, float light_site_margin_m) {
  std::vector<catalog::Asset> result;
  std::set<std::string> hashes;
  auto load = [&](const std::string &hash, const std::string &canonical) {
    if (!hashes.insert(hash).second)
      return;
    auto prepared = catalog::read_asset(root, hash, canonical, pins, light_site_margin_m);
    catalog::resolve_manifest_terms(prepared, terms);
    result.push_back(std::move(prepared));
  };
  for (const auto &row : plan.at("models"))
    load(row.at("asset").get<std::string>(), row.at("canonical_params").get<std::string>());
  for (std::size_t index = 0; index < result.size(); ++index) {
    // Copy before push_back: a child insertion can reallocate the prepared vector.
    const auto children = result[index].manifest.at("parts");
    const auto canonical = result[index].canonical_params;
    for (const auto &[name, child] : children.items()) {
      (void)name;
      load(child.at("asset").get<std::string>(), canonical);
    }
  }
  return result;
}
void import_assets(std::vector<catalog::Asset> prepared, catalog::Assets &assets) {
  for (auto &asset : prepared)
    catalog::import_asset(assets, std::move(asset));
}
void install_models(const Json &plan, const catalog::Assets &assets,
                    const catalog::Scripts &scripts, const react::Terms &terms,
                    catalog::Models &models, catalog::ModelTexts &texts,
                    react::ModelSettings &settings, Symbols &symbols) {
  for (const auto &row : plan.at("models")) {
    catalog::ModelSubmission submission;
    submission.asset = row.at("asset").get<std::string>();
    submission.material = detail::term(terms, row.at("material"));
    submission.author = row.at("author").get<PlayerId>();
    if (row.contains("script"))
      submission.script = symbols.scripts.at(row.at("script").get<std::string>());
    const auto &text = row.at("text");
    submission.text = {text.value("name", std::string{}), text.value("description", std::string{}),
                       text.value("writing", std::string{})};
    const auto authored_settings = row.value("settings", Json::object());
    for (const auto &[name, value] : authored_settings.items())
      submission.settings.emplace(detail::term(terms, name), detail::scalar(value, symbols));
    const auto result =
        catalog::submit_model(models, texts, settings, assets, scripts, terms, submission);
    // The start file's models are the public library everyone may place.
    const auto group = row.value("group", GroupId{});
    models.rows[result.root].group = group;
    models.rows[result.root].everyone = true;
    for (const auto &[name, part] : result.parts) {
      models.rows[part].group = group;
      models.rows[part].everyone = true;
    }
    if (!symbols.models.emplace(row.at("key").get<std::string>(), result.root).second)
      throw std::invalid_argument("duplicate initial model symbol");
  }
}
void install_catalog(const Json &plan, amber::react::State &react_state,
                     const catalog::Hash &registry, const catalog::RuntimePins &pins,
                     react::VmSettings limits, const std::filesystem::path &asset_root,
                     const std::filesystem::path &script_root, amber::catalog::State &catalog_state,
                     Symbols &symbols, float light_site_margin_m) {
  auto &vm = react_state.vm;

  auto &terms = react_state.terms;
  auto &assets = catalog_state.assets;
  auto &models = catalog_state.models;
  auto &scripts = catalog_state.scripts;
  auto &texts = catalog_state.model_text;
  auto &settings = react_state.model_settings;
  auto &rules = react_state.rules;

  auto prepared_scripts = prepare_scripts(plan, terms, registry, pins, limits);
  for (const auto &script : prepared_scripts)
    catalog::write_script(script_root / script.artifact.hash, script.artifact);
  std::vector<SeedRuleApproval> approvals;
  for (const auto &script : prepared_scripts)
    if (script.requested_rule)
      approvals.push_back({script.key, "trusted local initial-world content selected at launch"});
  install_scripts(std::move(prepared_scripts), scripts, vm, symbols, approvals);
  for (const auto &row : plan.value("world_scripts", Json::array())) {
    const auto id = symbols.scripts.at(row.at("script").get<std::string>());
    if (scripts.rows[id].declaration.kind != react::ScriptDeclaration::Kind::World ||
        react::world_script(react_state.world_scripts, id))
      throw std::invalid_argument("world installation requires a distinct world script");
    react_state.world_scripts.push_back(
        {id, row.at("space").get<std::string>(), row.value("description", std::string{}), {}});
  }
  auto prepared_assets = prepare_assets(plan, asset_root, pins, terms, light_site_margin_m);
  import_assets(std::move(prepared_assets), assets);
  install_models(plan, assets, scripts, terms, models, texts, settings, symbols);
  catalog_state.newcomer_body =
      symbols.models.at(plan.at("newcomer").at("body_model").get<std::string>());
  for (const auto &script : scripts.rows)
    if (script.id && script.declaration.kind == react::ScriptDeclaration::Kind::Rule)
      react::add_rule(rules, scripts, terms, script.id);
}

ModelId newcomer_model(const Json &plan, const std::filesystem::path &asset_root,
                       const react::State &react, ModelId model) {
  const auto &newcomer = plan.at("newcomer");
  const auto name = newcomer.at("body_model").get<std::string>();
  const auto &models = plan.at("models");
  const auto found =
      std::ranges::find_if(models, [&](const auto &row) { return row.at("key") == name; });
  if (found == models.end())
    throw std::invalid_argument("unknown newcomer body model");
  // Older saves predate the stored newcomer ID. Recover the original seed allocation once.
  if (!model) {
    model = 1;
    for (auto it = models.begin(); it != found; ++it) {
      const auto asset = it->at("asset").get<std::string>();
      if (!catalog::valid_hash(asset))
        throw std::invalid_argument("invalid start model asset");
      std::ifstream input(asset_root / asset / "manifest.json");
      model += 1 + Json::parse(input).at("parts").size();
    }
  }
  if (!newcomer.at("body_installs").is_array())
    throw std::invalid_argument("newcomer body_installs must be an array");
  const auto &schema = react.native_declarations.rows.at(react.terms.by_name.at("engine.install"))
                           .inputs_schema.at("properties")
                           .at("choices");
  for (const auto &choices : newcomer.at("body_installs")) {
    const auto error = check_input(schema, choices);
    if (!error.empty())
      throw std::invalid_argument("invalid newcomer body_installs: " + error);
  }
  return model;
}

void bind_relation_reads(react::RelationsRead &reads, react::AuthoredRelations &authored,
                         const react::Terms &terms, const space::PhysicalRelations &physical,
                         std::array<TermId, 4> physical_terms) {
  reads.columns.clear();
  for (auto &[term, relation] : authored)
    reads.columns[term] = &relation;
  for (const auto &term : terms.rows)
    if (term.id && term.kind == react::Kind::Relation && !reads.columns.contains(term.id))
      reads.columns[term.id] = &authored[term.id];
  reads.columns[physical_terms[0]] = &physical.contains;
  reads.columns[physical_terms[1]] = &physical.supports;
  reads.columns[physical_terms[2]] = &physical.attached_to;
  reads.columns[physical_terms[3]] = &physical.in_zone;
}
} // namespace amber::step::start
