// KOYO DirectNET: the server through the test kit (the manual's LRC examples, the dialogue of a
// read and a write, ASCII mode, the byte-addressed data types), and the scenario against the
// built-in server (client and server together).
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "directnet/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("koyo-directnet")) protocol::add_protocol(directnet::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

std::uint8_t xor_of(const std::string& t) {
  std::uint8_t x = 0;
  for (char c : t) x ^= static_cast<std::uint8_t>(c);
  return x;
}

// SOH text ETB LRC (HEX mode)
Bytes header(const std::string& text) {
  Bytes out{0x01};
  out.insert(out.end(), text.begin(), text.end());
  out.push_back(0x17);
  out.push_back(xor_of(text));
  return out;
}

// STX data ETX|ETB LRC (HEX mode)
Bytes block(const Bytes& data, bool last = true) {
  Bytes out{0x02};
  out.insert(out.end(), data.begin(), data.end());
  std::uint8_t x = 0;
  for (auto b : data) x ^= b;
  out.push_back(last ? 0x03 : 0x17);
  out.push_back(x);
  return out;
}

Bytes cat(Bytes a, const Bytes& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

const Bytes kEnq1{'N', 0x21, 0x05};
const Bytes kAck1{'N', 0x21, 0x06};

}  // namespace

TEST_CASE("DirectNET: the manual's LRC examples") {
  // header "04 0 1 4101 01 90 01": LRC 08
  CHECK(xor_of("04014101019001") == 0x08);
  // data 21 32 03 51: LRC 41 (HEX), "05" (ASCII: the XOR of the characters)
  CHECK(block(Bytes{0x21, 0x32, 0x03, 0x51}).back() == 0x41);
  CHECK(xor_of("21320351") == 0x05);
}

TEST_CASE("DirectNET server: read and write V-memory") {
  register_protocol();
  testing::ServerKit kit("koyo-directnet", "{ station: 1 }");
  // V2000 is word 1024 (octal), header address 0401
  kit.memory_set("V", 1024, 0x1234);
  kit.memory_set("V", 1025, 0xABCD);
  CHECK(kit.exchange(kEnq1) == kAck1);
  // read 4 bytes of V-memory from V2000
  CHECK(kit.exchange(header("0101040100" "0400")) == cat(Bytes{0x06}, block(Bytes{0x34, 0x12, 0xCD, 0xAB})));
  CHECK(kit.exchange(Bytes{0x06}) == Bytes{0x04});
  CHECK(kit.exchange(Bytes{0x04}).empty());

  // write V2002 = 0x0102
  CHECK(kit.exchange(kEnq1) == kAck1);
  CHECK(kit.exchange(header("0181040300" "0200")) == Bytes{0x06});
  CHECK(kit.exchange(block(Bytes{0x02, 0x01})) == Bytes{0x06});
  CHECK(kit.exchange(Bytes{0x04}).empty());
  CHECK(kit.memory_get("V", 1026) == 0x0102);

  // a read of 300 bytes comes in two blocks: 256 (ETB) and 44 (ETX)
  CHECK(kit.exchange(kEnq1) == kAck1);
  Bytes answer = kit.exchange(header("0101000101" "2C00"));
  REQUIRE(answer.size() == 1 + 1 + 256 + 2);
  CHECK(answer[answer.size() - 2] == 0x17);
  answer = kit.exchange(Bytes{0x06});
  REQUIRE(answer.size() == 1 + 44 + 2);
  CHECK(answer[answer.size() - 2] == 0x03);
  CHECK(kit.exchange(Bytes{0x06}) == Bytes{0x04});
  CHECK(kit.exchange(Bytes{0x04}).empty());
}

TEST_CASE("DirectNET server: inputs, outputs and bits are views of V-memory") {
  register_protocol();
  testing::ServerKit kit("koyo-directnet", "{}");
  // X0..X17 live in V40400 (word 16640), low byte first
  kit.memory_set("V", 040400, 0x8001);
  CHECK(kit.exchange(Bytes{'N', 0x25, 0x05}) == Bytes{'N', 0x25, 0x06});
  CHECK(kit.exchange(header("0502010100" "0200")) == cat(Bytes{0x06}, block(Bytes{0x01, 0x80})));
  CHECK(kit.exchange(Bytes{0x06}) == Bytes{0x04});
  CHECK(kit.exchange(Bytes{0x04}).empty());
  // write C0..C7 (type 33, 0181) = 0x55 -> V40600 low byte
  CHECK(kit.exchange(Bytes{'N', 0x25, 0x05}) == Bytes{'N', 0x25, 0x06});
  CHECK(kit.exchange(header("0583018100" "0100")) == Bytes{0x06});
  CHECK(kit.exchange(block(Bytes{0x55})) == Bytes{0x06});
  CHECK(kit.exchange(Bytes{0x04}).empty());
  CHECK(kit.memory_get("V", 040600) == 0x55);
  // CT status (0321) is V41140
  kit.memory_set("V", 041140, 0x0300);
  CHECK(kit.exchange(Bytes{'N', 0x25, 0x05}) == Bytes{'N', 0x25, 0x06});
  CHECK(kit.exchange(header("0503032200" "0100")) == cat(Bytes{0x06}, block(Bytes{0x03})));
  CHECK(kit.exchange(Bytes{0x06}) == Bytes{0x04});
  CHECK(kit.exchange(Bytes{0x04}).empty());
}

TEST_CASE("DirectNET server: refusals") {
  register_protocol();
  testing::ServerKit kit("koyo-directnet", "{ station: 1 }");
  // another station: no answer
  CHECK(kit.exchange(Bytes{'N', 0x22, 0x05}).empty());
  // a header with a wrong LRC: NAK
  CHECK(kit.exchange(kEnq1) == kAck1);
  Bytes bad = header("0101040100" "0200");
  bad.back() ^= 0xFF;
  CHECK(kit.exchange(bad) == Bytes{0x15});
  // a header for an address outside the map: NAK
  CHECK(kit.exchange(header("0102020000" "0100")) == Bytes{0x15});
  // the slave in the header differs from the enquiry's: NAK
  CHECK(kit.exchange(header("0201040100" "0200")) == Bytes{0x15});
  // a data block with a wrong LRC: NAK, the write is not applied
  CHECK(kit.exchange(header("0181040100" "0200")) == Bytes{0x06});
  Bytes wrong = block(Bytes{0x09, 0x00});
  wrong.back() ^= 0x01;
  CHECK(kit.exchange(wrong) == Bytes{0x15});
  CHECK(kit.exchange(Bytes{0x04}).empty());
  CHECK(kit.memory_get("V", 1024) == 0);
  // fault: exception answers the header NAK; bad_checksum spoils the data block's LRC
  kit.faults("[{ action: exception, function: read }]");
  CHECK(kit.exchange(kEnq1) == kAck1);
  CHECK(kit.exchange(header("0101040100" "0200")) == Bytes{0x15});
  CHECK(kit.exchange(Bytes{0x04}).empty());
  kit.faults("[{ action: bad_checksum, function: read }]");
  CHECK(kit.exchange(kEnq1) == kAck1);
  Bytes spoiled = kit.exchange(header("0101040100" "0200"));
  REQUIRE(spoiled.size() == 1 + 1 + 2 + 2);
  CHECK(spoiled.back() != 0x00);
}

TEST_CASE("DirectNET server: ASCII mode") {
  register_protocol();
  testing::ServerKit kit("koyo-directnet", "{ mode: ascii }");
  kit.memory_set("V", 1024, 0x1234);
  CHECK(kit.exchange(kEnq1) == kAck1);
  std::string h = "0101040100" "0200";
  Bytes hdr{0x01};
  hdr.insert(hdr.end(), h.begin(), h.end());
  hdr.push_back(0x17);
  const std::string lrc = "0" + std::string(1, "0123456789ABCDEF"[xor_of(h) & 0xF]);
  REQUIRE((xor_of(h) >> 4) == 0);
  hdr.insert(hdr.end(), lrc.begin(), lrc.end());
  // the data "3412" and its LRC, the XOR of those characters, as 2 characters
  const std::string data = "3412";
  char sum[3];
  std::snprintf(sum, sizeof sum, "%02X", xor_of(data));
  Bytes expect{0x06, 0x02};
  expect.insert(expect.end(), data.begin(), data.end());
  expect.push_back(0x03);
  expect.push_back(static_cast<std::uint8_t>(sum[0]));
  expect.push_back(static_cast<std::uint8_t>(sum[1]));
  CHECK(kit.exchange(hdr) == expect);
  CHECK(kit.exchange(Bytes{0x06}) == Bytes{0x04});
}

TEST_CASE("DirectNET scenario example") {
  register_protocol();
  for (const char* name : {"koyo-directnet-builtin.yaml"}) {
    std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / name);
    std::stringstream t;
    t << in.rdbuf();
    auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
    CHECK_MESSAGE(r.passed, failures(r));
  }
}
