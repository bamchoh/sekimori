// BACnet/IP (ASHRAE 135, Annex J), built on the protocol SDK. The server plays a BACnet device
// with a Device object and analog, binary and multi-state objects.
//
// A message on UDP port 47808 (BAC0h) is BVLC + NPDU + APDU:
//   BVLC: 81h function(1) length(2, the whole message). Original-Unicast-NPDU (0Ah) and
//         Original-Broadcast-NPDU (0Bh) carry an NPDU; Forwarded-NPDU (04h) has the original
//         source's B/IP address (6 bytes) first. The BBMD and foreign device functions are answered
//         with a BVLC-Result NAK (00h, a 2-byte code).
//   NPDU: version 01h, control(1): 80h network layer message, 20h DNET DLEN DADR (and a hop count
//         after the source), 08h SNET SLEN SADR, 04h expecting a reply, 03h priority.
//   APDU: type in the high nibble: 0 confirmed request (flags, max segments / max APDU, invoke ID,
//         service, request), 1 unconfirmed request (service, request), 2 SimpleACK (invoke ID,
//         service), 3 ComplexACK (flags, invoke ID, service, data), 5 Error (invoke ID, service,
//         error class and code as enumerated), 6 Reject (invoke ID, reason), 7 Abort (invoke ID,
//         reason; 71h from the server).
// Values are tagged: tag number in the high nibble, 08h for a context tag, then a length (0..4,
// or 5 and a length byte, 254 + 2 bytes, 255 + 4 bytes), 6 an opening and 7 a closing tag. A
// Boolean application tag holds its value in the length. Application tags: 0 Null, 1 Boolean,
// 2 Unsigned, 3 Signed, 4 Real, 5 Double, 6 Octet string, 7 Character string (a character set
// byte first, 0 UTF-8), 8 Bit string (unused bits first), 9 Enumerated, 10 Date, 11 Time,
// 12 Object identifier (type << 22 | instance). Numbers are big-endian.
//
// Served: Who-Is (unconfirmed 8) -> I-Am (unconfirmed 0, to the sender), ReadProperty (12),
// ReadPropertyMultiple (14), WriteProperty (15). Other confirmed services are rejected
// (unrecognized service); segmented requests and answers that do not fit the client's maximum
// APDU are aborted (segmentation not supported).
#include "protocol.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>

#include "byte_order.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::bacnet {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 47808;
constexpr std::size_t kMaxMessage = 1497;  // BVLC + NPDU + an APDU of 1476
constexpr std::uint32_t kMaxApdu = 1476;
constexpr std::uint32_t kMaxInstance = 4194302;  // 4194303 is the wildcard
constexpr std::uint32_t kWildcard = 4194303;
constexpr std::uint32_t kMaxObjectInstance = 65535;  // objects here (the areas are dense)

constexpr std::uint8_t kBvlc = 0x81;
namespace bvlc {
constexpr std::uint8_t result = 0x00, write_bdt = 0x01, read_bdt = 0x02, read_bdt_ack = 0x03, forwarded = 0x04,
                       register_fd = 0x05, read_fdt = 0x06, read_fdt_ack = 0x07, delete_fdt = 0x08, distribute = 0x09,
                       unicast = 0x0A, broadcast = 0x0B;
}

namespace pdu {
constexpr std::uint8_t confirmed = 0x00, unconfirmed = 0x10, simple_ack = 0x20, complex_ack = 0x30, segment_ack = 0x40,
                       error = 0x50, reject = 0x60, abort = 0x70;
}

namespace svc {
constexpr std::uint8_t read_property = 12, read_property_multiple = 14, write_property = 15, write_property_multiple = 16;
constexpr std::uint8_t i_am = 0, i_have = 1, who_has = 7, who_is = 8;
constexpr std::uint32_t unconfirmed = 0x100;  // fault rules' function for an unconfirmed service
}  // namespace svc

struct Service {
  const char* name;
  std::uint32_t code;
};
const Service kServices[] = {{"read_property", svc::read_property},
                             {"read_property_multiple", svc::read_property_multiple},
                             {"write_property", svc::write_property},
                             {"write_property_multiple", svc::write_property_multiple},
                             {"who_is", svc::unconfirmed + svc::who_is},
                             {"who_has", svc::unconfirmed + svc::who_has},
                             {"i_am", svc::unconfirmed + svc::i_am}};

std::string service_text(std::uint32_t code) {
  for (const auto& s : kServices) {
    if (s.code == code) return s.name;
  }
  return std::to_string(code);
}

namespace prop {
constexpr std::uint32_t all = 8, apdu_timeout = 11, app_version = 12, description = 28, address_binding = 30,
                        event_state = 36, firmware_revision = 44, local_date = 56, local_time = 57, location = 58,
                        max_apdu = 62, model_name = 70, apdu_retries = 73, number_of_states = 74, object_identifier = 75,
                        object_list = 76, object_name = 77, object_type = 79, optional = 80, out_of_service = 81,
                        polarity = 84, present_value = 85, priority_array = 87, object_types_supported = 96,
                        services_supported = 97, protocol_version = 98, relinquish_default = 104, required = 105,
                        segmentation = 107, state_text = 110, status_flags = 111, system_status = 112, units = 117,
                        vendor_id = 120, vendor_name = 121, protocol_revision = 139, database_revision = 155,
                        property_list = 371;
}

struct NamedNumber {
  const char* name;
  std::uint32_t value;
};
const NamedNumber kProperties[] = {
    {"all", prop::all},
    {"apdu-timeout", prop::apdu_timeout},
    {"application-software-version", prop::app_version},
    {"description", prop::description},
    {"device-address-binding", prop::address_binding},
    {"event-state", prop::event_state},
    {"firmware-revision", prop::firmware_revision},
    {"local-date", prop::local_date},
    {"local-time", prop::local_time},
    {"location", prop::location},
    {"max-apdu-length-accepted", prop::max_apdu},
    {"model-name", prop::model_name},
    {"number-of-apdu-retries", prop::apdu_retries},
    {"number-of-states", prop::number_of_states},
    {"object-identifier", prop::object_identifier},
    {"object-list", prop::object_list},
    {"object-name", prop::object_name},
    {"object-type", prop::object_type},
    {"optional", prop::optional},
    {"out-of-service", prop::out_of_service},
    {"polarity", prop::polarity},
    {"present-value", prop::present_value},
    {"priority-array", prop::priority_array},
    {"protocol-object-types-supported", prop::object_types_supported},
    {"protocol-services-supported", prop::services_supported},
    {"protocol-version", prop::protocol_version},
    {"relinquish-default", prop::relinquish_default},
    {"required", prop::required},
    {"segmentation-supported", prop::segmentation},
    {"state-text", prop::state_text},
    {"status-flags", prop::status_flags},
    {"system-status", prop::system_status},
    {"units", prop::units},
    {"vendor-identifier", prop::vendor_id},
    {"vendor-name", prop::vendor_name},
    {"protocol-revision", prop::protocol_revision},
    {"database-revision", prop::database_revision},
    {"property-list", prop::property_list},
};

const NamedNumber kUnits[] = {{"no-units", 95},   {"degrees-celsius", 62}, {"degrees-fahrenheit", 64}, {"percent", 98},
                              {"volts", 5},       {"amperes", 3},          {"kilowatts", 48},          {"kilowatt-hours", 19},
                              {"watts", 47},      {"hertz", 27},           {"pascals", 53},            {"percent-relative-humidity", 29},
                              {"seconds", 73},    {"minutes", 72},         {"hours", 71},              {"liters-per-second", 87}};

namespace err {
constexpr std::uint32_t device = 0, object = 1, property = 2, resources = 3, security = 4, services = 5;
constexpr std::uint32_t other = 0, invalid_data_type = 9, unknown_object = 31, unknown_property = 32,
                        value_out_of_range = 37, write_access_denied = 40, invalid_array_index = 42, not_an_array = 50;
}  // namespace err

struct Error {
  std::uint32_t cls = 0, code = 0;
};

std::string error_text(std::uint32_t cls, std::uint32_t code) {
  static const std::map<std::uint32_t, const char*> classes = {{0, "device"},    {1, "object"},   {2, "property"},
                                                               {3, "resources"}, {4, "security"}, {5, "services"}};
  static const std::map<std::uint32_t, const char*> codes = {
      {0, "other"},           {9, "invalid-data-type"},       {31, "unknown-object"},      {32, "unknown-property"},
      {36, "unsupported-object-type"}, {37, "value-out-of-range"}, {40, "write-access-denied"},
      {42, "invalid-array-index"},     {50, "property-is-not-an-array"}};
  auto c = classes.find(cls);
  auto k = codes.find(code);
  return (c != classes.end() ? std::string(c->second) : std::to_string(cls)) + ": " +
         (k != codes.end() ? std::string(k->second) : std::to_string(code));
}

// The error class an error code is sent with (fault rules give only the code).
std::uint32_t class_of(std::uint32_t code) {
  switch (code) {
    case err::unknown_object:
    case 36: return err::object;
    case err::invalid_data_type:
    case err::unknown_property:
    case err::value_out_of_range:
    case err::write_access_denied:
    case err::invalid_array_index:
    case err::not_an_array:
    case 22:
    case 27: return err::property;
    default: return err::services;
  }
}

std::string reject_text(std::uint32_t r) {
  static const char* names[] = {"other", "buffer-overflow", "inconsistent-parameters", "invalid-parameter-data-type",
                                "invalid-tag", "missing-required-parameter", "parameter-out-of-range",
                                "too-many-arguments", "undefined-enumeration", "unrecognized-service"};
  return r < std::size(names) ? names[r] : std::to_string(r);
}
std::string abort_text(std::uint32_t r) {
  static const char* names[] = {"other", "buffer-overflow", "invalid-apdu-in-this-state",
                                "preempted-by-higher-priority-task", "segmentation-not-supported"};
  return r < std::size(names) ? names[r] : std::to_string(r);
}
namespace reject {
constexpr std::uint8_t invalid_tag = 4, missing_parameter = 5, too_many_arguments = 7, unrecognized_service = 9;
}
constexpr std::uint8_t kAbortSegmentation = 4;

// ---------------------------------------------------------------------------------------------
// Object types

struct ObjType {
  std::uint16_t type;
  const char* short_name;
  const char* name;
  protocol::ValueType value_type;
  bool output;  // commandable by default
  bool input;   // the present value is written only when out of service
};
constexpr std::uint16_t kDevice = 8;
const ObjType kTypes[] = {
    {0, "AI", "analog-input", protocol::ValueType::Real, false, true},
    {1, "AO", "analog-output", protocol::ValueType::Real, true, false},
    {2, "AV", "analog-value", protocol::ValueType::Real, false, false},
    {3, "BI", "binary-input", protocol::ValueType::Bool, false, true},
    {4, "BO", "binary-output", protocol::ValueType::Bool, true, false},
    {5, "BV", "binary-value", protocol::ValueType::Bool, false, false},
    {13, "MSI", "multi-state-input", protocol::ValueType::UInt, false, true},
    {14, "MSO", "multi-state-output", protocol::ValueType::UInt, true, false},
    {19, "MSV", "multi-state-value", protocol::ValueType::UInt, false, false},
};

std::optional<std::size_t> type_index(std::uint32_t type) {
  for (std::size_t i = 0; i < std::size(kTypes); ++i) {
    if (kTypes[i].type == type) return i;
  }
  return std::nullopt;
}

std::string oid_text(std::uint32_t oid) {
  const std::uint32_t type = oid >> 22, instance = oid & 0x3FFFFF;
  if (type == kDevice) return "DEV" + std::to_string(instance);
  if (auto t = type_index(type)) return kTypes[*t].short_name + std::to_string(instance);
  return std::to_string(type) + ":" + std::to_string(instance);
}

std::uint32_t make_oid(std::uint32_t type, std::uint32_t instance) { return type << 22 | (instance & 0x3FFFFF); }

// ---------------------------------------------------------------------------------------------
// Values

struct Value {
  enum class T { Null, Bool, Unsigned, Signed, Real, Double, Octets, String, Bits, Enum, Date, Time, ObjectId } t = T::Null;
  std::uint64_t u = 0;  // Bool, Unsigned, Enum, ObjectId
  std::int64_t i = 0;   // Signed
  double d = 0;         // Real, Double
  std::string s;        // String
  Bytes raw;            // Octets; Bits: the unused bit count, then the bytes; Date, Time: 4 bytes
};

Value v_null() { return {}; }
Value v_of(Value::T t, std::uint64_t u) {
  Value v;
  v.t = t;
  v.u = u;
  return v;
}
Value v_bool(bool b) { return v_of(Value::T::Bool, b ? 1 : 0); }
Value v_uint(std::uint64_t u) { return v_of(Value::T::Unsigned, u); }
Value v_enum(std::uint64_t u) { return v_of(Value::T::Enum, u); }
Value v_oid(std::uint32_t type, std::uint32_t instance) { return v_of(Value::T::ObjectId, make_oid(type, instance)); }
Value v_real(double d) {
  Value v;
  v.t = Value::T::Real;
  v.d = d;
  return v;
}
Value v_str(std::string s) {
  Value v;
  v.t = Value::T::String;
  v.s = std::move(s);
  return v;
}
// count bits, the listed ones set (bit 0 is the first byte's high bit).
Value v_bits(std::uint32_t count, std::initializer_list<std::uint32_t> set) {
  Value v;
  v.t = Value::T::Bits;
  const std::uint32_t bytes = (count + 7) / 8;
  v.raw.assign(bytes + 1, 0);
  v.raw[0] = static_cast<std::uint8_t>(bytes * 8 - count);
  for (auto b : set) {
    if (b < count) v.raw[1 + b / 8] = static_cast<std::uint8_t>(v.raw[1 + b / 8] | (0x80 >> (b % 8)));
  }
  return v;
}

Bytes uint_bytes(std::uint64_t v) {
  Bytes b;
  do {
    b.insert(b.begin(), static_cast<std::uint8_t>(v));
    v >>= 8;
  } while (v != 0);
  return b;
}
Bytes int_bytes(std::int64_t v) {
  Bytes b;
  for (;;) {
    b.insert(b.begin(), static_cast<std::uint8_t>(v));
    const std::int64_t rest = v >> 8;  // arithmetic shift
    if ((rest == 0 && !(b[0] & 0x80)) || (rest == -1 && (b[0] & 0x80))) break;
    v = rest;
  }
  return b;
}

void put_tag(Bytes& o, unsigned number, bool context, std::size_t len) {
  std::uint8_t first = context ? 0x08 : 0x00;
  first = static_cast<std::uint8_t>(first | (number >= 15 ? 0xF0 : number << 4) | (len < 5 ? len : 5));
  o.push_back(first);
  if (number >= 15) o.push_back(static_cast<std::uint8_t>(number));
  if (len >= 5) {
    if (len < 254) {
      o.push_back(static_cast<std::uint8_t>(len));
    } else if (len < 65536) {
      o.push_back(254);
      put_be16(o, static_cast<std::uint16_t>(len));
    } else {
      o.push_back(255);
      put_be32(o, static_cast<std::uint32_t>(len));
    }
  }
}
void put_open(Bytes& o, unsigned n) { o.push_back(static_cast<std::uint8_t>(n << 4 | 0x0E)); }
void put_close(Bytes& o, unsigned n) { o.push_back(static_cast<std::uint8_t>(n << 4 | 0x0F)); }
void put_ctx_uint(Bytes& o, unsigned n, std::uint64_t v) {
  Bytes b = uint_bytes(v);
  put_tag(o, n, true, b.size());
  o.insert(o.end(), b.begin(), b.end());
}
void put_ctx_oid(Bytes& o, unsigned n, std::uint32_t oid) {
  put_tag(o, n, true, 4);
  put_be32(o, oid);
}

void put_value(Bytes& o, const Value& v) {
  auto with = [&](unsigned tag, const Bytes& b) {
    put_tag(o, tag, false, b.size());
    o.insert(o.end(), b.begin(), b.end());
  };
  switch (v.t) {
    case Value::T::Null: o.push_back(0x00); break;
    case Value::T::Bool: o.push_back(static_cast<std::uint8_t>(0x10 | (v.u ? 1 : 0))); break;
    case Value::T::Unsigned: with(2, uint_bytes(v.u)); break;
    case Value::T::Signed: with(3, int_bytes(v.i)); break;
    case Value::T::Real: {
      const float f = static_cast<float>(v.d);
      std::uint32_t bits;
      std::memcpy(&bits, &f, 4);
      Bytes b;
      put_be32(b, bits);
      with(4, b);
      break;
    }
    case Value::T::Double: {
      std::uint64_t bits;
      std::memcpy(&bits, &v.d, 8);
      Bytes b;
      put_be32(b, static_cast<std::uint32_t>(bits >> 32));
      put_be32(b, static_cast<std::uint32_t>(bits));
      with(5, b);
      break;
    }
    case Value::T::Octets: with(6, v.raw); break;
    case Value::T::String: {
      Bytes b{0};  // UTF-8
      b.insert(b.end(), v.s.begin(), v.s.end());
      with(7, b);
      break;
    }
    case Value::T::Bits: with(8, v.raw); break;
    case Value::T::Enum: with(9, uint_bytes(v.u)); break;
    case Value::T::Date: with(10, v.raw); break;
    case Value::T::Time: with(11, v.raw); break;
    case Value::T::ObjectId: {
      Bytes b;
      put_be32(b, static_cast<std::uint32_t>(v.u));
      with(12, b);
      break;
    }
  }
}

struct Tag {
  unsigned number = 0;
  bool context = false;
  enum class Kind { Data, Open, Close } kind = Kind::Data;
  std::size_t at = 0, len = 0;  // the content
  unsigned lvt = 0;             // a Boolean's value
};

// The tag at pos (before end), pos moved past its content; nullopt when it does not fit.
std::optional<Tag> read_tag(const Bytes& b, std::size_t& pos, std::size_t end) {
  if (pos >= end) return std::nullopt;
  Tag t;
  const std::uint8_t x = b[pos++];
  t.number = x >> 4;
  t.context = (x & 0x08) != 0;
  t.lvt = x & 0x07;
  if (t.number == 15) {
    if (pos >= end) return std::nullopt;
    t.number = b[pos++];
  }
  if (t.context && t.lvt == 6) {
    t.kind = Tag::Kind::Open;
    t.at = pos;
    return t;
  }
  if (t.context && t.lvt == 7) {
    t.kind = Tag::Kind::Close;
    t.at = pos;
    return t;
  }
  std::size_t len = t.lvt;
  if (!t.context && t.number == 1) len = 0;  // Boolean: the value is in the tag
  else if (t.lvt == 5) {
    if (pos >= end) return std::nullopt;
    len = b[pos++];
    if (len == 254) {
      if (pos + 2 > end) return std::nullopt;
      len = get_be16(b, pos);
      pos += 2;
    } else if (len == 255) {
      if (pos + 4 > end) return std::nullopt;
      len = get_be32(b, pos);
      pos += 4;
    }
  }
  if (len > end - pos) return std::nullopt;
  t.at = pos;
  t.len = len;
  pos += len;
  return t;
}

std::optional<std::uint64_t> get_uint(const Bytes& b, const Tag& t) {
  if (t.len < 1 || t.len > 8) return std::nullopt;
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < t.len; ++i) v = v << 8 | b[t.at + i];
  return v;
}

std::optional<Value> app_value(const Bytes& b, const Tag& t) {
  if (t.context || t.kind != Tag::Kind::Data) return std::nullopt;
  Value v;
  switch (t.number) {
    case 0: return t.len == 0 ? std::optional<Value>(v_null()) : std::nullopt;
    case 1: return t.lvt <= 1 ? std::optional<Value>(v_bool(t.lvt == 1)) : std::nullopt;
    case 2:
    case 9: {
      auto u = get_uint(b, t);
      if (!u) return std::nullopt;
      return t.number == 2 ? v_uint(*u) : v_enum(*u);
    }
    case 3: {
      auto u = get_uint(b, t);
      if (!u) return std::nullopt;
      v.t = Value::T::Signed;
      const unsigned shift = static_cast<unsigned>(64 - 8 * t.len);
      v.i = shift == 0 ? static_cast<std::int64_t>(*u) : static_cast<std::int64_t>(*u << shift) >> shift;
      return v;
    }
    case 4: {
      if (t.len != 4) return std::nullopt;
      const std::uint32_t bits = get_be32(b, t.at);
      float f;
      std::memcpy(&f, &bits, 4);
      return v_real(f);
    }
    case 5: {
      if (t.len != 8) return std::nullopt;
      const std::uint64_t bits = static_cast<std::uint64_t>(get_be32(b, t.at)) << 32 | get_be32(b, t.at + 4);
      v.t = Value::T::Double;
      std::memcpy(&v.d, &bits, 8);
      return v;
    }
    case 6:
    case 8:
    case 10:
    case 11:
      v.t = t.number == 6 ? Value::T::Octets : t.number == 8 ? Value::T::Bits : t.number == 10 ? Value::T::Date : Value::T::Time;
      if ((t.number == 10 || t.number == 11) && t.len != 4) return std::nullopt;
      if (t.number == 8 && t.len < 1) return std::nullopt;
      v.raw.assign(b.begin() + static_cast<std::ptrdiff_t>(t.at), b.begin() + static_cast<std::ptrdiff_t>(t.at + t.len));
      return v;
    case 7:
      if (t.len < 1) return std::nullopt;
      v.t = Value::T::String;
      v.s.assign(b.begin() + static_cast<std::ptrdiff_t>(t.at + 1), b.begin() + static_cast<std::ptrdiff_t>(t.at + t.len));
      return v;
    case 12:
      if (t.len != 4) return std::nullopt;
      return v_of(Value::T::ObjectId, get_be32(b, t.at));
    default: return std::nullopt;
  }
}

std::string hex_of(const Bytes& b, std::size_t at, std::size_t n) {
  std::string out;
  char buf[4];
  for (std::size_t i = 0; i < n; ++i) {
    std::snprintf(buf, sizeof buf, "%02X", b[at + i]);
    out += buf;
  }
  return out;
}

nlohmann::json to_json(const Value& v) {
  char buf[64];
  switch (v.t) {
    case Value::T::Null: return "null";
    case Value::T::Bool:
    case Value::T::Unsigned:
    case Value::T::Enum: return v.u;
    case Value::T::Signed: return v.i;
    case Value::T::Real:
      std::snprintf(buf, sizeof buf, "%.7g", v.d);
      return std::strtod(buf, nullptr);
    case Value::T::Double: return v.d;
    case Value::T::Octets: return hex_of(v.raw, 0, v.raw.size());
    case Value::T::String: return v.s;
    case Value::T::Bits: {
      std::string s;
      const std::size_t count = (v.raw.size() - 1) * 8 - std::min<std::size_t>(v.raw[0], 7);
      for (std::size_t i = 0; i < count; ++i) s += (v.raw[1 + i / 8] & (0x80 >> (i % 8))) ? '1' : '0';
      return s;
    }
    case Value::T::Date:
      std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", 1900 + v.raw[0], v.raw[1], v.raw[2]);
      return std::string(buf);
    case Value::T::Time:
      std::snprintf(buf, sizeof buf, "%02d:%02d:%02d.%02d", v.raw[0], v.raw[1], v.raw[2], v.raw[3]);
      return std::string(buf);
    case Value::T::ObjectId: return oid_text(static_cast<std::uint32_t>(v.u));
  }
  return nullptr;
}

// The values between an opening tag (already read) and its closing tag `close`, as JSON: application
// values; a context value as its bytes in hex; nested opening and closing tags are skipped.
bool decode_values(const Bytes& b, std::size_t& pos, std::size_t end, unsigned close, nlohmann::json& out) {
  int depth = 0;
  while (pos < end) {
    auto t = read_tag(b, pos, end);
    if (!t) return false;
    if (t->kind == Tag::Kind::Open) {
      ++depth;
    } else if (t->kind == Tag::Kind::Close) {
      if (depth == 0) return t->number == close;
      --depth;
    } else if (t->context) {
      out.push_back(hex_of(b, t->at, t->len));
    } else {
      auto v = app_value(b, *t);
      if (!v) return false;
      out.push_back(to_json(*v));
    }
  }
  return false;
}

// ---------------------------------------------------------------------------------------------
// BVLC and NPDU

Bytes bvlc_wrap(std::uint8_t function, const Bytes& npdu) {
  Bytes out{kBvlc, function};
  put_be16(out, static_cast<std::uint16_t>(4 + npdu.size()));
  out.insert(out.end(), npdu.begin(), npdu.end());
  return out;
}

struct Npdu {
  bool network_message = false;
  std::optional<std::uint16_t> dnet, snet;
  Bytes dadr, sadr;
  std::size_t apdu = 0;  // where the APDU starts
};

std::optional<Npdu> parse_npdu(const Bytes& b, std::size_t at) {
  if (at + 2 > b.size() || b[at] != 0x01) return std::nullopt;
  Npdu n;
  const std::uint8_t control = b[at + 1];
  std::size_t p = at + 2;
  auto address = [&](std::optional<std::uint16_t>& net, Bytes& adr) {
    if (p + 3 > b.size()) return false;
    net = get_be16(b, p);
    const std::size_t len = b[p + 2];
    p += 3;
    if (p + len > b.size()) return false;
    adr.assign(b.begin() + static_cast<std::ptrdiff_t>(p), b.begin() + static_cast<std::ptrdiff_t>(p + len));
    p += len;
    return true;
  };
  if ((control & 0x20) && !address(n.dnet, n.dadr)) return std::nullopt;
  if ((control & 0x08) && !address(n.snet, n.sadr)) return std::nullopt;
  if (control & 0x20) {
    if (p >= b.size()) return std::nullopt;
    ++p;  // hop count
  }
  if (control & 0x80) n.network_message = true;
  n.apdu = p;
  return n;
}

// An answer's NPDU: to the request's source network when it came through a router.
Bytes npdu_to(const Npdu* request) {
  Bytes out{0x01, 0x00};
  if (request && request->snet) {
    out[1] = 0x20;
    put_be16(out, *request->snet);
    out.push_back(static_cast<std::uint8_t>(request->sadr.size()));
    out.insert(out.end(), request->sadr.begin(), request->sadr.end());
    out.push_back(0xFF);  // hop count
  }
  return out;
}

// The BVLC message at the start of buf (a stream), or 0 when more is needed; sets bad when the
// first bytes are not a BVLC header.
std::size_t message_length(const Bytes& buf, bool& bad) {
  bad = false;
  if (buf.empty()) return 0;
  if (buf[0] != kBvlc) {
    bad = true;
    return 0;
  }
  if (buf.size() < 4) return 0;
  const std::size_t len = get_be16(buf, 2);
  if (len < 4 || len > kMaxMessage) {
    bad = true;
    return 0;
  }
  return buf.size() >= len ? len : 0;
}

// ---------------------------------------------------------------------------------------------
// Server configuration

struct ObjectConfig {
  std::size_t type = 0;  // in kTypes
  std::uint32_t instance = 0;
  std::string name, description;
  std::uint32_t units = 95;  // no-units
  std::uint32_t states = 3;  // multi-state
  std::vector<std::string> state_text;
  std::optional<double> value;
  bool commandable = false;
  std::optional<double> relinquish_default;
};

std::vector<ObjectConfig> default_objects() {
  std::vector<ObjectConfig> out;
  auto add = [&](std::size_t type, std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i) {
      ObjectConfig o;
      o.type = type;
      o.instance = i;
      o.name = kTypes[type].short_name + std::to_string(i);
      o.commandable = kTypes[type].output;
      out.push_back(o);
    }
  };
  add(0, 4);  // AI
  add(1, 2);  // AO
  add(2, 4);  // AV
  add(3, 4);  // BI
  add(4, 2);  // BO
  add(5, 4);  // BV
  add(6, 1);  // MSI
  add(7, 1);  // MSO
  add(8, 2);  // MSV
  return out;
}

struct ServerConfig : protocol::Options {
  std::uint32_t device_instance = 1234;
  std::string device_name = "sekimori";
  std::uint32_t vendor_id = 0;
  std::vector<ObjectConfig> objects = default_objects();
};

enum class Kind { Analog, Binary, Multi };
Kind kind_of(const ObjType& t) {
  if (t.value_type == protocol::ValueType::Real) return Kind::Analog;
  if (t.value_type == protocol::ValueType::Bool) return Kind::Binary;
  return Kind::Multi;
}

// ---------------------------------------------------------------------------------------------
// Server

struct SessionState {
  Bytes buf;
};

struct Answer {
  enum class Type { Simple, Complex, Error, Reject, Abort, None } type = Type::Simple;
  Bytes data;
  Error error;
  std::uint8_t reason = 0;  // Reject, Abort
  FaultRequest fault;
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) cfg_ = *o;
    auto& m = memory();
    std::lock_guard lock(m.mutex());
    for (const auto& c : cfg_.objects) {
      Object o;
      o.cfg = c;
      o.area = m.find(kTypes[c.type].short_name);
      o.name = c.name;
      o.description = c.description;
      const Kind k = kind_of(kTypes[c.type]);
      const double fallback = k == Kind::Multi ? 1 : 0;
      o.relinquish = c.relinquish_default.value_or(c.commandable ? c.value.value_or(fallback) : fallback);
      if (o.area >= 0 && m.is_zero(static_cast<std::size_t>(o.area), c.instance)) {
        const double v = c.value.value_or(c.commandable ? o.relinquish : fallback);
        if (k == Kind::Analog) m.set_real(static_cast<std::size_t>(o.area), c.instance, v);
        else m.set(static_cast<std::size_t>(o.area), c.instance, static_cast<std::int64_t>(v));
      }
      objects_.push_back(std::move(o));
    }
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    if (s->channel->is_datagram()) {
      on_message(s, data);
      return;
    }
    s->buf.insert(s->buf.end(), data.begin(), data.end());
    for (;;) {
      bool bad = false;
      const std::size_t n = message_length(s->buf, bad);
      if (bad) {
        std::size_t i = 1;
        while (i < s->buf.size() && s->buf[i] != kBvlc) ++i;
        info(s, tr("{0} bytes that are not a {1} frame; discarded", i, "BACnet/IP"));
        s->buf.erase(s->buf.begin(), s->buf.begin() + static_cast<std::ptrdiff_t>(i));
        continue;
      }
      if (n == 0) return;
      Bytes m(s->buf.begin(), s->buf.begin() + static_cast<std::ptrdiff_t>(n));
      s->buf.erase(s->buf.begin(), s->buf.begin() + static_cast<std::ptrdiff_t>(n));
      on_message(s, m);
    }
  }

 private:
  struct Object {
    ObjectConfig cfg;
    int area = -1;
    bool out_of_service = false;
    std::array<std::optional<double>, 16> priority{};
    double relinquish = 0;
    std::string name, description;
  };

  void on_message(const SessionPtr& s, const Bytes& b) {
    if (b.size() < 4 || b[0] != kBvlc || get_be16(b, 2) != b.size()) {
      info(s, tr("{0} bytes that are not a {1} frame; discarded", b.size(), "BACnet/IP"));
      return;
    }
    const std::uint8_t function = b[1];
    std::size_t at = 4;
    switch (function) {
      case bvlc::unicast:
      case bvlc::broadcast: break;
      case bvlc::forwarded: at = 10; break;
      case bvlc::write_bdt:
      case bvlc::read_bdt:
      case bvlc::register_fd:
      case bvlc::read_fdt:
      case bvlc::delete_fdt:
      case bvlc::distribute: {
        // Not a BBMD: a NAK for each (the codes are 0010h, 0020h, 0030h, 0040h, 0050h, 0060h).
        static const std::map<std::uint8_t, std::uint16_t> codes = {{bvlc::write_bdt, 0x10}, {bvlc::read_bdt, 0x20},
                                                                    {bvlc::register_fd, 0x30}, {bvlc::read_fdt, 0x40},
                                                                    {bvlc::delete_fdt, 0x50}, {bvlc::distribute, 0x60}};
        Bytes out{kBvlc, bvlc::result, 0, 6};
        put_be16(out, codes.at(function));
        info(s, tr("BVLC function {0}: not a BBMD, answered with a NAK", function));
        reply(s, std::move(out), std::nullopt);
        return;
      }
      default: info(s, tr("BVLC function {0}; no response", function)); return;
    }
    auto npdu = parse_npdu(b, at);
    if (!npdu || npdu->apdu >= b.size()) {
      info(s, tr("a frame too short for {0}; no response", "BACnet/IP"));
      return;
    }
    if (npdu->network_message) {
      info(s, tr("a network layer message; no response"));
      return;
    }
    if (npdu->dnet && *npdu->dnet != 0xFFFF) {
      info(s, tr("for network {0}: not a router; no response", *npdu->dnet));
      return;
    }
    const std::size_t a = npdu->apdu;
    const std::uint8_t type = b[a] & 0xF0;
    if (type == pdu::unconfirmed) {
      on_unconfirmed(s, *npdu, b, a);
      return;
    }
    if (type != pdu::confirmed) {
      info(s, tr("an APDU of type {0}, not a request; no response", b[a] >> 4));
      return;
    }
    if (b.size() < a + 4) {
      info(s, tr("a frame too short for {0}; no response", "BACnet/IP"));
      return;
    }
    const std::uint8_t invoke = b[a + 2];
    std::uint8_t service = b[a + 3];
    static const std::uint32_t sizes[] = {50, 128, 206, 480, 1024, 1476};
    const std::uint32_t max_apdu = (b[a + 1] & 0x0F) < 6 ? sizes[b[a + 1] & 0x0F] : kMaxApdu;
    Answer ans;
    if (b[a] & 0x08) {
      ans.type = Answer::Type::Abort;
      ans.reason = kAbortSegmentation;
      if (b.size() >= a + 6) service = b[a + 5];
    } else {
      auto& m = memory();
      std::lock_guard lock(m.mutex());
      ans = confirmed(service, b, a + 4, b.size());
    }
    ans.fault.function = service;
    ans.fault.unit = cfg_.device_instance;
    auto rule = select_fault(s, ans.fault);
    std::uint8_t out_invoke = invoke, out_service = service;
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t code) {
      ans.type = Answer::Type::Error;
      ans.error = {class_of(code), code};
    };
    faults.wrong_transaction_id = [&] { out_invoke = static_cast<std::uint8_t>(out_invoke + 1); };
    faults.wrong_function = [&] { out_service = static_cast<std::uint8_t>(out_service + 1); };
    faults.edit(rule);
    Bytes apdu;
    switch (ans.type) {
      case Answer::Type::Simple: apdu = {pdu::simple_ack, out_invoke, out_service}; break;
      case Answer::Type::Complex:
        apdu = {pdu::complex_ack, out_invoke, out_service};
        apdu.insert(apdu.end(), ans.data.begin(), ans.data.end());
        if (apdu.size() > max_apdu) {
          info(s, tr("the answer ({0} bytes) does not fit the client's maximum APDU ({1}); aborted", apdu.size(), max_apdu));
          apdu = {static_cast<std::uint8_t>(pdu::abort | 1), out_invoke, kAbortSegmentation};
        }
        break;
      case Answer::Type::Error:
        apdu = {pdu::error, out_invoke, out_service};
        put_value(apdu, v_enum(ans.error.cls));
        put_value(apdu, v_enum(ans.error.code));
        break;
      case Answer::Type::Reject: apdu = {pdu::reject, out_invoke, ans.reason}; break;
      case Answer::Type::Abort: apdu = {static_cast<std::uint8_t>(pdu::abort | 1), out_invoke, ans.reason}; break;
      case Answer::Type::None: return;
    }
    Bytes npdu_out = npdu_to(&*npdu);
    npdu_out.insert(npdu_out.end(), apdu.begin(), apdu.end());
    Bytes out = bvlc_wrap(bvlc::unicast, npdu_out);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  void on_unconfirmed(const SessionPtr& s, const Npdu& npdu, const Bytes& b, std::size_t a) {
    if (b.size() < a + 2) {
      info(s, tr("a frame too short for {0}; no response", "BACnet/IP"));
      return;
    }
    const std::uint8_t service = b[a + 1];
    if (service != svc::who_is) {
      info(s, tr("unconfirmed service {0}; no response", service_text(svc::unconfirmed + service)));
      return;
    }
    // Who-Is: [0] low limit, [1] high limit (both or neither)
    std::size_t p = a + 2;
    std::optional<std::uint64_t> low, high;
    if (p < b.size()) {
      auto t0 = read_tag(b, p, b.size());
      auto t1 = t0 ? read_tag(b, p, b.size()) : std::nullopt;
      if (t0 && t1 && t0->context && t1->context && t0->number == 0 && t1->number == 1) {
        low = get_uint(b, *t0);
        high = get_uint(b, *t1);
      }
      if (!low || !high || p != b.size()) {
        info(s, tr("a Who-Is that cannot be read; no response"));
        return;
      }
    }
    if (low && (cfg_.device_instance < *low || cfg_.device_instance > *high)) {
      info(s, tr("Who-Is for {0}..{1}, not device {2}; no response", *low, *high, cfg_.device_instance));
      return;
    }
    FaultRequest fr;
    fr.function = svc::unconfirmed + svc::who_is;
    fr.unit = cfg_.device_instance;
    auto rule = select_fault(s, fr);
    std::uint8_t out_service = svc::i_am;
    protocol::ResponseFaults faults;
    faults.wrong_function = [&] { out_service = svc::i_have; };
    faults.edit(rule);
    Bytes apdu{pdu::unconfirmed, out_service};
    put_value(apdu, v_oid(kDevice, cfg_.device_instance));
    put_value(apdu, v_uint(kMaxApdu));
    put_value(apdu, v_enum(3));  // no segmentation
    put_value(apdu, v_uint(cfg_.vendor_id));
    Bytes npdu_out = npdu_to(&npdu);
    npdu_out.insert(npdu_out.end(), apdu.begin(), apdu.end());
    Bytes out = bvlc_wrap(bvlc::unicast, npdu_out);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  static Answer rejected(std::uint8_t reason) {
    Answer a;
    a.type = Answer::Type::Reject;
    a.reason = reason;
    return a;
  }
  static Answer failed(Error e) {
    Answer a;
    a.type = Answer::Type::Error;
    a.error = e;
    return a;
  }

  // An object identifier: the device (nullptr in *device_out = true), an object, or none.
  struct Target {
    bool found = false;
    bool device = false;
    Object* object = nullptr;
    std::uint32_t oid = 0;
  };
  Target resolve(std::uint32_t oid) {
    Target t;
    const std::uint32_t type = oid >> 22, instance = oid & 0x3FFFFF;
    if (type == kDevice && (instance == cfg_.device_instance || instance == kWildcard)) {
      t.found = t.device = true;
      t.oid = make_oid(kDevice, cfg_.device_instance);
      return t;
    }
    for (auto& o : objects_) {
      if (kTypes[o.cfg.type].type == type && o.cfg.instance == instance) {
        t.found = true;
        t.object = &o;
        t.oid = oid;
        return t;
      }
    }
    t.oid = oid;
    return t;
  }

  void fill_fault(FaultRequest& f, const Target& t) {
    if (t.object) {
      f.area = kTypes[t.object->cfg.type].short_name;
      f.address = t.object->cfg.instance;
      f.count = 1;
    }
  }

  // Memory lock held from here down.
  Answer confirmed(std::uint8_t service, const Bytes& b, std::size_t p, std::size_t end) {
    switch (service) {
      case svc::read_property: return read_property(b, p, end);
      case svc::read_property_multiple: return read_property_multiple(b, p, end);
      case svc::write_property: return write_property(b, p, end);
      default: return rejected(reject::unrecognized_service);
    }
  }

  // [0] object identifier, [1] property, [2] array index (optional)
  struct PropertyRef {
    std::uint32_t oid = 0, property = 0;
    std::optional<std::uint32_t> index;
  };
  static std::optional<std::uint8_t> read_ref(const Bytes& b, std::size_t& p, std::size_t end, PropertyRef& r, bool with_oid,
                                              unsigned first_tag) {
    if (with_oid) {
      auto t = read_tag(b, p, end);
      if (!t) return reject::missing_parameter;
      if (!t->context || t->number != 0 || t->kind != Tag::Kind::Data || t->len != 4) return reject::invalid_tag;
      r.oid = get_be32(b, t->at);
    }
    std::size_t q = p;
    auto t = read_tag(b, q, end);
    if (!t) return reject::missing_parameter;
    if (!t->context || t->number != first_tag || t->kind != Tag::Kind::Data) return reject::invalid_tag;
    auto v = get_uint(b, *t);
    if (!v || t->len > 4) return reject::invalid_tag;
    r.property = static_cast<std::uint32_t>(*v);
    p = q;
    auto u = read_tag(b, q, end);
    if (u && u->context && u->number == first_tag + 1 && u->kind == Tag::Kind::Data) {
      auto i = get_uint(b, *u);
      if (!i || u->len > 4) return reject::invalid_tag;
      r.index = static_cast<std::uint32_t>(*i);
      p = q;
    }
    return std::nullopt;
  }

  Answer read_property(const Bytes& b, std::size_t p, std::size_t end) {
    PropertyRef r;
    if (auto bad = read_ref(b, p, end, r, true, 1)) return rejected(*bad);
    if (p != end) return rejected(reject::too_many_arguments);
    Target t = resolve(r.oid);
    Answer a;
    fill_fault(a.fault, t);
    if (!t.found) return keep_fault(failed({err::object, err::unknown_object}), a);
    if (r.property == prop::all || r.property == prop::required || r.property == prop::optional)
      return keep_fault(failed({err::services, err::other}), a);  // only for ReadPropertyMultiple
    Bytes value;
    if (auto e = read_value(t, r.property, r.index, value)) return keep_fault(failed(*e), a);
    a.type = Answer::Type::Complex;
    put_ctx_oid(a.data, 0, t.oid);
    put_ctx_uint(a.data, 1, r.property);
    if (r.index) put_ctx_uint(a.data, 2, *r.index);
    put_open(a.data, 3);
    a.data.insert(a.data.end(), value.begin(), value.end());
    put_close(a.data, 3);
    return a;
  }

  static Answer keep_fault(Answer x, const Answer& from) {
    x.fault = from.fault;
    return x;
  }

  Answer read_property_multiple(const Bytes& b, std::size_t p, std::size_t end) {
    Answer a;
    a.type = Answer::Type::Complex;
    bool first = true;
    if (p >= end) return rejected(reject::missing_parameter);
    while (p < end) {
      auto t = read_tag(b, p, end);
      if (!t || !t->context || t->number != 0 || t->kind != Tag::Kind::Data || t->len != 4) return rejected(reject::invalid_tag);
      const std::uint32_t oid = get_be32(b, t->at);
      auto open = read_tag(b, p, end);
      if (!open || open->kind != Tag::Kind::Open || open->number != 1) return rejected(reject::invalid_tag);
      std::vector<PropertyRef> refs;
      for (;;) {
        std::size_t q = p;
        auto c = read_tag(b, q, end);
        if (!c) return rejected(reject::missing_parameter);
        if (c->kind == Tag::Kind::Close && c->number == 1) {
          p = q;
          break;
        }
        PropertyRef r;
        if (auto bad = read_ref(b, p, end, r, false, 0)) return rejected(*bad);
        refs.push_back(r);
      }
      if (refs.empty()) return rejected(reject::missing_parameter);
      Target target = resolve(oid);
      if (first) {
        fill_fault(a.fault, target);
        first = false;
      }
      put_ctx_oid(a.data, 0, target.oid);
      put_open(a.data, 1);
      for (const auto& r : refs) {
        const bool many = r.property == prop::all || r.property == prop::required || r.property == prop::optional;
        if (!target.found || (many && r.index)) {
          put_ctx_uint(a.data, 2, r.property);
          if (r.index) put_ctx_uint(a.data, 3, *r.index);
          put_open(a.data, 5);
          put_value(a.data, v_enum(target.found ? err::property : err::object));
          put_value(a.data, v_enum(target.found ? err::invalid_array_index : err::unknown_object));
          put_close(a.data, 5);
          continue;
        }
        std::vector<std::uint32_t> list;
        if (many) {
          if (r.property != prop::optional) list = properties(target);
        } else {
          list.push_back(r.property);
        }
        for (auto pid : list) {
          Bytes value;
          auto e = read_value(target, pid, many ? std::nullopt : r.index, value);
          put_ctx_uint(a.data, 2, pid);
          if (!many && r.index) put_ctx_uint(a.data, 3, *r.index);
          if (e) {
            put_open(a.data, 5);
            put_value(a.data, v_enum(e->cls));
            put_value(a.data, v_enum(e->code));
            put_close(a.data, 5);
          } else {
            put_open(a.data, 4);
            a.data.insert(a.data.end(), value.begin(), value.end());
            put_close(a.data, 4);
          }
        }
      }
      put_close(a.data, 1);
    }
    return a;
  }

  Answer write_property(const Bytes& b, std::size_t p, std::size_t end) {
    PropertyRef r;
    if (auto bad = read_ref(b, p, end, r, true, 1)) return rejected(*bad);
    auto open = read_tag(b, p, end);
    if (!open) return rejected(reject::missing_parameter);
    if (open->kind != Tag::Kind::Open || open->number != 3) return rejected(reject::invalid_tag);
    const std::size_t value_at = p;
    std::size_t value_end = p;
    int depth = 0;
    for (;;) {
      std::size_t before = p;
      auto t = read_tag(b, p, end);
      if (!t) return rejected(reject::missing_parameter);
      if (t->kind == Tag::Kind::Open) ++depth;
      if (t->kind == Tag::Kind::Close) {
        if (depth == 0) {
          if (t->number != 3) return rejected(reject::invalid_tag);
          value_end = before;
          break;
        }
        --depth;
      }
    }
    std::optional<std::uint32_t> priority;
    if (p < end) {
      auto t = read_tag(b, p, end);
      if (!t || !t->context || t->number != 4 || t->kind != Tag::Kind::Data) return rejected(reject::invalid_tag);
      auto v = get_uint(b, *t);
      if (!v) return rejected(reject::invalid_tag);
      if (*v < 1 || *v > 16) return rejected(6);  // parameter out of range
      priority = static_cast<std::uint32_t>(*v);
    }
    if (p != end) return rejected(reject::too_many_arguments);
    Target t = resolve(r.oid);
    Answer a;
    fill_fault(a.fault, t);
    if (!t.found) return keep_fault(failed({err::object, err::unknown_object}), a);
    // one application value
    std::size_t q = value_at;
    auto tag = read_tag(b, q, value_end);
    std::optional<Value> v = tag ? app_value(b, *tag) : std::nullopt;
    if (!v || q != value_end) return keep_fault(failed({err::property, err::invalid_data_type}), a);
    if (auto e = write_value(t, r.property, r.index, *v, priority)) return keep_fault(failed(*e), a);
    a.type = Answer::Type::Simple;
    return a;
  }

  // ---- properties

  std::vector<std::uint32_t> properties(const Target& t) const {
    if (t.device) {
      return {prop::object_identifier, prop::object_name, prop::object_type, prop::system_status, prop::vendor_name,
              prop::vendor_id, prop::model_name, prop::firmware_revision, prop::app_version, prop::protocol_version,
              prop::protocol_revision, prop::services_supported, prop::object_types_supported, prop::object_list,
              prop::max_apdu, prop::segmentation, prop::apdu_timeout, prop::apdu_retries, prop::address_binding,
              prop::database_revision, prop::description, prop::location, prop::local_date, prop::local_time,
              prop::property_list};
    }
    const Object& o = *t.object;
    const ObjType& ty = kTypes[o.cfg.type];
    std::vector<std::uint32_t> out = {prop::object_identifier, prop::object_name, prop::object_type, prop::present_value,
                                      prop::status_flags, prop::event_state, prop::out_of_service};
    switch (kind_of(ty)) {
      case Kind::Analog: out.push_back(prop::units); break;
      case Kind::Binary:
        if (ty.type != 5) out.push_back(prop::polarity);
        break;
      case Kind::Multi:
        out.push_back(prop::number_of_states);
        if (!o.cfg.state_text.empty()) out.push_back(prop::state_text);
        break;
    }
    if (o.cfg.commandable) {
      out.push_back(prop::priority_array);
      out.push_back(prop::relinquish_default);
    }
    out.push_back(prop::description);
    out.push_back(prop::property_list);
    return out;
  }

  Value pv_value(const Object& o, double v) const {
    switch (kind_of(kTypes[o.cfg.type])) {
      case Kind::Analog: return v_real(v);
      case Kind::Binary: return v_enum(v != 0 ? 1 : 0);
      default: return v_uint(static_cast<std::uint64_t>(v));
    }
  }
  double present_value(const Object& o) const {
    if (o.area < 0) return 0;
    const auto& m = const_cast<Server*>(this)->memory();
    if (kind_of(kTypes[o.cfg.type]) == Kind::Analog) return m.get_real(static_cast<std::size_t>(o.area), o.cfg.instance);
    return static_cast<double>(m.get(static_cast<std::size_t>(o.area), o.cfg.instance));
  }

  static Value now_value(bool date) {
    std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    Value v;
    if (date) {
      v.t = Value::T::Date;
      v.raw = {static_cast<std::uint8_t>(tm.tm_year), static_cast<std::uint8_t>(tm.tm_mon + 1),
               static_cast<std::uint8_t>(tm.tm_mday), static_cast<std::uint8_t>(tm.tm_wday == 0 ? 7 : tm.tm_wday)};
    } else {
      v.t = Value::T::Time;
      v.raw = {static_cast<std::uint8_t>(tm.tm_hour), static_cast<std::uint8_t>(tm.tm_min), static_cast<std::uint8_t>(tm.tm_sec), 0};
    }
    return v;
  }

  // The property's value(s), encoded, or an error.
  std::optional<Error> read_value(const Target& t, std::uint32_t pid, std::optional<std::uint32_t> index, Bytes& out) {
    const auto list = properties(t);
    if (std::find(list.begin(), list.end(), pid) == list.end()) return Error{err::property, err::unknown_property};
    std::vector<Value> vals;
    bool array = false;
    if (t.device) {
      switch (pid) {
        case prop::object_identifier: vals = {v_oid(kDevice, cfg_.device_instance)}; break;
        case prop::object_name: vals = {v_str(cfg_.device_name)}; break;
        case prop::object_type: vals = {v_enum(kDevice)}; break;
        case prop::system_status: vals = {v_enum(0)}; break;  // operational
        case prop::vendor_name: vals = {v_str("sekimori")}; break;
        case prop::vendor_id: vals = {v_uint(cfg_.vendor_id)}; break;
        case prop::model_name: vals = {v_str("sekimori BACnet/IP server")}; break;
        case prop::firmware_revision:
        case prop::app_version: vals = {v_str("1.0")}; break;
        case prop::protocol_version: vals = {v_uint(1)}; break;
        case prop::protocol_revision: vals = {v_uint(14)}; break;
        case prop::services_supported:
          vals = {v_bits(40, {svc::read_property, svc::read_property_multiple, svc::write_property, 26 /* i-Am */,
                              34 /* who-Is */})};
          break;
        case prop::object_types_supported: vals = {v_bits(32, {0, 1, 2, 3, 4, 5, 8, 13, 14, 19})}; break;
        case prop::object_list:
          array = true;
          vals.push_back(v_oid(kDevice, cfg_.device_instance));
          for (const auto& o : objects_) vals.push_back(v_oid(kTypes[o.cfg.type].type, o.cfg.instance));
          break;
        case prop::max_apdu: vals = {v_uint(kMaxApdu)}; break;
        case prop::segmentation: vals = {v_enum(3)}; break;  // no segmentation
        case prop::apdu_timeout: vals = {v_uint(3000)}; break;
        case prop::apdu_retries: vals = {v_uint(3)}; break;
        case prop::address_binding: break;  // an empty list
        case prop::database_revision: vals = {v_uint(0)}; break;
        case prop::description: vals = {v_str(device_description_)}; break;
        case prop::location: vals = {v_str(location_)}; break;
        case prop::local_date: vals = {now_value(true)}; break;
        case prop::local_time: vals = {now_value(false)}; break;
        default: break;
      }
    } else {
      const Object& o = *t.object;
      const ObjType& ty = kTypes[o.cfg.type];
      switch (pid) {
        case prop::object_identifier: vals = {v_oid(ty.type, o.cfg.instance)}; break;
        case prop::object_name: vals = {v_str(o.name)}; break;
        case prop::object_type: vals = {v_enum(ty.type)}; break;
        case prop::present_value: vals = {pv_value(o, present_value(o))}; break;
        case prop::status_flags: vals = {o.out_of_service ? v_bits(4, {3}) : v_bits(4, {})}; break;
        case prop::event_state: vals = {v_enum(0)}; break;  // normal
        case prop::out_of_service: vals = {v_bool(o.out_of_service)}; break;
        case prop::units: vals = {v_enum(o.cfg.units)}; break;
        case prop::polarity: vals = {v_enum(0)}; break;  // normal
        case prop::number_of_states: vals = {v_uint(o.cfg.states)}; break;
        case prop::state_text:
          array = true;
          for (const auto& s : o.cfg.state_text) vals.push_back(v_str(s));
          break;
        case prop::priority_array:
          array = true;
          for (const auto& slot : o.priority) vals.push_back(slot ? pv_value(o, *slot) : v_null());
          break;
        case prop::relinquish_default: vals = {pv_value(o, o.relinquish)}; break;
        case prop::description: vals = {v_str(o.description)}; break;
        default: break;
      }
    }
    if (pid == prop::property_list) {
      array = true;
      for (auto p : list) {
        if (p != prop::object_identifier && p != prop::object_name && p != prop::object_type && p != prop::property_list)
          vals.push_back(v_enum(p));
      }
    }
    if (index) {
      if (!array) return Error{err::property, err::not_an_array};
      if (*index == 0) {
        vals = {v_uint(vals.size())};
      } else if (*index != 0xFFFFFFFF) {
        if (*index > vals.size()) return Error{err::property, err::invalid_array_index};
        vals = {vals[*index - 1]};
      }
    }
    for (const auto& v : vals) put_value(out, v);
    return std::nullopt;
  }

  std::optional<Error> write_value(const Target& t, std::uint32_t pid, std::optional<std::uint32_t> index, const Value& v,
                                   std::optional<std::uint32_t> priority) {
    const auto list = properties(t);
    if (std::find(list.begin(), list.end(), pid) == list.end()) return Error{err::property, err::unknown_property};
    const bool array = pid == prop::object_list || pid == prop::priority_array || pid == prop::state_text || pid == prop::property_list;
    if (index && !array) return Error{err::property, err::not_an_array};
    auto text = [&](std::string& to) -> std::optional<Error> {
      if (v.t != Value::T::String) return Error{err::property, err::invalid_data_type};
      to = v.s;
      return std::nullopt;
    };
    if (t.device) {
      switch (pid) {
        case prop::object_name: return text(cfg_.device_name);
        case prop::description: return text(device_description_);
        case prop::location: return text(location_);
        default: return Error{err::property, err::write_access_denied};
      }
    }
    Object& o = *t.object;
    const ObjType& ty = kTypes[o.cfg.type];
    switch (pid) {
      case prop::object_name: {
        if (v.t != Value::T::String) return Error{err::property, err::invalid_data_type};
        for (const auto& other : objects_) {
          if (&other != &o && other.name == v.s) return Error{err::property, 24};  // duplicate name
        }
        o.name = v.s;
        return std::nullopt;
      }
      case prop::description: return text(o.description);
      case prop::out_of_service:
        if (v.t != Value::T::Bool) return Error{err::property, err::invalid_data_type};
        o.out_of_service = v.u != 0;
        return std::nullopt;
      case prop::present_value:
      case prop::relinquish_default: {
        if (pid == prop::present_value && ty.input && !o.out_of_service) return Error{err::property, err::write_access_denied};
        const bool null = v.t == Value::T::Null;
        if (null && (pid != prop::present_value || !o.cfg.commandable)) return Error{err::property, err::invalid_data_type};
        double x = 0;
        if (!null) {
          auto e = value_for(o, v, x);
          if (e) return e;
        }
        if (pid == prop::relinquish_default) {
          o.relinquish = x;
        } else if (o.cfg.commandable) {
          o.priority[priority.value_or(16) - 1] = null ? std::nullopt : std::optional<double>(x);
        } else {
          set_present(o, x);
          return std::nullopt;
        }
        double effective = o.relinquish;
        for (const auto& slot : o.priority) {
          if (slot) {
            effective = *slot;
            break;
          }
        }
        set_present(o, effective);
        return std::nullopt;
      }
      default: return Error{err::property, err::write_access_denied};
    }
  }

  static std::optional<Error> value_for(const Object& o, const Value& v, double& x) {
    switch (kind_of(kTypes[o.cfg.type])) {
      case Kind::Analog:
        if (v.t != Value::T::Real) return Error{err::property, err::invalid_data_type};
        x = v.d;
        return std::nullopt;
      case Kind::Binary:
        if (v.t != Value::T::Enum) return Error{err::property, err::invalid_data_type};
        if (v.u > 1) return Error{err::property, err::value_out_of_range};
        x = static_cast<double>(v.u);
        return std::nullopt;
      case Kind::Multi:
        if (v.t != Value::T::Unsigned) return Error{err::property, err::invalid_data_type};
        if (v.u < 1 || v.u > o.cfg.states) return Error{err::property, err::value_out_of_range};
        x = static_cast<double>(v.u);
        return std::nullopt;
    }
    return std::nullopt;
  }

  void set_present(const Object& o, double x) {
    if (o.area < 0) return;
    auto& m = memory();
    if (kind_of(kTypes[o.cfg.type]) == Kind::Analog) m.set_real(static_cast<std::size_t>(o.area), o.cfg.instance, x);
    else m.set(static_cast<std::size_t>(o.area), o.cfg.instance, static_cast<std::int64_t>(x));
  }

  ServerConfig cfg_;
  std::vector<Object> objects_;
  std::string device_description_ = "a BACnet/IP device served by sekimori";
  std::string location_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct Step : protocol::Request {
  enum class Kind { WhoIs, Read, ReadMultiple, Write, Raw } kind = Kind::Read;
  std::uint8_t service = svc::read_property;
  Bytes data;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms) : RequestClient(io, std::move(ch), timeout_ms) {}

 protected:
  void reset() override { buf_.clear(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "BACnet/IP");
      return std::nullopt;
    }
    buf_.clear();
    Bytes npdu{0x01, 0x00};
    if (step->kind == Step::Kind::WhoIs) {
      npdu.push_back(pdu::unconfirmed);
      npdu.push_back(step->service);
    } else {
      npdu[1] = 0x04;  // expecting a reply
      invoke_ = static_cast<std::uint8_t>(invoke_ + 1);
      npdu.push_back(pdu::confirmed);
      npdu.push_back(0x05);  // no segments, 1476 bytes
      npdu.push_back(invoke_);
      npdu.push_back(step->service);
    }
    npdu.insert(npdu.end(), step->data.begin(), step->data.end());
    return bvlc_wrap(bvlc::unicast, npdu);
  }

  void on_data(const Bytes& data) override {
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    if (channel_->is_datagram()) buf_.clear();
    buf_.insert(buf_.end(), data.begin(), data.end());
    for (;;) {
      bool bad = false;
      const std::size_t n = message_length(buf_, bad);
      if (bad) return fail(tr("not a {0} answer", "BACnet/IP"));
      if (n == 0) return;
      Bytes m(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(n));
      buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(n));
      if (on_message(m) || !waiting()) return;
    }
  }

 private:
  void fail(std::string message) {
    buf_.clear();
    protocol::Result r;
    r.message = std::move(message);
    complete(std::move(r));
  }

  // true when the request was completed
  bool on_message(const Bytes& m) {
    const Step& step = dynamic_cast<const Step&>(*current().request);
    if (m[1] == bvlc::result) {
      protocol::Result r;
      r.response = m;
      r.status = protocol::Status::Exception;
      r.exc_code = m.size() >= 6 ? get_be16(m, 4) : 0;
      r.message = tr("BVLC-Result {0}", r.exc_code);
      complete(std::move(r));
      return true;
    }
    if (m[1] != bvlc::unicast && m[1] != bvlc::broadcast && m[1] != bvlc::forwarded) {
      log(LogKind::Info, {}, tr("BVLC function {0}; discarded", m[1]));
      return false;
    }
    auto npdu = parse_npdu(m, m[1] == bvlc::forwarded ? 10 : 4);
    if (!npdu || npdu->apdu >= m.size()) {
      fail(tr("not a {0} answer", "BACnet/IP"));
      return true;
    }
    if (npdu->network_message) {
      log(LogKind::Info, {}, tr("a network layer message; discarded"));
      return false;
    }
    const std::size_t a = npdu->apdu;
    const std::uint8_t type = m[a] & 0xF0;
    protocol::Result r;
    r.response = m;
    if (step.kind == Step::Kind::WhoIs) {
      if (type != pdu::unconfirmed || m.size() < a + 2 || m[a + 1] != svc::i_am) {
        log(LogKind::Info, {}, tr("not an I-Am; discarded"));
        return false;
      }
      nlohmann::json vals = nlohmann::json::array();
      std::size_t p = a + 2;
      std::string device;
      while (p < m.size()) {
        auto t = read_tag(m, p, m.size());
        auto v = t ? app_value(m, *t) : std::nullopt;
        if (!v) break;
        if (v->t == Value::T::ObjectId) {
          device = oid_text(static_cast<std::uint32_t>(v->u));
          vals.push_back(v->u & 0x3FFFFF);
        } else {
          vals.push_back(to_json(*v));
        }
      }
      if (vals.size() != 4 || device.rfind("DEV", 0) != 0) {
        r.message = tr("an I-Am that cannot be read");
      } else {
        r.status = protocol::Status::Ok;
        r.message = device;
        r.values = vals;
      }
      complete(std::move(r));
      return true;
    }
    if (type == pdu::unconfirmed || type == pdu::confirmed) {
      log(LogKind::Info, {}, tr("a request, not an answer; discarded"));
      return false;
    }
    if (m.size() < a + 3) {
      fail(tr("not a {0} answer", "BACnet/IP"));
      return true;
    }
    const std::size_t id_at = type == pdu::complex_ack ? a + 1 : a + 1;
    const std::uint8_t invoke = m[id_at];
    if (invoke != invoke_) {
      log(LogKind::Info, {}, tr("an answer for invoke ID {0}, waiting for {1}; discarded", invoke, invoke_));
      return false;
    }
    switch (type) {
      case pdu::simple_ack:
        if (m[a + 2] != step.service) {
          r.message = tr("the answer is for service {0}, not {1}", m[a + 2], step.service);
        } else if (step.kind == Step::Kind::Write || step.kind == Step::Kind::Raw) {
          r.status = protocol::Status::Ok;
        } else {
          r.message = tr("a SimpleACK where data was expected");
        }
        break;
      case pdu::complex_ack: {
        if (m[a] & 0x08) {
          r.message = tr("a segmented answer; segmentation is not supported");
          break;
        }
        if (m[a + 2] != step.service) {
          r.message = tr("the answer is for service {0}, not {1}", m[a + 2], step.service);
          break;
        }
        std::size_t p = a + 3;
        nlohmann::json vals = nlohmann::json::array();
        bool ok = false;
        if (step.kind == Step::Kind::Read) ok = read_ack(m, p, vals);
        else if (step.kind == Step::Kind::ReadMultiple) ok = rpm_ack(m, p, vals);
        else if (step.kind == Step::Kind::Raw) {
          for (std::size_t i = p; i < m.size(); ++i) vals.push_back(m[i]);
          ok = true;
        }
        if (!ok) {
          r.message = tr("an answer that cannot be read");
          break;
        }
        r.status = protocol::Status::Ok;
        r.values = vals;
        break;
      }
      case pdu::error: {
        std::size_t p = a + 3;
        auto t1 = read_tag(m, p, m.size());
        auto t2 = t1 ? read_tag(m, p, m.size()) : std::nullopt;
        auto c = t1 ? app_value(m, *t1) : std::nullopt;
        auto k = t2 ? app_value(m, *t2) : std::nullopt;
        if (!c || !k || c->t != Value::T::Enum || k->t != Value::T::Enum) {
          r.message = tr("an error answer that cannot be read");
          break;
        }
        r.status = protocol::Status::Exception;
        r.exc_code = static_cast<std::uint32_t>(k->u);
        r.message = error_text(static_cast<std::uint32_t>(c->u), r.exc_code);
        break;
      }
      case pdu::reject:
        r.status = protocol::Status::Exception;
        r.exc_code = m[a + 2];
        r.message = tr("rejected: {0}", reject_text(m[a + 2]));
        break;
      case pdu::abort:
        r.status = protocol::Status::Exception;
        r.exc_code = m[a + 2];
        r.message = tr("aborted: {0}", abort_text(m[a + 2]));
        break;
      default: r.message = tr("not a {0} answer", "BACnet/IP"); break;
    }
    complete(std::move(r));
    return true;
  }

  // [0] object [1] property [2] index? [3] { values }
  static bool read_ack(const Bytes& m, std::size_t& p, nlohmann::json& vals) {
    for (unsigned n : {0u, 1u}) {
      auto t = read_tag(m, p, m.size());
      if (!t || !t->context || t->number != n) return false;
    }
    std::size_t q = p;
    auto t = read_tag(m, q, m.size());
    if (t && t->context && t->number == 2 && t->kind == Tag::Kind::Data) {
      p = q;
      t = read_tag(m, q, m.size());
    }
    if (!t || t->kind != Tag::Kind::Open || t->number != 3) return false;
    p = q;
    return decode_values(m, p, m.size(), 3, vals) && p == m.size();
  }

  // per object: [0] object, [1] { per property: [2] property [3] index? ([4] { values } | [5] { class code }) }
  static bool rpm_ack(const Bytes& m, std::size_t& p, nlohmann::json& vals) {
    while (p < m.size()) {
      auto t = read_tag(m, p, m.size());
      if (!t || !t->context || t->number != 0) return false;
      auto open = read_tag(m, p, m.size());
      if (!open || open->kind != Tag::Kind::Open || open->number != 1) return false;
      for (;;) {
        auto x = read_tag(m, p, m.size());
        if (!x) return false;
        if (x->kind == Tag::Kind::Close && x->number == 1) break;
        if (!x->context || x->number != 2) return false;
        auto y = read_tag(m, p, m.size());
        if (y && y->context && y->number == 3 && y->kind == Tag::Kind::Data) y = read_tag(m, p, m.size());
        if (!y || y->kind != Tag::Kind::Open) return false;
        if (y->number == 4) {
          if (!decode_values(m, p, m.size(), 4, vals)) return false;
        } else if (y->number == 5) {
          nlohmann::json e = nlohmann::json::array();
          if (!decode_values(m, p, m.size(), 5, e) || e.size() != 2 || !e[0].is_number() || !e[1].is_number()) return false;
          vals.push_back("error " + error_text(e[0].get<std::uint32_t>(), e[1].get<std::uint32_t>()));
        } else {
          return false;
        }
      }
    }
    return true;
  }

  Bytes buf_;
  std::uint8_t invoke_ = 0;
};

// ---------------------------------------------------------------------------------------------
// The protocol

struct Ref {
  std::uint32_t type = 0, instance = 0, property = prop::present_value;
  std::optional<std::uint32_t> index;
};

std::optional<std::uint32_t> property_of(const std::string& t) {
  for (const auto& p : kProperties) {
    if (t == p.name) return p.value;
  }
  if (!t.empty() && t.size() <= 7 && std::all_of(t.begin(), t.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
    return static_cast<std::uint32_t>(std::stoul(t));
  return std::nullopt;
}

bool all_digits(const std::string& s) {
  return !s.empty() && s.size() <= 7 && std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
}

// AI0, AV1.object-name, DEV1234.object-list[0], 8:1234.object-name
Ref ref_of(const YAML::Node& n, const std::string& what) {
  const std::string full = text(n, what);
  auto bad = [&] {
    fail(n, "\"{0}\" is not a BACnet object (AI0, AV1.object-name, DEV1234.object-list[0])", full);
  };
  std::string t = full, property;
  Ref r;
  if (auto b = t.find('['); b != std::string::npos) {
    if (t.back() != ']') bad();
    const std::string idx = t.substr(b + 1, t.size() - b - 2);
    if (!all_digits(idx)) bad();
    r.index = static_cast<std::uint32_t>(std::stoul(idx));
    t = t.substr(0, b);
  }
  if (auto d = t.find('.'); d != std::string::npos) {
    property = t.substr(d + 1);
    t = t.substr(0, d);
  }
  if (auto c = t.find(':'); c != std::string::npos) {
    const std::string a = t.substr(0, c), b = t.substr(c + 1);
    if (!all_digits(a) || !all_digits(b) || std::stoul(a) > 1023) bad();
    r.type = static_cast<std::uint32_t>(std::stoul(a));
    r.instance = static_cast<std::uint32_t>(std::stoul(b));
  } else {
    std::size_t i = 0;
    while (i < t.size() && std::isalpha(static_cast<unsigned char>(t[i]))) ++i;
    std::string letters = t.substr(0, i);
    for (auto& ch : letters) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    const std::string digits = t.substr(i);
    if (!all_digits(digits)) bad();
    r.instance = static_cast<std::uint32_t>(std::stoul(digits));
    if (letters == "DEV") {
      r.type = kDevice;
    } else {
      bool found = false;
      for (const auto& ty : kTypes) {
        if (letters == ty.short_name) {
          r.type = ty.type;
          found = true;
        }
      }
      if (!found) bad();
    }
  }
  if (r.instance > kWildcard) bad();
  if (r.type == kDevice) r.property = prop::object_name;
  if (!property.empty()) {
    auto p = property_of(property);
    if (!p) fail(n, "\"{0}\" is not a property (present-value, object-name, object-list, 85, ...)", property);
    r.property = *p;
  }
  return r;
}

void put_ref(Bytes& o, const Ref& r, bool with_oid, unsigned first) {
  if (with_oid) put_ctx_oid(o, 0, make_oid(r.type, r.instance));
  put_ctx_uint(o, first, r.property);
  if (r.index) put_ctx_uint(o, first + 1, *r.index);
}

ObjectConfig object_of(const YAML::Node& n) {
  if (!n.IsMap()) fail(n, "an object is a map: { type: AV, instance: 1, name: Setpoint }");
  check_keys(n, {"type", "instance", "name", "description", "units", "states", "value", "commandable", "relinquish_default"});
  ObjectConfig o;
  if (!n["type"]) fail(n, "an object needs type (AI, AO, AV, BI, BO, BV, MSI, MSO, MSV)");
  std::string type = text(n["type"], "type");
  bool found = false;
  for (std::size_t i = 0; i < std::size(kTypes); ++i) {
    std::string up = type;
    for (auto& ch : up) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    if (up == kTypes[i].short_name || type == kTypes[i].name) {
      o.type = i;
      found = true;
    }
  }
  if (!found) fail(n["type"], "type is AI, AO, AV, BI, BO, BV, MSI, MSO or MSV (or analog-input, ...)");
  const ObjType& ty = kTypes[o.type];
  o.instance = n["instance"] ? static_cast<std::uint32_t>(integer_in(n["instance"], "instance", 0, kMaxObjectInstance)) : 0;
  o.name = n["name"] ? text(n["name"], "name") : ty.short_name + std::to_string(o.instance);
  if (n["description"]) o.description = text(n["description"], "description");
  o.commandable = ty.output;
  if (n["commandable"]) {
    const std::string c = text(n["commandable"], "commandable");
    if (c != "true" && c != "false") fail(n["commandable"], "commandable is true or false");
    if (ty.input && c == "true") fail(n["commandable"], "an input is not commandable");
    o.commandable = c == "true";
  }
  if (n["units"]) {
    if (kind_of(ty) != Kind::Analog) fail(n["units"], "units are for analog objects");
    const std::string u = text(n["units"], "units");
    bool ok = false;
    for (const auto& x : kUnits) {
      if (u == x.name) {
        o.units = x.value;
        ok = true;
      }
    }
    if (!ok) o.units = static_cast<std::uint32_t>(integer_in(n["units"], "units", 0, 65535));
  }
  if (n["states"]) {
    if (kind_of(ty) != Kind::Multi) fail(n["states"], "states are for multi-state objects");
    if (n["states"].IsSequence()) {
      for (const auto& s : n["states"]) o.state_text.push_back(text(s, "states"));
      if (o.state_text.empty()) fail(n["states"], "states is a number (1..) or a list of state texts");
      o.states = static_cast<std::uint32_t>(o.state_text.size());
    } else {
      o.states = static_cast<std::uint32_t>(integer_in(n["states"], "states", 1, 65535));
    }
  }
  auto number = [&](const char* key) -> double {
    const auto v = number_list(n[key]);
    if (v.size() != 1 || !v[0].is_number()) fail(n[key], "{0} must be a number", key);
    const double x = v[0].get<double>();
    if (kind_of(ty) == Kind::Binary && x != 0 && x != 1) fail(n[key], "{0} must be {1}..{2}", key, 0, 1);
    if (kind_of(ty) == Kind::Multi && (x < 1 || x > o.states || x != std::floor(x))) fail(n[key], "{0} must be {1}..{2}", key, 1, o.states);
    return x;
  };
  if (n["value"]) o.value = number("value");
  if (n["relinquish_default"]) {
    if (!o.commandable) fail(n["relinquish_default"], "relinquish_default is for commandable objects");
    o.relinquish_default = number("relinquish_default");
  }
  return o;
}

class BacnetProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "bacnet-ip"; }
  std::string title() const override { return "BACnet/IP"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> server_keys() const override { return {"device_instance", "device_name", "vendor_id", "objects"}; }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("device_instance", tr("Device instance"), 0, 4194302, "1234"),
      protocol::text_field("device_name", tr("Device name"), "sekimori"),
      protocol::number_field("vendor_id", tr("Vendor id"), 0, 65535, "0")};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node&) const override { return std::make_shared<protocol::Options>(); }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (!node || !node.IsMap()) return o;
    if (node["device_instance"]) o->device_instance = static_cast<std::uint32_t>(integer_in(node["device_instance"], "device_instance", 0, kMaxInstance));
    if (node["device_name"]) o->device_name = text(node["device_name"], "device_name");
    if (node["vendor_id"]) o->vendor_id = static_cast<std::uint32_t>(integer_in(node["vendor_id"], "vendor_id", 0, 65535));
    if (const auto& objs = node["objects"]) {
      if (!objs.IsSequence()) fail(objs, "objects is a list: [ { type: AV, instance: 1, name: Setpoint } ]");
      o->objects.clear();
      for (const auto& x : objs) {
        ObjectConfig c = object_of(x);
        for (const auto& other : o->objects) {
          if (other.type == c.type && other.instance == c.instance)
            fail(x, "{0} is listed twice", kTypes[c.type].short_name + std::to_string(c.instance));
          if (other.name == c.name) fail(x, "the object name \"{0}\" is used twice", c.name);
        }
        o->objects.push_back(c);
      }
    }
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "AI") return tr("Analog input");
    if (n == "AO") return tr("Analog output");
    if (n == "AV") return tr("Analog value");
    if (n == "BI") return tr("Binary input");
    if (n == "BO") return tr("Binary output");
    if (n == "BV") return tr("Binary value");
    if (n == "MSI") return tr("Multi-state input");
    if (n == "MSO") return tr("Multi-state output");
    if (n == "MSV") return tr("Multi-state value");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "read_property") return tr("ReadProperty");
    if (n == "read_property_multiple") return tr("ReadPropertyMultiple");
    if (n == "write_property") return tr("WriteProperty");
    if (n == "who_is") return tr("Who-Is");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options& opts) const override {
    const auto* c = dynamic_cast<const ServerConfig*>(&opts);
    const std::vector<ObjectConfig> objects = c ? c->objects : default_objects();
    std::vector<protocol::AreaInfo> out;
    for (std::size_t i = 0; i < std::size(kTypes); ++i) {
      std::uint32_t size = 0;
      for (const auto& o : objects) {
        if (o.type == i) size = std::max(size, o.instance + 1);
      }
      if (size) out.push_back({kTypes[i].short_name, kTypes[i].value_type, size});
    }
    return out;
  }

  // { command: who_is, low: 0, high: 100 } | { read: AI0 } | { read: "DEV1234.object-list[0]" } |
  // { read: [AI0, AV1.object-name] } (ReadPropertyMultiple) | { write: AV1, value: 22.5, priority: 8 } |
  // { write: AO0, value: null, priority: 8 } | { write: "AV1.description", value: "x", type: string } |
  // { raw: "0C 0C 00 00 00 00 19 55" } (service and request; the answer's data as values)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    static const char* kKinds = "command, read, write, raw";
    if (!n.IsMap()) fail(n, "request must be a map: {0}", kKinds);
    check_keys(n, {"command", "low", "high", "read", "write", "property", "index", "value", "type", "priority", "raw"});
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      auto bytes = parse_hex(text(n["raw"], "raw"));
      if (!bytes || bytes->empty()) fail(n["raw"], "raw is the service and its request in hex (\"0C 0C 00 00 00 00 19 55\")");
      step->kind = Step::Kind::Raw;
      step->service = (*bytes)[0];
      step->data.assign(bytes->begin() + 1, bytes->end());
      return step;
    }
    if (n["command"]) {
      if (text(n["command"], "command") != "who_is") fail(n["command"], "command is who_is");
      step->kind = Step::Kind::WhoIs;
      step->service = svc::who_is;
      if (n["low"] || n["high"]) {
        if (!n["low"] || !n["high"]) fail(n, "who_is takes both low and high, or neither");
        const auto low = integer_in(n["low"], "low", 0, kWildcard);
        const auto high = integer_in(n["high"], "high", low, kWildcard);
        put_ctx_uint(step->data, 0, static_cast<std::uint64_t>(low));
        put_ctx_uint(step->data, 1, static_cast<std::uint64_t>(high));
      }
      return step;
    }
    if (n["read"] && n["read"].IsSequence()) {
      step->kind = Step::Kind::ReadMultiple;
      step->service = svc::read_property_multiple;
      if (n["read"].size() == 0) fail(n["read"], "read lists one or more objects");
      // consecutive references to the same object share one entry
      std::optional<Ref> prev;
      for (const auto& x : n["read"]) {
        Ref r = ref_of(x, "read");
        if (!prev || prev->type != r.type || prev->instance != r.instance) {
          if (prev) put_close(step->data, 1);
          put_ctx_oid(step->data, 0, make_oid(r.type, r.instance));
          put_open(step->data, 1);
        }
        put_ref(step->data, r, false, 0);
        prev = r;
      }
      put_close(step->data, 1);
      return step;
    }
    const bool rd = static_cast<bool>(n["read"]);
    const char* what = rd ? "read" : "write";
    if (!n[what]) fail(n, "request must be a map: {0}", kKinds);
    Ref r = ref_of(n[what], what);
    if (n["property"]) {
      auto p = property_of(text(n["property"], "property"));
      if (!p) fail(n["property"], "\"{0}\" is not a property (present-value, object-name, object-list, 85, ...)", text(n["property"], "property"));
      r.property = *p;
    }
    if (n["index"]) r.index = static_cast<std::uint32_t>(integer_in(n["index"], "index", 0, 4294967295LL));
    if (rd) {
      step->kind = Step::Kind::Read;
      step->service = svc::read_property;
      put_ref(step->data, r, true, 1);
      return step;
    }
    step->kind = Step::Kind::Write;
    step->service = svc::write_property;
    if (!n["value"]) fail(n, "write needs value");
    put_ref(step->data, r, true, 1);
    put_open(step->data, 3);
    put_value(step->data, write_value_of(n, r));
    put_close(step->data, 3);
    if (n["priority"]) put_ctx_uint(step->data, 4, static_cast<std::uint64_t>(integer_in(n["priority"], "priority", 1, 16)));
    return step;
  }

  std::optional<std::uint32_t> parse_function(const std::string& t) const override {
    for (const auto& s : kServices) {
      if (t == s.name) return s.code;
    }
    return std::nullopt;
  }
  std::vector<std::string> function_names() const override {
    return {"read_property", "read_property_multiple", "write_property", "who_is"};
  }
  std::string function_name(std::uint32_t code) const override { return service_text(code); }
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongTransactionId, FaultAction::WrongFunction});
  }

  std::shared_ptr<protocol::Server> create_server(asio::io_context& io, protocol::ServerSettings s) const override {
    return std::make_shared<Server>(io, std::move(s));
  }
  std::shared_ptr<protocol::Client> create_client(asio::io_context& io, transport::ChannelPtr main,
                                                  protocol::ClientSettings s) const override {
    auto c = std::make_shared<Client>(io, std::move(main), s.timeout_ms);
    c->start();
    return c;
  }

 private:
  // The value to write: type: (null, boolean, unsigned, signed, real, double, enumerated, string), or
  // by the property (present-value and relinquish-default: real for analog, enumerated for binary,
  // unsigned for multi-state; out-of-service boolean; names and descriptions string). A YAML null is Null.
  static Value write_value_of(const YAML::Node& n, const Ref& r) {
    const YAML::Node& v = n["value"];
    if (v.IsNull() || (v.IsScalar() && v.Scalar() == "null" && !n["type"])) return v_null();
    std::string type;
    if (n["type"]) {
      type = text(n["type"], "type");
    } else if (r.property == prop::present_value || r.property == prop::relinquish_default) {
      auto t = type_index(r.type);
      if (!t) fail(n, "write needs type for {0}", "present-value");
      const Kind k = kind_of(kTypes[*t]);
      type = k == Kind::Analog ? "real" : k == Kind::Binary ? "enumerated" : "unsigned";
    } else if (r.property == prop::out_of_service) {
      type = "boolean";
    } else if (r.property == prop::object_name || r.property == prop::description || r.property == prop::location) {
      type = "string";
    } else {
      fail(n, "write needs type (null, boolean, unsigned, signed, real, double, enumerated, string)");
    }
    if (type == "null") return v_null();
    if (type == "string") return v_str(text(v, "value"));
    if (type == "boolean") {
      const std::string s = v.IsScalar() ? v.Scalar() : "";
      if (s == "true" || s == "1") return v_bool(true);
      if (s == "false" || s == "0") return v_bool(false);
      fail(v, "{0} must be {1}..{2}", "value", 0, 1);
    }
    const auto x = number_list(v);
    if (x.size() != 1 || !x[0].is_number()) fail(v, "{0} must be a number", "value");
    if (type == "real" || type == "double") {
      Value out = v_real(x[0].get<double>());
      if (type == "double") out.t = Value::T::Double;
      return out;
    }
    if (!x[0].is_number_integer()) fail(v, "{0} must be an integer", "value");
    const long long i = x[0].get<long long>();
    if (type == "signed") {
      if (i < -2147483648LL || i > 2147483647LL) fail(v, "{0} must be {1}..{2}", "value", -2147483648LL, 2147483647LL);
      Value out;
      out.t = Value::T::Signed;
      out.i = i;
      return out;
    }
    if (type == "unsigned" || type == "enumerated") {
      if (i < 0 || i > 4294967295LL) fail(v, "{0} must be {1}..{2}", "value", 0, 4294967295LL);
      return type == "unsigned" ? v_uint(static_cast<std::uint64_t>(i)) : v_enum(static_cast<std::uint64_t>(i));
    }
    fail(n["type"], "type is null, boolean, unsigned, signed, real, double, enumerated or string");
    return v_null();
  }
};

}  // namespace

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<BacnetProtocol>(); }

}  // namespace sekimori::bacnet
