#pragma once
// Helpers for reading YAML nodes with errors that say where the mistake is.
#include <initializer_list>
#include <string>

#include <yaml-cpp/yaml.h>

#include "../i18n.hpp"
#include "config.hpp"

namespace sekimori::scenario::yaml_util {

[[noreturn]] inline void fail_text(const YAML::Node& node, const std::string& message) {
  auto mark = node.Mark();
  if (mark.line >= 0) throw ConfigError(tr("line {0}: {1}", mark.line + 1, message));
  throw ConfigError(message);
}

// message is an English template for tr().
template <class... Args>
[[noreturn]] void fail(const YAML::Node& node, std::string_view message, const Args&... args) {
  fail_text(node, tr(message, args...));
}

[[noreturn]] inline void fail_line(int line, const std::string& message) {
  throw ConfigError(tr("line {0}: {1}", line, message));
}

[[noreturn]] inline void fail_yaml(const YAML::Exception& e) {
  throw ConfigError(tr("line {0}: {1}", e.mark.line + 1, e.msg));
}

inline long long to_integer(const YAML::Node& node, const std::string& what) {
  if (!node.IsScalar()) fail(node, "{0} must be a number", what);
  const std::string& s = node.Scalar();
  try {
    // Decimal, or hex with 0x. (Not octal: "010" is ten.)
    bool hex = s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    std::size_t used = 0;
    long long v = std::stoll(hex ? s.substr(2) : s, &used, hex ? 16 : 10);
    if (hex) used += 2;
    if (used != s.size()) throw std::invalid_argument(s);
    return v;
  } catch (const std::exception&) {
    fail(node, "{0} must be a number, got \"{1}\"", what, s);
  }
}

inline long long integer_in(const YAML::Node& node, const std::string& what, long long lo, long long hi) {
  long long v = to_integer(node, what);
  if (v < lo || v > hi) fail(node, "{0} must be {1}..{2}", what, lo, hi);
  return v;
}

inline std::string text(const YAML::Node& node, const std::string& what) {
  if (!node.IsScalar()) fail(node, "{0} must be text", what);
  return node.Scalar();
}

// A register or coil value: -32768..65535, true/false/on/off.
inline std::uint16_t word_value(const YAML::Node& node) {
  if (node.IsScalar()) {
    const std::string& s = node.Scalar();
    if (s == "true" || s == "on" || s == "ON") return 1;
    if (s == "false" || s == "off" || s == "OFF") return 0;
  }
  return static_cast<std::uint16_t>(integer_in(node, "value", -32768, 65535));
}

inline void check_keys(const YAML::Node& node, std::initializer_list<const char*> allowed) {
  for (const auto& kv : node) {
    std::string key = kv.first.as<std::string>();
    bool ok = false;
    for (const char* a : allowed) ok = ok || key == a;
    if (!ok) {
      std::string list;
      for (const char* a : allowed) list += std::string(list.empty() ? "" : ", ") + a;
      fail(kv.first, "unknown key \"{0}\" (known: {1})", key, list);
    }
  }
}

inline YAML::Node load_yaml(const std::string& yaml) {
  try {
    return YAML::Load(yaml);
  } catch (const YAML::Exception& e) {
    fail_yaml(e);
  }
}

}  // namespace sekimori::scenario::yaml_util
