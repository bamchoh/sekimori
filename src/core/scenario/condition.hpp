#pragma once
// `if:` of a simulate rule or a link: another value of the built-in server that decides whether
// the rule acts: { address: 100, not: 100 } is "while register 100 is not 100".
#include <cstdint>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "../protocol/memory.hpp"

namespace sekimori::scenario {

enum class Compare { Equals, Not, Below, Above };

struct Condition {
  std::string area = "holding_registers";
  std::uint32_t address = 0;
  std::optional<int> bit;  // only this bit of the value
  Compare compare = Compare::Equals;
  nlohmann::json value;  // a negative number compares an unsigned type as signed
};

// Checks a condition against its area. Returns an error, or "".
std::string check_condition(const Condition& c, const protocol::AreaInfo& area);
// Whether an area's type has the bit. Returns an error that starts with `key`, or "".
std::string check_bit(int bit, const protocol::AreaInfo& area, const std::string& key);
// Compares a value as the memory stores it (protocol::MemoryChange) with a value that fits the type.
bool compare_stored(Compare compare, protocol::ValueType type, std::int64_t stored, const nlohmann::json& value);
std::int64_t stored_value(const protocol::Memory& memory, std::size_t area, std::size_t i);
// The caller holds memory.mutex(). False when the area is missing.
bool holds(const Condition& c, const protocol::Memory& memory);

}  // namespace sekimori::scenario
