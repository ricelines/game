#include "net.hpp"

#include <cmath>

namespace amber::net {
namespace {
nlohmann::json vector(Vec3 p) {
  return {p.x, p.y, p.z};
}
nlohmann::json atom(const Value &v) {
  switch (v.kind) {
  case Value::Kind::None:
    return nullptr;
  case Value::Kind::Number:
    return v.number;
  case Value::Kind::Integer:
    return v.integer;
  case Value::Kind::Boolean:
    return v.boolean;
  case Value::Kind::Object:
    return to_string(v.object);
  }
  return nullptr;
}
template <class T> nlohmann::json event_atom(const T &v) {
  return std::visit(
      [](const auto &value) -> nlohmann::json {
        using V = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<V, Value>)
          return atom(value);
        else if constexpr (std::is_same_v<V, Vec3>)
          return vector(value);
        else if constexpr (std::is_same_v<V, TermRef>)
          return {{"term", value.id}};
        else if constexpr (std::is_same_v<V, std::string>)
          return value;
        else {
          nlohmann::json result = nlohmann::json::object();
          for (const auto &field : value)
            result[field.name] = event_atom(field.value);
          return result;
        }
      },
      v);
}
// Observations are read by agents on every turn, so they carry only S5.3's
// fields, rounded, with defaults left out; inspect gives the full record.
double rounded(double value, int digits) {
  const auto scale = std::pow(10.0, digits);
  return std::round(value * scale) / scale;
}
double significant(double value, int digits) {
  if (value == 0 || !std::isfinite(value))
    return value;
  return rounded(value, digits - 1 - int(std::floor(std::log10(std::abs(value)))));
}
// A look names things; the maker's description and writing are inspect's.
nlohmann::json says(const catalog::Text &text) {
  nlohmann::json result = nlohmann::json::object();
  if (!text.name.empty())
    result["name"] = text.name;
  return result;
}
nlohmann::json row(const PreparedThing &p, bool far) {
  const auto &s = p.seen;
  const auto &d = p.description;
  nlohmann::json row{{"h", to_string(s.object)},
                     {"dist_m", rounded(s.distance_m, 1)},
                     {"bearing", std::lround(s.bearing_degrees)}};
  if (far) {
    row["says"] = says(d.says);
    row["why"] = s.salience == observe::Seen::Salience::Large    ? "large"
                 : s.salience == observe::Seen::Salience::Moving ? "moving"
                                                                 : "bright";
    return row;
  }
  row["model"] = d.model;
  const auto &full = d.measured;
  nlohmann::json measured = nlohmann::json::object();
  if (full.contains("material"))
    measured["material"] = full.at("material");
  if (full.contains("size_m") && full.at("size_m").size() == 3) {
    const auto &size = full.at("size_m");
    measured["size_m"] = {rounded(size[0], 2), rounded(size[1], 2), rounded(size[2], 2)};
  }
  if (full.contains("mass_kg"))
    measured["mass_kg"] = significant(full.at("mass_kg"), 3);
  if (full.contains("capacity_l") && full.at("capacity_l").get<double>() > 0)
    measured["capacity_l"] = significant(full.at("capacity_l"), 3);
  row["measured"] = std::move(measured);
  if (auto text = says(d.says); !text.empty())
    row["says"] = std::move(text);
  if (s.held)
    row["held"] = true;
  if (!s.lit)
    row["lit"] = false;
  if (!s.through.empty()) {
    row["through"] = nlohmann::json::array();
    for (auto h : s.through)
      row["through"].push_back(to_string(h));
  }
  if (s.reachable)
    row["actions"] = d.actions;
  return row;
}
} // namespace
nlohmann::json event_payload_json(const EventPayload &payload) {
  return event_atom(payload);
}
nlohmann::json observation(Step now, double hz, const SelfDescription &self,
                           std::span<const PreparedThing> things,
                           std::span<const PreparedThing> far,
                           std::span<const std::string> body_actions,
                           std::span<const std::string> player_actions) {
  nlohmann::json me{
      {"h", to_string(self.body)},
      {"at",
       {rounded(self.position.x, 2), rounded(self.position.y, 2), rounded(self.position.z, 2)}},
      {"facing", std::lround(self.facing_degrees)}};
  if (self.holding)
    me["holding"] = to_string(self.holding);
  if (!self.intent.is_null())
    me["intent"] = self.intent;
  if (!self.zones.empty() && !self.zones.front().second.empty())
    me["zone"] = self.zones.front().second;
  nlohmann::json result{{"step", now},
                        {"time_s", rounded(now / hz, 1)},
                        {"self", std::move(me)},
                        {"things", nlohmann::json::array()},
                        {"far", nlohmann::json::array()},
                        {"heard", nlohmann::json::array()},
                        {"events", nlohmann::json::array()},
                        {"body_actions", body_actions},
                        {"player_actions", player_actions}};
  for (const auto &p : things)
    result["things"].push_back(row(p, false));
  for (const auto &p : far)
    result["far"].push_back(row(p, true));
  return result;
}
} // namespace amber::net
