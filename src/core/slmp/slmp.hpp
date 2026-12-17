#pragma once
// SLMP (Mitsubishi Electric; the MC protocol's 3E / 4E frames), binary code.
//
//   3E request:  50 00, network, PC, I/O (2), station, length (2), timer (2), command (2),
//                subcommand (2), data
//   4E request:  54 00, serial (2), 00 00, then as 3E from the network number
//   response:    D0 00 (4E: D4 00, serial, 00 00), network, PC, I/O, station, length,
//                end code (2), data; on an error the data is the request's route and command
// Numbers are little-endian. The length counts the bytes after it.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../bytes.hpp"
#include "../fault.hpp"
#include "../protocol/memory.hpp"

namespace sekimori::slmp {

namespace cmd {
inline constexpr std::uint16_t batch_read = 0x0401;
inline constexpr std::uint16_t batch_write = 0x1401;
inline constexpr std::uint16_t random_read = 0x0403;
inline constexpr std::uint16_t random_write = 0x1402;
inline constexpr std::uint16_t read_type_name = 0x0101;
inline constexpr std::uint16_t loopback = 0x0619;
}  // namespace cmd

namespace end {
inline constexpr std::uint16_t points = 0xC051;       // too many points
inline constexpr std::uint16_t device_range = 0xC056; // past the device's end
inline constexpr std::uint16_t unsupported = 0xC059;  // command or subcommand
inline constexpr std::uint16_t content = 0xC05C;      // wrong request content
inline constexpr std::uint16_t length = 0xC061;       // data length does not fit
}  // namespace end

inline constexpr std::uint16_t max_words = 960;
inline constexpr std::uint16_t max_bits = 7168;

std::optional<std::uint16_t> parse_command(const std::string& text);  // "batch_read", "0x0401"
std::string command_name(std::uint16_t command);
const std::vector<std::uint16_t>& known_commands();
std::string end_code_text(std::uint16_t code);

struct Route {
  std::uint8_t network = 0;
  std::uint8_t pc = 0xFF;
  std::uint16_t io = 0x03FF;
  std::uint8_t station = 0;
};

struct Frame {
  bool four_e = false;
  std::uint16_t serial = 0;  // 4E only
  Route route;
  std::uint16_t timer = 0;    // request
  std::uint16_t end_code = 0; // response
  Bytes body;  // request: command, subcommand, data; response: data
};
Bytes build_request(const Frame& f);
Bytes build_response(const Frame& f);
// Reads one whole frame. response: a response frame (D0 / D4), else a request (50 / 54).
std::optional<Frame> parse_frame(const Bytes& bytes, bool response, std::string& error);
// Bytes in the frame at the start of buf: 0 when more must arrive, -1 when it is not a frame.
long frame_length(const Bytes& buf, bool response);

// Devices, one memory area each, in the order of memory_areas().
struct Device {
  const char* name;
  std::uint8_t code;
  bool bit;
  bool hex;  // numbers written in hex (X1F)
  std::uint32_t size;
};
const std::vector<Device>& devices();
std::vector<protocol::AreaInfo> memory_areas();

struct Address {
  std::size_t device = 0;
  std::uint32_t number = 0;
};
std::optional<Address> parse_address(const std::string& text);  // "D100", "X1F", "ZR10"
std::string format_address(const Address& a);
// 3 bytes number + 1 byte code (long: 4 + 2, subcommands 0002 / 0003).
Bytes encode_device(const Address& a, bool long_form = false);

// Answers a request body (command, subcommand, data). Returns the end code; data in `data`.
std::uint16_t process(protocol::Memory& memory, const Bytes& body, Bytes& data);

// The command and the first device, for fault rules.
FaultRequest fault_request(const Bytes& body, std::uint8_t pc);

}  // namespace sekimori::slmp
