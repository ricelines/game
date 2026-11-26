#include "net.hpp"

#include <algorithm>
#include <charconv>
#include <initializer_list>

namespace amber::net {
std::string_view mode_name(Mode mode) {
  switch (mode) {
  case Mode::Play:
    return "play";
  case Mode::Watch:
    return "watch";
  case Mode::Debug:
    return "debug";
  }
  throw std::runtime_error("invalid connection mode");
}
namespace {
bool integer(const Json &value, std::uint64_t minimum) {
  if (!value.is_number_integer())
    return false;
  return value.is_number_unsigned() ? value.get<std::uint64_t>() >= minimum
                                    : value.get<std::int64_t>() >= 0 &&
                                          std::uint64_t(value.get<std::int64_t>()) >= minimum;
}
std::string fields(const Json &row, std::initializer_list<std::string_view> required,
                   std::initializer_list<std::string_view> optional = {}) {
  for (auto key : required)
    if (!row.contains(key))
      return std::string(key) + " is required";
  for (auto entry = row.begin(); entry != row.end(); ++entry)
    if (std::find(required.begin(), required.end(), entry.key()) == required.end() &&
        std::find(optional.begin(), optional.end(), entry.key()) == optional.end())
      return "unknown field: " + entry.key();
  return {};
}
std::string string(const Json &row, std::string_view key) {
  return row.contains(key) && !row[key].is_string() ? std::string(key) + " must be a string" : "";
}
std::string number(const Json &row, std::string_view key, std::uint64_t minimum) {
  return row.contains(key) && !integer(row[key], minimum)
             ? std::string(key) + " must be an integer >= " + std::to_string(minimum)
             : "";
}
std::string object(const Json &row, std::string_view key) {
  return row.contains(key) && !row[key].is_object() ? std::string(key) + " must be an object" : "";
}
std::string first(std::initializer_list<std::string> errors) {
  for (const auto &error : errors)
    if (!error.empty())
      return error;
  return {};
}
std::string position(const Json &row, std::string_view key) {
  if (!row.contains(key))
    return {};
  const auto &value = row[key];
  if (!value.is_array() || value.size() != 3)
    return std::string(key) + " must contain three numbers";
  for (const auto &element : value)
    if (!element.is_number() || !std::isfinite(element.get<double>()))
      return std::string(key) + " must contain finite numbers";
  return {};
}
} // namespace
Parsed parse(std::string_view text) {
  Parsed out;
  auto row = Json::parse(text, nullptr, false);
  if (!row.is_object()) {
    out.error = "expected a JSON object";
    return out;
  }
  if (row.contains("id") && integer(row["id"], 1))
    out.id = row["id"].get<std::uint64_t>();
  if (!row.contains("t") || !row["t"].is_string()) {
    out.error = "t must be a string";
    return out;
  }
  const auto operation = row["t"].get<std::string>();
  if (operation == "operator") {
    if (!row.contains("op") || !row["op"].is_string()) {
      out.error = "op must be role or key";
      return out;
    }
    const auto &op = row["op"].get_ref<const std::string &>();
    if (op != "role" && op != "key") {
      out.error = "op must be role or key";
      return out;
    }
    out.error =
        first({op == "role" ? fields(row, {"t", "version", "key", "op", "player", "role", "on"})
                            : fields(row, {"t", "version", "key", "op", "player"}),
               string(row, "key"), string(row, "player"), string(row, "role")});
    if (!out.error.empty())
      return out;
    if (!integer(row["version"], 1) || row["version"] != 1) {
      out.error = "unsupported protocol version";
      return out;
    }
    const auto &name = row["player"].get_ref<const std::string &>();
    PlayerId player = 0;
    if (!name.starts_with("p:")) {
      out.error = "player must be p:N";
      return out;
    }
    const auto parsed = std::from_chars(name.data() + 2, name.data() + name.size(), player);
    if (parsed.ec != std::errc{} || parsed.ptr != name.data() + name.size() || !player) {
      out.error = "player must be a complete positive p:N identifier";
      return out;
    }
    if (op == "role") {
      if (row["role"] != "architect" && row["role"] != "elaborator") {
        out.error = "role must be architect or elaborator";
        return out;
      }
      if (!row["on"].is_boolean()) {
        out.error = "on must be a boolean";
        return out;
      }
    }
    out.message = OperatorRequest{row["key"], op, player, row.value("role", std::string{}),
                                  row.value("on", false)};
    return out;
  }
  if (operation == "join") {
    out.error = first({fields(row, {"t", "version", "name"}), string(row, "name")});
    if (!out.error.empty())
      return out;
    if (!integer(row["version"], 1) || row["version"] != 1) {
      out.error = "unsupported protocol version";
      return out;
    }
    out.message = JoinRequest{row["name"]};
    return out;
  }
  if (operation == "hello") {
    out.error = first({fields(row, {"t", "version", "key", "mode"}, {"binary"}), string(row, "key"),
                       string(row, "mode")});
    if (!out.error.empty())
      return out;
    if (!integer(row["version"], 1) || row["version"] != 1) {
      out.error = "unsupported protocol version";
      return out;
    }
    if (row.contains("binary") && !row["binary"].is_boolean()) {
      out.error = "binary must be a boolean";
      return out;
    }
    const auto mode = row["mode"].get<std::string>();
    if (mode != "play" && mode != "watch" && mode != "debug") {
      out.error = "mode must be play, watch or debug";
      return out;
    }
    out.message = Hello{row["key"],
                        mode == "play"    ? Mode::Play
                        : mode == "debug" ? Mode::Debug
                                          : Mode::Watch,
                        row.value("binary", true)};
    return out;
  }
  if (!out.id && (operation != "view" || row.contains("id"))) {
    out.error = "id must be a positive integer";
    return out;
  }
  const auto kind = [&]() -> std::optional<ControlKind> {
    if (operation == "look")
      return ControlKind::Look;
    if (operation == "inspect")
      return ControlKind::Inspect;
    if (operation == "actions")
      return ControlKind::Actions;
    if (operation == "do")
      return ControlKind::Do;
    if (operation == "cancel")
      return ControlKind::Cancel;
    if (operation == "register_model")
      return ControlKind::RegisterModel;
    if (operation == "register_variant")
      return ControlKind::RegisterVariant;
    if (operation == "register_script")
      return ControlKind::RegisterScript;
    if (operation == "authoring_failed")
      return ControlKind::AuthoringFailed;
    if (operation == "events")
      return ControlKind::Events;
    if (operation == "debug")
      return ControlKind::Debug;
    if (operation == "view")
      return ControlKind::View;
    if (operation == "assets")
      return ControlKind::Assets;
    return std::nullopt;
  }();
  if (!kind) {
    out.error = "unknown operation: " + operation;
    return out;
  }
  row.erase("t");
  row.erase("id");
  out.message = Request{out.id, *kind, std::move(row)};
  return out;
}
std::string_view operation_name(ControlKind kind) {
  switch (kind) {
  case ControlKind::Look:
    return "look";
  case ControlKind::Inspect:
    return "inspect";
  case ControlKind::Actions:
    return "actions";
  case ControlKind::Do:
    return "do";
  case ControlKind::Cancel:
    return "cancel";
  case ControlKind::RegisterModel:
    return "register_model";
  case ControlKind::RegisterVariant:
    return "register_variant";
  case ControlKind::RegisterScript:
    return "register_script";
  case ControlKind::AuthoringFailed:
    return "authoring_failed";
  case ControlKind::Events:
    return "events";
  case ControlKind::Debug:
    return "debug";
  case ControlKind::View:
    return "view";
  case ControlKind::Assets:
    return "assets";
  }
  throw std::logic_error("invalid control kind");
}
std::string validate_look(const Json &row) {
  return first({fields(row, {}, {"limit", "events_limit"}), number(row, "limit", 1),
                number(row, "events_limit", 1)});
}
std::string validate_inspect(const Json &row) {
  return first({fields(row, {"target"},
                       {"owner", "for_sale", "fronts", "max_price", "min_area", "sort", "cursor",
                        "limit", "events_limit"}),
                string(row, "target"), string(row, "owner"), string(row, "fronts"),
                string(row, "sort"), number(row, "max_price", 0), number(row, "min_area", 0),
                number(row, "cursor", 0), number(row, "limit", 1), number(row, "events_limit", 1),
                row.contains("for_sale") && !row["for_sale"].is_boolean()
                    ? "for_sale must be a boolean"
                    : ""});
}
std::string validate_actions(const Json &row) {
  return first({fields(row, {}, {"target", "name", "page", "events_limit"}), string(row, "target"),
                string(row, "name"), number(row, "page", 0), number(row, "events_limit", 1)});
}
std::string validate_do(const Json &row) {
  return first({fields(row, {"action"}, {"target", "args", "accept", "events_limit"}),
                string(row, "action"), string(row, "target"), object(row, "args"),
                object(row, "accept"), number(row, "events_limit", 1)});
}
std::string validate_cancel(const Json &row) {
  return first({fields(row, {}, {"events_limit"}), number(row, "events_limit", 1)});
}
std::string validate_register_model(const Json &row) {
  auto error =
      first({fields(row, {"job", "asset", "canonical_params", "material", "text", "manifest"},
                    {"variants"}),
             string(row, "job"), string(row, "asset"), string(row, "canonical_params"),
             string(row, "material"), object(row, "text"), object(row, "manifest")});
  if (!error.empty())
    return error;
  if (row.contains("variants")) {
    if (!row["variants"].is_array())
      return "variants must be an array";
    for (const auto &variant : row["variants"]) {
      error = first({fields(variant, {"asset", "canonical_params", "manifest"}),
                     string(variant, "asset"), string(variant, "canonical_params"),
                     object(variant, "manifest")});
      if (!error.empty())
        return error;
    }
  }
  const auto &text = row["text"];
  return first({fields(text, {"name", "description"}, {"writing"}), string(text, "name"),
                string(text, "description"), string(text, "writing")});
}
std::string validate_register_script(const Json &row) {
  return first({fields(row, {"source"}), string(row, "source")});
}
std::string validate_register_variant(const Json &row) {
  return first({fields(row, {"model", "asset", "canonical_params", "manifest"}),
                string(row, "model"), string(row, "asset"), string(row, "canonical_params"),
                object(row, "manifest")});
}
std::string validate_authoring_failed(const Json &row) {
  const auto error =
      first({fields(row, {"job", "operation", "source_hash", "errors"}), string(row, "job"),
             string(row, "operation"), string(row, "source_hash")});
  if (!error.empty())
    return error;
  if (row["job"].get_ref<const std::string &>().empty())
    return "job must be nonempty";
  const auto operation = row["operation"].get_ref<const std::string &>();
  if (operation != "model" && operation != "variant" && operation != "edit_model")
    return "operation must be model, variant or edit_model";
  const auto &hash = row["source_hash"].get_ref<const std::string &>();
  if (hash.size() != 64 || !std::all_of(hash.begin(), hash.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
      }))
    return "source_hash must be a SHA256 hex string";
  if (!row["errors"].is_array() || row["errors"].empty() ||
      !std::all_of(row["errors"].begin(), row["errors"].end(),
                   [](const Json &value) { return value.is_string(); }))
    return "errors must be a nonempty string array";
  return {};
}
std::string validate_events(const Json &row) {
  return first(
      {fields(row, {}, {"since", "limit", "root", "thing", "detail"}), number(row, "since", 0),
       number(row, "limit", 1), number(row, "root", 0), string(row, "thing"),
       row.contains("detail") && !row["detail"].is_boolean() ? "detail must be a boolean" : ""});
}
std::string validate_debug(const Json &row) {
  return first({fields(row, {"kind"}, {"around", "radius"}), string(row, "kind"),
                position(row, "around"),
                row.contains("radius") && (!row["radius"].is_number() ||
                                           !std::isfinite(row["radius"].get<double>()) ||
                                           row["radius"].get<double>() < 0)
                    ? "radius must be a nonnegative finite number"
                    : ""});
}
std::string validate_assets(const Json &row) {
  const auto error = fields(row, {"hashes"});
  if (!error.empty())
    return error;
  const auto &hashes = row["hashes"];
  if (!hashes.is_array() || hashes.empty() ||
      !std::all_of(hashes.begin(), hashes.end(), [](const Json &value) {
        if (!value.is_string())
          return false;
        const auto &hash = value.get_ref<const std::string &>();
        return hash.size() == 64 && std::all_of(hash.begin(), hash.end(), [](char c) {
                 return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
               });
      }))
    return "hashes must be a nonempty array of SHA256 hex strings";
  return {};
}
} // namespace amber::net
