#include "../i18n.hpp"
#include "pdu.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdio>

namespace sekimori::modbus {

namespace {

struct FunctionName {
  std::uint8_t code;
  const char* name;
};
constexpr std::array<FunctionName, 8> kFunctions{{
    {fc::read_coils, "read_coils"},
    {fc::read_discrete_inputs, "read_discrete_inputs"},
    {fc::read_holding_registers, "read_holding_registers"},
    {fc::read_input_registers, "read_input_registers"},
    {fc::write_single_coil, "write_single_coil"},
    {fc::write_single_register, "write_single_register"},
    {fc::write_multiple_coils, "write_multiple_coils"},
    {fc::write_multiple_registers, "write_multiple_registers"},
}};

std::uint16_t be16(const Bytes& b, std::size_t at) { return static_cast<std::uint16_t>(b[at] << 8 | b[at + 1]); }
void put16(Bytes& b, std::uint16_t v) {
  b.push_back(static_cast<std::uint8_t>(v >> 8));
  b.push_back(static_cast<std::uint8_t>(v & 0xFF));
}
Bytes pack_bits(const std::vector<bool>& bits) {
  Bytes out((bits.size() + 7) / 8, 0);
  for (std::size_t i = 0; i < bits.size(); ++i) {
    if (bits[i]) out[i / 8] |= static_cast<std::uint8_t>(1u << (i % 8));
  }
  return out;
}
Bytes exception_pdu(std::uint8_t function, std::uint8_t code) {
  return {static_cast<std::uint8_t>(function | 0x80), code};
}

}  // namespace

std::optional<std::uint8_t> parse_function(const std::string& text) {
  for (const auto& f : kFunctions) {
    if (text == f.name) return f.code;
  }
  if (text.empty()) return std::nullopt;
  char* end = nullptr;
  long v = std::strtol(text.c_str(), &end, 0);
  if (*end != '\0' || v < 1 || v > 0x7F) return std::nullopt;
  return static_cast<std::uint8_t>(v);
}

std::string function_name(std::uint8_t function) {
  for (const auto& f : kFunctions) {
    if (f.code == function) return f.name;
  }
  char buf[16];
  std::snprintf(buf, sizeof buf, "function 0x%02X", function);
  return buf;
}

std::string exception_name(std::uint8_t code) {
  switch (code) {
    case 0x01: return tr("illegal function");
    case 0x02: return tr("illegal data address");
    case 0x03: return tr("illegal data value");
    case 0x04: return tr("server device failure");
    case 0x05: return tr("acknowledge");
    case 0x06: return tr("server device busy");
    case 0x08: return tr("memory parity error");
    case 0x0A: return tr("gateway path unavailable");
    case 0x0B: return tr("gateway target device failed to respond");
  }
  return tr("exception {0}", code);
}

std::optional<Bytes> encode_request(const Request& r, std::string& error) {
  if (r.raw_pdu) {
    if (r.raw_pdu->empty()) {
      error = tr("raw PDU is empty");
      return std::nullopt;
    }
    return *r.raw_pdu;
  }
  Bytes pdu{r.function};
  put16(pdu, r.address);
  switch (r.function) {
    case fc::read_coils:
    case fc::read_discrete_inputs:
    case fc::read_holding_registers:
    case fc::read_input_registers:
      put16(pdu, r.count);
      return pdu;
    case fc::write_single_coil:
      if (r.bits.size() != 1) {
        error = tr("{0} needs one value", "write_single_coil");
        return std::nullopt;
      }
      put16(pdu, r.bits[0] ? 0xFF00 : 0x0000);
      return pdu;
    case fc::write_single_register:
      if (r.words.size() != 1) {
        error = tr("{0} needs one value", "write_single_register");
        return std::nullopt;
      }
      put16(pdu, r.words[0]);
      return pdu;
    case fc::write_multiple_coils: {
      if (r.bits.empty() || r.bits.size() > 1968) {
        error = tr("{0} needs {1} to {2} values", "write_multiple_coils", 1, 1968);
        return std::nullopt;
      }
      put16(pdu, static_cast<std::uint16_t>(r.bits.size()));
      Bytes packed = pack_bits(r.bits);
      pdu.push_back(static_cast<std::uint8_t>(packed.size()));
      pdu.insert(pdu.end(), packed.begin(), packed.end());
      return pdu;
    }
    case fc::write_multiple_registers:
      if (r.words.empty() || r.words.size() > 123) {
        error = tr("{0} needs {1} to {2} values", "write_multiple_registers", 1, 123);
        return std::nullopt;
      }
      put16(pdu, static_cast<std::uint16_t>(r.words.size()));
      pdu.push_back(static_cast<std::uint8_t>(r.words.size() * 2));
      for (auto w : r.words) put16(pdu, w);
      return pdu;
  }
  error = tr("{0} cannot be built from fields; give it as raw", function_name(r.function));
  return std::nullopt;
}

std::optional<ResponseData> decode_response(const Request& r, const Bytes& pdu, std::string& error) {
  if (pdu.empty()) {
    error = tr("empty response PDU");
    return std::nullopt;
  }
  std::uint8_t function = r.raw_pdu ? (*r.raw_pdu)[0] : r.function;
  ResponseData out;
  if (pdu[0] == (function | 0x80)) {
    if (pdu.size() != 2) {
      error = tr("exception response must be 2 bytes, got {0}", pdu.size());
      return std::nullopt;
    }
    out.is_exception = true;
    out.exc_code = pdu[1];
    return out;
  }
  if (pdu[0] != function) {
    error = tr("response function code {0} does not match request {1}", pdu[0], function);
    return std::nullopt;
  }
  if (r.raw_pdu) return out;  // no field-level checks for raw requests

  auto expect_size = [&](std::size_t n) {
    if (pdu.size() == n) return true;
    error = tr("response length {0} bytes, expected {1}", pdu.size(), n);
    return false;
  };
  switch (r.function) {
    case fc::read_coils:
    case fc::read_discrete_inputs: {
      std::size_t bytes = (r.count + 7u) / 8u;
      if (!expect_size(2 + bytes)) return std::nullopt;
      if (pdu[1] != bytes) {
        error = tr("byte count {0}, expected {1}", pdu[1], bytes);
        return std::nullopt;
      }
      for (std::size_t i = 0; i < r.count; ++i) out.bits.push_back((pdu[2 + i / 8] >> (i % 8)) & 1);
      return out;
    }
    case fc::read_holding_registers:
    case fc::read_input_registers: {
      std::size_t bytes = r.count * 2u;
      if (!expect_size(2 + bytes)) return std::nullopt;
      if (pdu[1] != bytes) {
        error = tr("byte count {0}, expected {1}", pdu[1], bytes);
        return std::nullopt;
      }
      for (std::size_t i = 0; i < r.count; ++i) out.words.push_back(be16(pdu, 2 + i * 2));
      return out;
    }
    case fc::write_single_coil:
    case fc::write_single_register:
    case fc::write_multiple_coils:
    case fc::write_multiple_registers: {
      if (!expect_size(5)) return std::nullopt;
      std::string req_error;
      auto req = encode_request(r, req_error);
      if (!req || !std::equal(pdu.begin(), pdu.end(), req->begin())) {
        error = tr("write response does not echo the request");
        return std::nullopt;
      }
      return out;
    }
  }
  return out;
}

std::vector<protocol::AreaInfo> memory_areas() {
  using protocol::ValueType;
  return {{"coils", ValueType::Bool, 65536},
          {"discrete_inputs", ValueType::Bool, 65536},
          {"holding_registers", ValueType::UInt, 65536},
          {"input_registers", ValueType::UInt, 65536}};
}

FaultRequest fault_request(const Bytes& pdu, std::optional<std::uint32_t> unit) {
  FaultRequest q;
  q.unit = unit;
  if (pdu.empty()) return q;
  q.function = pdu[0];
  if (pdu.size() < 3) return q;
  const auto areas = memory_areas();
  auto with = [&](std::size_t area, std::uint32_t count) {
    q.area = areas[area].name;
    q.address = be16(pdu, 1);
    q.count = count;
  };
  std::uint32_t qty = pdu.size() >= 5 ? be16(pdu, 3) : 1;
  switch (pdu[0]) {
    case 0x01: case 0x0F: with(area::coils, qty); break;
    case 0x02: with(area::discrete_inputs, qty); break;
    case 0x03: case 0x10: with(area::holding_registers, qty); break;
    case 0x04: with(area::input_registers, qty); break;
    case 0x05: with(area::coils, 1); break;
    case 0x06: with(area::holding_registers, 1); break;
    default: break;
  }
  return q;
}

Bytes process_request(protocol::Memory& store, const Bytes& req) {
  if (req.empty()) return exception_pdu(0, exc_code::illegal_function);
  std::uint8_t f = req[0];
  auto bad_value = [&] { return exception_pdu(f, exc_code::illegal_data_value); };
  auto bad_address = [&] { return exception_pdu(f, exc_code::illegal_data_address); };
  std::lock_guard lock(store.mutex());

  switch (f) {
    case fc::read_coils:
    case fc::read_discrete_inputs: {
      if (req.size() != 5) return bad_value();
      std::uint16_t addr = be16(req, 1), qty = be16(req, 3);
      if (qty < 1 || qty > 2000) return bad_value();
      if (addr + qty > 65536) return bad_address();
      std::size_t a = f == fc::read_coils ? area::coils : area::discrete_inputs;
      std::vector<bool> bits;
      for (std::size_t i = 0; i < qty; ++i) bits.push_back(store.get(a, addr + i) != 0);
      Bytes packed = pack_bits(bits);
      Bytes out{f, static_cast<std::uint8_t>(packed.size())};
      out.insert(out.end(), packed.begin(), packed.end());
      return out;
    }
    case fc::read_holding_registers:
    case fc::read_input_registers: {
      if (req.size() != 5) return bad_value();
      std::uint16_t addr = be16(req, 1), qty = be16(req, 3);
      if (qty < 1 || qty > 125) return bad_value();
      if (addr + qty > 65536) return bad_address();
      std::size_t a = f == fc::read_holding_registers ? area::holding_registers : area::input_registers;
      Bytes out{f, static_cast<std::uint8_t>(qty * 2)};
      for (std::size_t i = 0; i < qty; ++i) put16(out, static_cast<std::uint16_t>(store.get(a, addr + i)));
      return out;
    }
    case fc::write_single_coil: {
      if (req.size() != 5) return bad_value();
      std::uint16_t addr = be16(req, 1), value = be16(req, 3);
      if (value != 0xFF00 && value != 0x0000) return bad_value();
      store.set(area::coils, addr, value == 0xFF00 ? 1 : 0);
      return req;
    }
    case fc::write_single_register: {
      if (req.size() != 5) return bad_value();
      store.set(area::holding_registers, be16(req, 1), be16(req, 3));
      return req;
    }
    case fc::write_multiple_coils: {
      if (req.size() < 6) return bad_value();
      std::uint16_t addr = be16(req, 1), qty = be16(req, 3);
      std::size_t bytes = req[5];
      if (qty < 1 || qty > 1968 || bytes != (qty + 7u) / 8u || req.size() != 6 + bytes) return bad_value();
      if (addr + qty > 65536) return bad_address();
      for (std::size_t i = 0; i < qty; ++i) store.set(area::coils, addr + i, (req[6 + i / 8] >> (i % 8)) & 1);
      return Bytes(req.begin(), req.begin() + 5);
    }
    case fc::write_multiple_registers: {
      if (req.size() < 6) return bad_value();
      std::uint16_t addr = be16(req, 1), qty = be16(req, 3);
      std::size_t bytes = req[5];
      if (qty < 1 || qty > 123 || bytes != qty * 2u || req.size() != 6 + bytes) return bad_value();
      if (addr + qty > 65536) return bad_address();
      for (std::size_t i = 0; i < qty; ++i) store.set(area::holding_registers, addr + i, be16(req, 6 + i * 2));
      return Bytes(req.begin(), req.begin() + 5);
    }
  }
  return exception_pdu(f, exc_code::illegal_function);
}

}  // namespace sekimori::modbus
