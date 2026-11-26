#include "net.hpp"

namespace amber::net {
namespace {
Json point(Vec3 p) { return {p.x, p.y, p.z}; }
} // namespace
Reply read_assets(const catalog::Assets &assets, const Invocation &call) {
  Json found = Json::object(), unknown = Json::array();
  for (const auto &value : call.request.fields.at("hashes")) {
    const auto &hash = value.get_ref<const std::string &>();
    const auto row = assets.rows.find(hash);
    if (row == assets.rows.end()) {
      unknown.push_back(hash);
      continue;
    }
    const auto &asset = row->second;
    const auto &manifest = asset.manifest;
    Json triangles = Json::array();
    for (const auto &lod : manifest.at("lods"))
      triangles.push_back(lod.at("triangles"));
    // A part's geometry travels in its assembly's pack (S8.5).
    found[hash] = {{"geometry", manifest.at("geometry_hash")},
                   {"pack", asset.parent_asset.empty() ? asset.hash : asset.parent_asset},
                   {"bounds", {{"min", point(asset.minimum)}, {"max", point(asset.maximum)}}},
                   {"triangles", std::move(triangles)},
                   {"bindings", manifest.at("bindings")}};
  }
  return Reply::result({{"ok", true}, {"assets", std::move(found)}, {"unknown", std::move(unknown)}});
}
} // namespace amber::net
