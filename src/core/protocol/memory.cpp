#include "memory.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <limits>

#include "../i18n.hpp"

namespace sekimori::protocol {

namespace {

struct TypeInfo {
  ValueType type;
  const char* name;
  int bits;
  bool is_signed;
  bool real;
};

constexpr TypeInfo kTypes[] = {
    {ValueType::Bool, "BOOL", 1, false, false},   {ValueType::SInt, "SINT", 8, true, false},
    {ValueType::Int, "INT", 16, true, false},     {ValueType::DInt, "DINT", 32, true, false},
    {ValueType::LInt, "LINT", 64, true, false},   {ValueType::USInt, "USINT", 8, false, false},
    {ValueType::UInt, "UINT", 16, false, false},  {ValueType::UDInt, "UDINT", 32, false, false},
    {ValueType::ULInt, "ULINT", 64, false, false}, {ValueType::Real, "REAL", 32, true, true},
    {ValueType::LReal, "LREAL", 64, true, true},
};

const TypeInfo& info(ValueType t) { return kTypes[static_cast<int>(t)]; }

// The value as stored for an integer type of `bits` width.
std::int64_t normalize(ValueType t, std::int64_t v) {
  const auto& ti = info(t);
  if (ti.bits == 1) return v != 0 ? 1 : 0;
  if (ti.bits == 64) return v;
  std::uint64_t mask = (std::uint64_t{1} << ti.bits) - 1;
  std::uint64_t u = static_cast<std::uint64_t>(v) & mask;
  if (ti.is_signed && (u >> (ti.bits - 1)) != 0) u |= ~mask;  // sign-extend
  return static_cast<std::int64_t>(u);
}

}  // namespace

std::optional<ValueType> parse_value_type(const std::string& text) {
  std::string up = text;
  std::transform(up.begin(), up.end(), up.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  for (const auto& t : kTypes) {
    if (up == t.name) return t.type;
  }
  return std::nullopt;
}

const char* value_type_name(ValueType type) { return info(type).name; }
int value_bits(ValueType type) { return info(type).bits; }
bool is_signed(ValueType type) { return info(type).is_signed; }
bool is_real(ValueType type) { return info(type).real; }

Memory::Memory(std::vector<AreaInfo> areas) : areas_(std::move(areas)) {
  for (const auto& a : areas_) values_.emplace_back(a.size, 0);
}

int Memory::find(const std::string& name) const {
  for (std::size_t i = 0; i < areas_.size(); ++i) {
    if (areas_[i].name == name) return static_cast<int>(i);
  }
  return -1;
}

std::int64_t Memory::get(std::size_t area, std::size_t i, bool signed_view) const {
  ValueType t = areas_[area].type;
  std::int64_t raw = values_[area][i];
  if (is_real(t)) {
    double d = std::bit_cast<double>(raw);
    if (!(d >= -9.2e18 && d <= 9.2e18)) return 0;
    return static_cast<std::int64_t>(d);
  }
  if (signed_view && !is_signed(t) && value_bits(t) > 1 && value_bits(t) < 64) {
    int bits = value_bits(t);
    std::uint64_t u = static_cast<std::uint64_t>(raw);
    if ((u >> (bits - 1)) != 0) u |= ~((std::uint64_t{1} << bits) - 1);
    return static_cast<std::int64_t>(u);
  }
  return raw;
}

double Memory::get_real(std::size_t area, std::size_t i) const {
  ValueType t = areas_[area].type;
  std::int64_t raw = values_[area][i];
  if (is_real(t)) return std::bit_cast<double>(raw);
  if (t == ValueType::ULInt) return static_cast<double>(static_cast<std::uint64_t>(raw));
  return static_cast<double>(raw);
}

void Memory::store(std::size_t area, std::size_t i, std::int64_t raw) {
  const std::int64_t before = values_[area][i];
  values_[area][i] = raw;
  if (raw != before && on_change_) on_change_({area, i, before, raw});
}

void Memory::set(std::size_t area, std::size_t i, std::int64_t value) {
  ValueType t = areas_[area].type;
  if (is_real(t)) {
    set_real(area, i, static_cast<double>(value));
    return;
  }
  store(area, i, normalize(t, value));
}

void Memory::set_real(std::size_t area, std::size_t i, double value) {
  ValueType t = areas_[area].type;
  if (!is_real(t)) {
    double r = std::round(value);
    set(area, i, r >= 9.2e18 ? std::numeric_limits<std::int64_t>::max()
                 : r <= -9.2e18 ? std::numeric_limits<std::int64_t>::min()
                                : static_cast<std::int64_t>(r));
    return;
  }
  if (t == ValueType::Real) value = static_cast<double>(static_cast<float>(value));
  store(area, i, std::bit_cast<std::int64_t>(value));
}

nlohmann::json Memory::get_json(std::size_t area, std::size_t i) const {
  ValueType t = areas_[area].type;
  if (is_real(t)) return get_real(area, i);
  if (t == ValueType::ULInt) return static_cast<std::uint64_t>(values_[area][i]);
  return values_[area][i];
}

std::string Memory::set_json(std::size_t area, std::size_t i, const nlohmann::json& value) {
  const AreaInfo& a = areas_[area];
  ValueType t = a.type;
  if (value.is_boolean()) {
    set(area, i, value.get<bool>() ? 1 : 0);
    return "";
  }
  if (!value.is_number()) return tr("{0}: a value must be a number", a.name);
  if (is_real(t)) {
    double d = value.get<double>();
    if (t == ValueType::Real && std::isfinite(d) && std::abs(d) > std::numeric_limits<float>::max()) {
      return tr("{0}: {1} does not fit {2}", a.name, value.dump(), value_type_name(t));
    }
    set_real(area, i, d);
    return "";
  }
  if (value.is_number_float()) {
    double d = value.get<double>();
    if (d != std::floor(d)) return tr("{0}: {1} is not a whole number ({2})", a.name, value.dump(), value_type_name(t));
    if (d < -9.2e18 || d > 9.2e18) return tr("{0}: {1} does not fit {2}", a.name, value.dump(), value_type_name(t));
    return set_json(area, i, nlohmann::json(static_cast<std::int64_t>(d)));
  }
  int bits = value_bits(t);
  bool ok;
  if (value.is_number_unsigned()) {
    std::uint64_t u = value.get<std::uint64_t>();
    if (bits == 64) ok = !is_signed(t) || u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    else ok = u < (std::uint64_t{1} << (is_signed(t) ? bits - 1 : bits));
    if (ok) store(area, i, normalize(t, static_cast<std::int64_t>(u)));
  } else {
    std::int64_t v = value.get<std::int64_t>();
    if (bits == 1) ok = v == 0 || v == 1;
    else if (bits == 64) ok = true;  // int64 fits LINT; a negative ULINT is its bit pattern
    else if (is_signed(t)) ok = v >= -(std::int64_t{1} << (bits - 1)) && v < (std::int64_t{1} << (bits - 1));
    else ok = v >= -(std::int64_t{1} << (bits - 1)) && v < (std::int64_t{1} << bits);
    if (ok) store(area, i, normalize(t, v));
  }
  if (!ok) return tr("{0}: {1} does not fit {2}", a.name, value.dump(), value_type_name(t));
  return "";
}

void Memory::clear() {
  for (auto& v : values_) std::fill(v.begin(), v.end(), 0);
}

}  // namespace sekimori::protocol
