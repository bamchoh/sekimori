#pragma once
// Modbus PDUs (function code + data): building requests, checking responses,
// and answering requests from a data store.
#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "../bytes.hpp"
#include "../fault.hpp"
#include "../protocol/memory.hpp"

namespace sekimori::modbus {

namespace fc {
inline constexpr std::uint8_t read_coils = 0x01;
inline constexpr std::uint8_t read_discrete_inputs = 0x02;
inline constexpr std::uint8_t read_holding_registers = 0x03;
inline constexpr std::uint8_t read_input_registers = 0x04;
inline constexpr std::uint8_t write_single_coil = 0x05;
inline constexpr std::uint8_t write_single_register = 0x06;
inline constexpr std::uint8_t write_multiple_coils = 0x0F;
inline constexpr std::uint8_t write_multiple_registers = 0x10;
}  // namespace fc

namespace exc_code {
inline constexpr std::uint8_t illegal_function = 0x01;
inline constexpr std::uint8_t illegal_data_address = 0x02;
inline constexpr std::uint8_t illegal_data_value = 0x03;
inline constexpr std::uint8_t server_device_failure = 0x04;
}  // namespace exc_code

// Function code from a name ("read_holding_registers") or a number ("3", "0x03").
std::optional<std::uint8_t> parse_function(const std::string& text);
std::string function_name(std::uint8_t function);
std::string exception_name(std::uint8_t code);

struct Request {
  std::uint8_t function = fc::read_holding_registers;
  std::uint16_t address = 0;
  std::uint16_t count = 1;           // reads, write_multiple_*
  std::vector<std::uint16_t> words;  // write_single_register (1), write_multiple_registers
  std::vector<bool> bits;            // write_single_coil (1), write_multiple_coils
  std::optional<Bytes> raw_pdu;      // send these bytes as the PDU instead
};

// Returns the PDU, or nullopt and an error for a request that cannot be built
// (an unknown function code without raw_pdu, values missing, ...).
std::optional<Bytes> encode_request(const Request& request, std::string& error);

struct ResponseData {
  bool is_exception = false;
  std::uint8_t exc_code = 0;
  std::vector<std::uint16_t> words;  // read_holding/input_registers
  std::vector<bool> bits;            // read_coils/discrete_inputs
};

// Checks a response PDU against the request it answers. Returns nullopt and an error
// when it does not fit (wrong function code, wrong length, write echo differs, ...).
std::optional<ResponseData> decode_response(const Request& request, const Bytes& pdu, std::string& error);

// The areas a Modbus server holds, in this order (the indexes below), 65536 entries each.
namespace area {
inline constexpr std::size_t coils = 0;
inline constexpr std::size_t discrete_inputs = 1;
inline constexpr std::size_t holding_registers = 2;
inline constexpr std::size_t input_registers = 3;
}  // namespace area
std::vector<protocol::AreaInfo> memory_areas();

// The area and addresses a request PDU reads or writes, for fault rules with area / address.
// Function codes without one (and PDUs too short to read) give only the function.
FaultRequest fault_request(const Bytes& request_pdu, std::optional<std::uint32_t> unit);

// Answers a request PDU from memory laid out as memory_areas(). Returns the response PDU
// (normal or exception).
Bytes process_request(protocol::Memory& memory, const Bytes& request_pdu);

}  // namespace sekimori::modbus
