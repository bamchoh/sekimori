// SAIA S-Bus: the server through the test kit (Ether-S-Bus and the serial data mode, with a request
// checked on a real meter), and the scenarios against the built-in server.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "byte_order.hpp"
#include "saia_sbus/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("saia-sbus")) protocol::add_protocol(saia_sbus::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

std::uint16_t crc16(const Bytes& b) {
  std::uint16_t crc = 0;
  for (auto x : b) {
    crc = static_cast<std::uint16_t>(crc ^ (x << 8));
    for (int k = 0; k < 8; ++k) crc = static_cast<std::uint16_t>(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
  }
  return crc;
}

// An Ether-S-Bus frame: length version 0 sequence, then body (attribute ...), CRC.
Bytes ether(std::uint16_t sequence, const Bytes& body) {
  Bytes out;
  put_be32(out, 8 + body.size() + 2);
  out.push_back(1);
  out.push_back(0);
  put_be16(out, sequence);
  out.insert(out.end(), body.begin(), body.end());
  put_be16(out, crc16(out));
  return out;
}

// A data mode frame: B5 body CRC, escaped.
Bytes serial(const Bytes& body) {
  Bytes f{0xB5};
  f.insert(f.end(), body.begin(), body.end());
  put_be16(f, crc16(f));
  Bytes out{0xB5};
  for (std::size_t i = 1; i < f.size(); ++i) {
    if (f[i] == 0xB5 || f[i] == 0xC5) {
      out.push_back(0xC5);
      out.push_back(f[i] == 0xB5 ? 0 : 1);
    } else {
      out.push_back(f[i]);
    }
  }
  return out;
}

}  // namespace

TEST_CASE("S-Bus: the data mode request checked on a real meter") {
  // read registers R20..R28 from station 1: B5 00 01 06 08 00 14 FD 0F
  CHECK(serial(Bytes{0x00, 0x01, 0x06, 0x08, 0x00, 0x14}) == *parse_hex("B5 00 01 06 08 00 14 FD 0F"));
}

TEST_CASE("S-Bus server: Ether-S-Bus") {
  register_protocol();
  testing::ServerKit kit("saia-sbus", "{ station: 10 }");
  kit.memory_set("R", 100, 0x01020304);
  kit.memory_set("R", 101, -2);
  // read R100..R101
  CHECK(kit.exchange(ether(7, {0x00, 10, 0x06, 0x01, 0x00, 0x64})) ==
        ether(7, {0x01, 0x01, 0x02, 0x03, 0x04, 0xFF, 0xFF, 0xFF, 0xFE}));
  // write R5 = 70000: ACK
  CHECK(kit.exchange(ether(8, {0x00, 10, 0x0E, 0x05, 0x00, 0x05, 0x00, 0x01, 0x11, 0x70})) == ether(8, {0x02, 0x00, 0x00}));
  CHECK(kit.memory_get("R", 5) == 70000);
  // write flags F3..F12 (10 bits: 1 0 1 1 0 0 0 0 0 1)
  CHECK(kit.exchange(ether(9, {0x00, 10, 0x0B, 0x04, 0x00, 0x03, 0x09, 0x0D, 0x02})) == ether(9, {0x02, 0x00, 0x00}));
  CHECK(kit.memory_get("F", 3) == 1);
  CHECK(kit.memory_get("F", 4) == 0);
  CHECK(kit.memory_get("F", 12) == 1);
  // read them back
  CHECK(kit.exchange(ether(10, {0x00, 10, 0x02, 0x09, 0x00, 0x03})) == ether(10, {0x01, 0x0D, 0x02}));
  // status and station number
  CHECK(kit.exchange(ether(11, {0x00, 10, 0x1B})) == ether(11, {0x01, 'R'}));
  CHECK(kit.exchange(ether(12, {0x00, 10, 0x1D})) == ether(12, {0x01, 10}));
  // inputs cannot be written, 33 registers is too many, an unknown command: NAK 1
  CHECK(kit.exchange(ether(13, {0x00, 10, 0x06, 0x20, 0x00, 0x00})) == ether(13, {0x02, 0x00, 0x01}));
  CHECK(kit.exchange(ether(14, {0x00, 10, 0x99})) == ether(14, {0x02, 0x00, 0x01}));
  // another station, a broadcast, a bad CRC: no response
  CHECK(kit.exchange(ether(15, {0x00, 11, 0x1D})).empty());
  CHECK(kit.exchange(ether(16, {0x00, 255, 0x0E, 0x05, 0x00, 0x06, 0x00, 0x00, 0x00, 0x09})).empty());
  CHECK(kit.memory_get("R", 6) == 9);
  Bytes bad = ether(17, {0x00, 10, 0x1D});
  bad.back() ^= 0x01;
  CHECK(kit.exchange(bad).empty());
  // faults
  kit.faults("[{ action: exception, exception_code: 2, function: read_registers }]");
  CHECK(kit.exchange(ether(18, {0x00, 10, 0x06, 0x00, 0x00, 0x64})) == ether(18, {0x02, 0x00, 0x02}));
  kit.faults("[{ action: wrong_transaction_id }]");
  CHECK(kit.exchange(ether(19, {0x00, 10, 0x1D})) == ether(20, {0x01, 10}));
}

TEST_CASE("S-Bus server: the serial data mode, with escapes") {
  register_protocol();
  testing::ServerKit kit("saia-sbus", "{}");
  for (int i = 0; i < 9; ++i) kit.memory_set("R", 20 + i, 100 * i);
  kit.memory_set("R", 20, static_cast<std::int64_t>(0xB5C50000u) - 0x100000000LL);
  Bytes data{0x01};
  for (int i = 0; i < 9; ++i) {
    const auto v = static_cast<std::uint32_t>(i == 0 ? 0xB5C50000u : 100u * static_cast<unsigned>(i));
    put_be32(data, v);
  }
  CHECK(kit.exchange(*parse_hex("B5 00 01 06 08 00 14 FD 0F")) == serial(data));
  // a write split by the escape of B5 in a value
  CHECK(kit.exchange(serial({0x00, 0x01, 0x0E, 0x05, 0x00, 0x07, 0x00, 0x00, 0x00, 0xB5})) == serial({0x02, 0x00, 0x00}));
  CHECK(kit.memory_get("R", 7) == 0xB5);
}

TEST_CASE("S-Bus scenario examples") {
  register_protocol();
  for (const char* name : {"saia-sbus-builtin.yaml", "saia-sbus-serial-builtin.yaml"}) {
    std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / name);
    std::stringstream t;
    t << in.rdbuf();
    auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
    const std::string why = std::string(name) + failures(r);
    CHECK_MESSAGE(r.passed, why);
  }
}
