#pragma once
// Helpers for reading YAML nodes with errors that say where the mistake is.
// Used by the scenario reader and by each protocol for its own keys.
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include "i18n.hpp"

namespace sekimori {

// A mistake in a file. The message says where ("line 12: ...").
class ConfigError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

}  // namespace sekimori

namespace sekimori::yaml_util {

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

// A number for a value: decimal or 0x hex integer, a decimal fraction, true/false/on/off (1/0).
// Whether it fits the place it goes is checked there (protocol::Memory::set_json).
inline nlohmann::json number_value(const YAML::Node& node) {
  if (!node.IsScalar()) fail(node, "a value must be a number");
  const std::string& s = node.Scalar();
  if (s == "true" || s == "on" || s == "ON") return 1;
  if (s == "false" || s == "off" || s == "OFF") return 0;
  bool hex = s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
  try {
    std::size_t used = 0;
    if (hex) {
      unsigned long long v = std::stoull(s.substr(2), &used, 16);
      if (used + 2 == s.size()) return v;
    } else if (s.find_first_of(".eE") == std::string::npos) {
      if (!s.empty() && s[0] == '-') {
        long long v = std::stoll(s, &used, 10);
        if (used == s.size()) return v;
      } else {
        unsigned long long v = std::stoull(s, &used, 10);
        if (used == s.size()) return v;
      }
    } else {
      double v = std::stod(s, &used);
      if (used == s.size()) return v;
    }
  } catch (const std::exception&) {
  }
  fail(node, "{0} must be a number, got \"{1}\"", "value", s);
}

// One value or a list of them.
inline std::vector<nlohmann::json> number_list(const YAML::Node& node) {
  std::vector<nlohmann::json> out;
  if (node.IsSequence()) {
    for (const auto& v : node) out.push_back(number_value(v));
  } else {
    out.push_back(number_value(node));
  }
  return out;
}

inline void check_keys(const YAML::Node& node, const std::vector<std::string>& allowed) {
  for (const auto& kv : node) {
    std::string key = kv.first.as<std::string>();
    bool ok = false;
    for (const auto& a : allowed) ok = ok || key == a;
    if (!ok) {
      std::string list;
      for (const auto& a : allowed) list += (list.empty() ? "" : ", ") + a;
      fail(kv.first, "unknown key \"{0}\" (known: {1})", key, list);
    }
  }
}

inline void check_keys(const YAML::Node& node, std::initializer_list<const char*> allowed) {
  check_keys(node, std::vector<std::string>(allowed.begin(), allowed.end()));
}

inline YAML::Node load_yaml(const std::string& yaml) {
  try {
    return YAML::Load(yaml);
  } catch (const YAML::Exception& e) {
    fail_yaml(e);
  }
}

}  // namespace sekimori::yaml_util
