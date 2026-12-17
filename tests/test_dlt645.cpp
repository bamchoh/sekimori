// DL/T 645-2007: the server through the test kit (frames built by hand, including the well-known
// "read address" frame), and the scenario against the built-in server.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "dlt645/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("dlt645")) protocol::add_protocol(dlt645::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

// 68 address 68 C L data+33 CS 16 (address low byte first, as given)
Bytes frame(const Bytes& address, std::uint8_t control, const Bytes& data) {
  Bytes out{0x68};
  out.insert(out.end(), address.begin(), address.end());
  out.push_back(0x68);
  out.push_back(control);
  out.push_back(static_cast<std::uint8_t>(data.size()));
  for (auto b : data) out.push_back(static_cast<std::uint8_t>(b + 0x33));
  unsigned sum = 0;
  for (auto b : out) sum += b;
  out.push_back(static_cast<std::uint8_t>(sum));
  out.push_back(0x16);
  return out;
}

Bytes cat_bytes(Bytes a, const Bytes& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

const Bytes kMeter{0x01, 0x00, 0x00, 0x00, 0x00, 0x00};  // 000000000001
const Bytes kAny{0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA};

}  // namespace

TEST_CASE("DL/T 645: the read-address frame") {
  CHECK(frame(kAny, 0x13, {}) == *parse_hex("68 AA AA AA AA AA AA 68 13 00 DF 16"));
}

TEST_CASE("DL/T 645 server") {
  register_protocol();
  testing::ServerKit kit("dlt645", "{ password: \"02123456\" }");
  // read address, with the wake-up bytes before it
  CHECK(kit.exchange(cat_bytes(Bytes{0xFE, 0xFE, 0xFE, 0xFE}, frame(kAny, 0x13, {}))) == frame(kMeter, 0x93, kMeter));
  // forward active energy 12345.67 kWh: DI 00010000 -> 67 45 23 01
  CHECK(kit.exchange(frame(kMeter, 0x11, {0x00, 0x00, 0x01, 0x00})) ==
        frame(kMeter, 0x91, {0x00, 0x00, 0x01, 0x00, 0x67, 0x45, 0x23, 0x01}));
  // current, phase A 5.123 A (-XXX.XXX): 23 51 00
  CHECK(kit.exchange(frame(kMeter, 0x11, {0x00, 0x01, 0x02, 0x02})) ==
        frame(kMeter, 0x91, {0x00, 0x01, 0x02, 0x02, 0x23, 0x51, 0x00}));
  // no such item: error 02
  CHECK(kit.exchange(frame(kMeter, 0x11, {0x01, 0x02, 0x03, 0x04})) == frame(kMeter, 0xD1, {0x02}));
  // write the voltage of phase A with the password 02 123456 (PA P0 P1 P2 = 02 56 34 12): 230.5
  CHECK(kit.exchange(frame(kMeter, 0x14, {0x00, 0x01, 0x01, 0x02, 0x02, 0x56, 0x34, 0x12, 0, 0, 0, 0, 0x05, 0x23})) ==
        frame(kMeter, 0x94, {}));
  CHECK(kit.memory_get("02010100", 0) == 230.5);
  // a wrong password: error 04
  CHECK(kit.exchange(frame(kMeter, 0x14, {0x00, 0x01, 0x01, 0x02, 0x02, 0x00, 0x00, 0x00, 0, 0, 0, 0, 0x05, 0x23})) ==
        frame(kMeter, 0xD4, {0x04}));
  // a negative value: the sign bit
  kit.memory_set("02030000", 0, -1.5);
  CHECK(kit.exchange(frame(kMeter, 0x11, {0x00, 0x00, 0x03, 0x02})) ==
        frame(kMeter, 0x91, {0x00, 0x00, 0x03, 0x02, 0x00, 0x50, 0x81}));
  // another meter, a broadcast, a bad checksum: no response
  CHECK(kit.exchange(frame(Bytes{0x02, 0, 0, 0, 0, 0}, 0x11, {0x00, 0x00, 0x01, 0x00})).empty());
  CHECK(kit.exchange(frame(Bytes(6, 0x99), 0x08, {0, 0, 0, 1, 1, 0x26})).empty());
  Bytes bad = frame(kMeter, 0x11, {0x00, 0x00, 0x01, 0x00});
  bad[bad.size() - 2] ^= 0x01;
  CHECK(kit.exchange(bad).empty());
  // faults
  kit.faults("[{ action: exception, exception_code: 0x04, function: read }]");
  CHECK(kit.exchange(frame(kMeter, 0x11, {0x00, 0x00, 0x01, 0x00})) == frame(kMeter, 0xD1, {0x04}));
  kit.faults("[{ action: wrong_unit }]");
  CHECK(kit.exchange(frame(kMeter, 0x13, {})) == frame(Bytes{0x02, 0, 0, 0, 0, 0}, 0x93, kMeter));
  // write a new address, then the meter answers to it
  kit.faults("[]");
  const Bytes next{0x02, 0, 0, 0, 0, 0};
  CHECK(kit.exchange(frame(kAny, 0x15, next)) == frame(next, 0x95, {}));
  CHECK(kit.exchange(frame(next, 0x13, {})) == frame(next, 0x93, next));
}

TEST_CASE("DL/T 645 scenario example") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "dlt645-builtin.yaml");
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
