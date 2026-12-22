#pragma once
// EtherNet/IP explicit messaging: the encapsulation layer, the common packet format, CIP paths and
// the Logix tag services, answered from protocol::Memory (one area per tag).
//
//   encapsulation (24 bytes, little-endian): command, length, session handle, status,
//                                            sender context (8), options; then the data
//   SendRRData (unconnected):  interface handle, timeout, CPF items: null address + 0xB2 data
//   SendUnitData (connected):  CPF items: 0xA1 connection id + 0xB1 (sequence count + data)
//   CIP request:  service, path size (words), path, data
//   CIP reply:    service | 0x80, 0, general status, extended status size (words), extended, data
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../bytes.hpp"
#include "../fault.hpp"
#include "../protocol/memory.hpp"
#include "logix.hpp"

namespace sekimori::enip {

namespace encap {
inline constexpr std::uint16_t nop = 0x0000;
inline constexpr std::uint16_t list_services = 0x0004;
inline constexpr std::uint16_t list_identity = 0x0063;
inline constexpr std::uint16_t list_interfaces = 0x0064;
inline constexpr std::uint16_t register_session = 0x0065;
inline constexpr std::uint16_t unregister_session = 0x0066;
inline constexpr std::uint16_t send_rr_data = 0x006F;
inline constexpr std::uint16_t send_unit_data = 0x0070;
// Status
inline constexpr std::uint32_t invalid_command = 0x0001;
inline constexpr std::uint32_t incorrect_data = 0x0003;
inline constexpr std::uint32_t invalid_session = 0x0064;
inline constexpr std::uint32_t invalid_length = 0x0065;
inline constexpr std::uint32_t unsupported_version = 0x0069;
}  // namespace encap

namespace service {
inline constexpr std::uint8_t get_attributes_all = 0x01;
inline constexpr std::uint8_t get_attribute_list = 0x03;
inline constexpr std::uint8_t get_attribute_single = 0x0E;
inline constexpr std::uint8_t set_attribute_single = 0x10;
inline constexpr std::uint8_t multiple_service = 0x0A;
inline constexpr std::uint8_t read_tag = 0x4C;
inline constexpr std::uint8_t write_tag = 0x4D;
inline constexpr std::uint8_t forward_close = 0x4E;         // to the connection manager
inline constexpr std::uint8_t read_modify_write = 0x4E;     // to a tag
inline constexpr std::uint8_t read_tag_fragmented = 0x52;  // to a tag
inline constexpr std::uint8_t unconnected_send = 0x52;     // to the connection manager
inline constexpr std::uint8_t write_tag_fragmented = 0x53;
inline constexpr std::uint8_t forward_open = 0x54;
inline constexpr std::uint8_t get_instance_attribute_list = 0x55;
inline constexpr std::uint8_t large_forward_open = 0x5B;
}  // namespace service

namespace status {
inline constexpr std::uint8_t success = 0x00;
inline constexpr std::uint8_t connection_failure = 0x01;
inline constexpr std::uint8_t path_segment = 0x04;
inline constexpr std::uint8_t path_unknown = 0x05;
inline constexpr std::uint8_t partial = 0x06;
inline constexpr std::uint8_t not_supported = 0x08;
inline constexpr std::uint8_t attribute_list = 0x0A;  // an attribute of the list failed
inline constexpr std::uint8_t not_enough_data = 0x13;
inline constexpr std::uint8_t attribute_not_supported = 0x14;
inline constexpr std::uint8_t too_much_data = 0x15;
inline constexpr std::uint8_t attribute_list_short = 0x1C;  // fewer attributes than it says
inline constexpr std::uint8_t embedded_failure = 0x1E;
inline constexpr std::uint8_t general = 0xFF;  // Logix: with an extended status
inline constexpr std::uint16_t ext_range = 0x2105;  // past the end of the tag
inline constexpr std::uint16_t ext_type = 0x2107;   // the type does not match
}  // namespace status

std::string status_text(std::uint8_t general, const std::vector<std::uint16_t>& extended = {});
std::optional<std::uint8_t> parse_service(const std::string& text);  // "read_tag", "0x4C"
std::string service_name(std::uint8_t code);
const std::vector<std::uint8_t>& known_services();

// CIP elementary type codes.
std::uint16_t type_code(protocol::ValueType type);
std::optional<protocol::ValueType> type_of_code(std::uint16_t code);
std::size_t type_size(protocol::ValueType type);

struct Encap {
  std::uint16_t command = 0;
  std::uint32_t session = 0;
  std::uint32_t status = 0;
  std::uint64_t context = 0;
  std::uint32_t options = 0;
  Bytes data;
};
inline constexpr std::size_t encap_header = 24;
Bytes build_encap(const Encap& e);
// Length of the packet at the start of buf (0: more must arrive).
std::size_t encap_length(const Bytes& buf);
Encap parse_encap(const Bytes& packet);  // one whole packet

struct CpfItem {
  std::uint16_t type = 0;
  Bytes data;
};
Bytes build_cpf(const std::vector<CpfItem>& items);
std::optional<std::vector<CpfItem>> parse_cpf(const Bytes& data, std::size_t at);

// Paths.
Bytes symbolic_path(const std::string& tag);  // "Counts[3]", "Program:Main.Speed"
Bytes logical_path(std::uint32_t class_id, std::uint32_t instance, std::optional<std::uint32_t> attribute = std::nullopt);
struct Path {
  std::string tag;                     // symbolic segments joined with '.'
  std::vector<std::uint32_t> elements; // element segments
  std::optional<std::uint32_t> class_id, instance, attribute;
  // The symbolic segments in order, each with the element segments after it. A symbol instance
  // (class 0x6B, instance n) is a segment named "@n".
  std::vector<Controller::Segment> segments;
};
// Reads the path segments; nullopt for a segment it does not know.
std::optional<Path> parse_path(const Bytes& bytes);

struct MrRequest {
  std::uint8_t service = 0;
  Bytes path;
  Bytes data;
};
Bytes build_mr_request(const MrRequest& r);
std::optional<MrRequest> parse_mr_request(const Bytes& bytes);

struct MrReply {
  std::uint8_t service = 0;  // with 0x80
  std::uint8_t general = 0;
  std::vector<std::uint16_t> extended;
  Bytes data;
};
Bytes build_mr_reply(const MrReply& r);
std::optional<MrReply> parse_mr_reply(const Bytes& bytes);

// What the message router of the built-in server does with one request. Forward Open / Close
// are the caller's (they change the session); everything else is answered here.
// max_reply: the reply's data bytes that fit in a packet (after the 4-byte reply header).
MrReply process(protocol::Memory& memory, const Controller& controller, const MrRequest& request, std::size_t max_reply);

// The service and the tag, for fault rules: a Multiple Service Packet or an Unconnected Send gives
// its first embedded request's tag.
FaultRequest fault_request(const protocol::Memory& memory, const Controller& controller, const MrRequest& request);

// List Identity's item (CPF type 0x0C). ip: the server's address as the client reaches it (0: unknown).
Bytes identity_item(const Identity& id, std::uint16_t port, std::uint32_t ip = 0);

// A tag's value bytes, and back. JSON numbers as Memory holds them.
void put_value(Bytes& out, const protocol::Memory& m, std::size_t area, std::size_t i);
nlohmann::json value_from(const Bytes& data, std::size_t at, protocol::ValueType type);

}  // namespace sekimori::enip
