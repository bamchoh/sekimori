#pragma once
// The values a server holds, for any protocol: named areas, each an array of one type.
//
//   Modbus:      4 areas fixed by the protocol (coils: BOOL[65536], holding_registers: UINT[65536], ...)
//   tag based:   (EtherNet/IP and the like) the server file declares them (Counter: DINT, Speed: REAL[10])
//
// The common parts (`data:`, `simulate:`, the UI's value table, the HTTP API) only use
// this; a protocol maps its requests onto it.
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace sekimori::protocol {

// IEC 61131-3 / CIP elementary types.
enum class ValueType { Bool, SInt, Int, DInt, LInt, USInt, UInt, UDInt, ULInt, Real, LReal };

std::optional<ValueType> parse_value_type(const std::string& text);  // "BOOL", "dint", ...
const char* value_type_name(ValueType type);                         // "BOOL", "DINT", ...
int value_bits(ValueType type);                                      // 1, 8, 16, 32, 64
bool is_signed(ValueType type);
bool is_real(ValueType type);

struct AreaInfo {
  std::string name;
  ValueType type = ValueType::UInt;
  std::uint32_t size = 1;  // elements
};

// One value that a write changed (a write of the same value is not a change).
struct MemoryChange {
  std::size_t area = 0;
  std::size_t index = 0;
  // As stored: an integer type's value, or the bits of a real as a double.
  std::int64_t before = 0;
  std::int64_t after = 0;
};

class Memory {
 public:
  explicit Memory(std::vector<AreaInfo> areas);

  const std::vector<AreaInfo>& areas() const { return areas_; }
  // Index of an area, or -1.
  int find(const std::string& name) const;
  std::mutex& mutex() const { return mutex_; }

  // Hold mutex() around the accessors below. Indexes must be in range (callers check sizes).
  //
  // Integers: the value as the type sees it (INT 65535 is stored as -1).
  // signed_view reads an unsigned type as the signed type of its width (UINT 65535 -> -1).
  std::int64_t get(std::size_t area, std::size_t i, bool signed_view = false) const;
  double get_real(std::size_t area, std::size_t i) const;
  // Stores modulo the type's width (BOOL: non-zero is 1). Reals are rounded to the type.
  void set(std::size_t area, std::size_t i, std::int64_t value);
  void set_real(std::size_t area, std::size_t i, double value);
  bool is_zero(std::size_t area, std::size_t i) const { return values_[area][i] == 0; }

  // A JSON number (BOOL as 0/1).
  nlohmann::json get_json(std::size_t area, std::size_t i) const;
  // Checks the value fits: a signed type takes its range (INT: -32768..32767); an unsigned type
  // also takes negative values as their bit pattern (UINT: -32768..65535, so a register can be
  // written as -1); a real takes any number in its range. Returns an error, or "".
  std::string set_json(std::size_t area, std::size_t i, const nlohmann::json& value);

  // Called on every change of a value, whoever writes it, right after it is stored. It runs in the
  // writer's thread with mutex() held, and may use the accessors above (a set() calls it again).
  void set_on_change(std::function<void(const MemoryChange&)> on_change) { on_change_ = std::move(on_change); }

  void clear();  // does not call on_change

 private:
  void store(std::size_t area, std::size_t i, std::int64_t raw);

  std::function<void(const MemoryChange&)> on_change_;
  std::vector<AreaInfo> areas_;
  std::vector<std::vector<std::int64_t>> values_;  // integers as values, reals as the bits of a double
  mutable std::mutex mutex_;
};

}  // namespace sekimori::protocol
