#include "condition.hpp"

#include <bit>
#include <compare>

#include "../i18n.hpp"

namespace sekimori::scenario {

using protocol::ValueType;

namespace {
bool compares(Compare op, std::partial_ordering order) {
  switch (op) {
    case Compare::Equals: return order == 0;
    case Compare::Not: return order != 0;
    case Compare::Below: return order < 0;
    case Compare::Above: return order > 0;
  }
  return false;
}
}  // namespace

std::string check_bit(int bit, const protocol::AreaInfo& a, const std::string& key) {
  const int bits = protocol::value_bits(a.type);
  if (bits == 1 || protocol::is_real(a.type)) {
    return tr("{0}: {1} is {2}; it has no bits to pick", key, a.name, protocol::value_type_name(a.type));
  }
  if (bit >= bits) return tr("{0}: {1} is {2}; its bits are 0..{3}", key, a.name, protocol::value_type_name(a.type), bits - 1);
  return "";
}

std::string check_condition(const Condition& c, const protocol::AreaInfo& a) {
  if (c.address >= a.size) return tr("{0}: {1} has {2} values; {3} is past its end", "if", a.name, a.size, c.address);
  if (c.bit) {
    if (std::string err = check_bit(*c.bit, a, "if"); !err.empty()) return err;
  }
  protocol::Memory one({{a.name, c.bit ? ValueType::Bool : a.type, 1}});
  return one.set_json(0, 0, c.value);
}

bool compare_stored(Compare op, ValueType type, std::int64_t stored, const nlohmann::json& value) {
  if (protocol::is_real(type)) {
    // The value as the type holds it: 0.1 in a REAL is not the double 0.1.
    protocol::Memory one({{"", type, 1}});
    one.set_json(0, 0, value);
    return compares(op, std::bit_cast<double>(stored) <=> one.get_real(0, 0));
  }
  if (type == ValueType::ULInt && (value.is_number_unsigned() || value.get<std::int64_t>() >= 0)) {
    return compares(op, static_cast<std::uint64_t>(stored) <=> value.get<std::uint64_t>());
  }
  const auto want = value.get<std::int64_t>();
  if (want < 0 && !protocol::is_signed(type)) {
    protocol::Memory one({{"", type, 1}});
    one.set(0, 0, stored);
    stored = one.get(0, 0, true);
  }
  return compares(op, stored <=> want);
}

std::int64_t stored_value(const protocol::Memory& mem, std::size_t area, std::size_t i) {
  return protocol::is_real(mem.areas()[area].type) ? std::bit_cast<std::int64_t>(mem.get_real(area, i)) : mem.get(area, i);
}

bool holds(const Condition& c, const protocol::Memory& mem) {
  const int found = mem.find(c.area);
  if (found < 0) return false;
  const auto area = static_cast<std::size_t>(found);
  const std::int64_t now = stored_value(mem, area, c.address);
  if (c.bit) return compare_stored(c.compare, ValueType::Bool, (static_cast<std::uint64_t>(now) >> *c.bit) & 1, c.value);
  return compare_stored(c.compare, mem.areas()[area].type, now, c.value);
}

}  // namespace sekimori::scenario
