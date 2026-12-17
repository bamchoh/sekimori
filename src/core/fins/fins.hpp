#pragma once
// Omron FINS: frames, memory areas, and answering commands from protocol::Memory.
//
// A FINS frame is a 10-byte header (ICF RSV GCT DNA DA1 DA2 SNA SA1 SA2 SID), the command code
// (MRC SRC, 2 bytes) and its parameters. A response has the header with destination and source
// swapped, the command code, the end code (2 bytes) and data. All numbers are big-endian.
//
//   FINS/UDP: one frame per datagram.
//   FINS/TCP: each frame after a 16-byte header ("FINS", length, command, error code), and a
//             node address exchange first (command 0 from the client, 1 back).
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../bytes.hpp"
#include "../fault.hpp"
#include "../protocol/memory.hpp"

namespace sekimori::fins {

namespace cmd {
inline constexpr std::uint16_t memory_read = 0x0101;
inline constexpr std::uint16_t memory_write = 0x0102;
inline constexpr std::uint16_t memory_fill = 0x0103;
inline constexpr std::uint16_t multiple_read = 0x0104;
inline constexpr std::uint16_t cpu_unit_data = 0x0501;
inline constexpr std::uint16_t cpu_unit_status = 0x0601;
inline constexpr std::uint16_t clock_read = 0x0701;
}  // namespace cmd

namespace end {
inline constexpr std::uint16_t normal = 0x0000;
inline constexpr std::uint16_t undefined_command = 0x0401;
inline constexpr std::uint16_t too_long = 0x1001;
inline constexpr std::uint16_t too_short = 0x1002;
inline constexpr std::uint16_t count_mismatch = 0x1003;
inline constexpr std::uint16_t no_area = 0x1101;
inline constexpr std::uint16_t address_range = 0x1103;
inline constexpr std::uint16_t address_exceeds = 0x1104;
inline constexpr std::uint16_t response_too_long = 0x110B;
}  // namespace end

inline constexpr std::size_t header_size = 10;
inline constexpr std::size_t max_frame = 2012;
inline constexpr std::uint16_t max_read = 999;   // words or bits in one memory_read
inline constexpr std::uint8_t icf_response = 0x40;
inline constexpr std::uint8_t icf_no_response = 0x01;

// A command from a name ("memory_read") or a number ("0x0101", "257").
std::optional<std::uint16_t> parse_command(const std::string& text);
std::string command_name(std::uint16_t command);  // "memory_read", or "0x0A01"
const std::vector<std::uint16_t>& known_commands();
std::string end_code_text(std::uint16_t code);   // "0x1103 address out of range"
// The end code without its flag bits (network relay error, PLC fatal / non-fatal error).
inline std::uint16_t main_end_code(std::uint16_t code) { return static_cast<std::uint16_t>(code & 0x7F3F); }

struct Header {
  std::uint8_t icf = 0x80, rsv = 0x00, gct = 0x02;
  std::uint8_t dna = 0, da1 = 0, da2 = 0;
  std::uint8_t sna = 0, sa1 = 0, sa2 = 0;
  std::uint8_t sid = 0;
};
Header reply_header(const Header& request);

struct Frame {
  Header header;
  std::uint16_t command = 0;
  Bytes rest;  // a request's parameters; a response's end code and data
};
Bytes build_frame(const Frame& frame);
std::optional<Frame> parse_frame(const Bytes& bytes, std::string& error);

// Memory areas (CS / CJ codes), in this order: CIO, WR, HR, AR, DM (65536 words each),
// TIM, CNT (present values, 32768 each; one area code, counters from 0x8000), E0 (EM bank 0).
std::vector<protocol::AreaInfo> memory_areas();

// A place in memory: a word, or a bit of a word.
struct Address {
  std::size_t area = 0;
  std::uint32_t word = 0;
  std::uint8_t bit = 0;
  bool is_bit = false;
};
// "DM100", "D100", "CIO10.03", "W5", "TIM3", "C2", "E0_100" (case ignored).
std::optional<Address> parse_address(const std::string& text);
std::string format_address(const Address& address);
// The area code and 3 address bytes for a request. nullopt for a bit of TIM / CNT.
std::optional<Bytes> encode_address(const Address& address);
// The area a code means and the place, or nullopt for an unknown code (end code 1101).
std::optional<Address> decode_address(std::uint8_t code, std::uint16_t word, std::uint8_t bit);

// Answers a command from memory: returns the end code, and data in `data`.
std::uint16_t process(protocol::Memory& memory, std::uint16_t command, const Bytes& params, Bytes& data);

// The command, area and addresses, for fault rules. A multiple read gives its first item.
FaultRequest fault_request(std::uint16_t command, const Bytes& params, std::uint8_t node);

// FINS/TCP.
namespace tcp {
inline constexpr std::uint32_t node_request = 0;
inline constexpr std::uint32_t node_response = 1;
inline constexpr std::uint32_t frame = 2;
inline constexpr std::uint32_t error = 3;

struct Packet {
  std::uint32_t command = 0;
  std::uint32_t error = 0;
  Bytes payload;
};
Bytes wrap(std::uint32_t command, const Bytes& payload, std::uint32_t error = 0);

// Cuts a byte stream into packets. A header that does not start with "FINS" or a length out of
// range is an error: the stream cannot be read further (the caller closes it).
class Framer {
 public:
  // Returns false on an error (in `error`).
  bool feed(const Bytes& data, std::vector<Packet>& out, std::string& error);
  void reset() { buffer_.clear(); }

 private:
  Bytes buffer_;
};
}  // namespace tcp

}  // namespace sekimori::fins
