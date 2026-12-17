// MC protocol on a serial line (4C / 3C / 2C / 1C, formats 4 and 5): the server through the test kit
// (bytes in, bytes out), and scenarios against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "mc_serial/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("mc-serial")) protocol::add_protocol(mc_serial::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

std::string sum(const std::string& s) {
  unsigned x = 0;
  for (unsigned char c : s) x += c;
  char buf[4];
  std::snprintf(buf, sizeof buf, "%02X", x & 0xFF);
  return buf;
}

Bytes bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }
std::string str(const Bytes& b) { return std::string(b.begin(), b.end()); }

// Format 4 messages with the sum check.
std::string enq(const std::string& t) { return "\x05" + t + sum(t) + "\r\n"; }
std::string stx(const std::string& t) { return "\x02" + t + "\x03" + sum(t + "\x03") + "\r\n"; }
std::string ack(const std::string& t) { return "\x06" + t + "\r\n"; }
std::string nak(const std::string& t) { return "\x15" + t + "\r\n"; }

std::string ask(testing::ServerKit& kit, const std::string& message) { return str(kit.exchange(bytes(message))); }

}  // namespace

TEST_CASE("MC serial server: 4C, 3C and 2C in format 4") {
  register_protocol();
  testing::ServerKit kit("mc-serial");
  kit.memory_set("D", 100, 0x1234);
  kit.memory_set("D", 101, 5);
  const std::string r4 = "F8" "00" "00" "FF" "03FF" "00" "00";
  CHECK(ask(kit, enq(r4 + "04010000D*0001000002")) == stx(r4 + "12340005"));
  CHECK(ask(kit, enq(r4 + "14010000D*0002000002ABCD0001")) == ack(r4));
  CHECK(kit.memory_get("D", 200) == 0xABCD);
  CHECK(kit.memory_get("D", 201) == 1);
  // bits: a character per point
  CHECK(ask(kit, enq(r4 + "14010001M*0000100003101")) == ack(r4));
  CHECK(ask(kit, enq(r4 + "04010001M*0000100004")) == stx(r4 + "1010"));
  // 3C and 2C: the same bodies after a shorter route
  const std::string r3 = "F9" "05" "00" "FF" "00";
  CHECK(ask(kit, enq(r3 + "04010000D*0001000001")) == stx(r3 + "1234"));
  const std::string r2 = "FB" "05" "00";
  CHECK(ask(kit, enq(r2 + "04010000D*0001010001")) == stx(r2 + "0005"));
  // errors: the end code after NAK, 4 digits
  CHECK(ask(kit, enq(r4 + "09990000D*0001000001")) == nak(r4 + "C059"));
  CHECK(ask(kit, "\x05" + r4 + "04010000D*000100000100\r\n") == nak(r4 + "C05C"));  // bad sum
  // the host's ACK after a read gets no answer
  CHECK(ask(kit, ack(r4)).empty());
}

TEST_CASE("MC serial server: 1C") {
  register_protocol();
  testing::ServerKit kit("mc-serial");
  kit.memory_set("D", 100, 100);
  kit.memory_set("D", 101, 0xBEEF);
  CHECK(ask(kit, enq("00FF" "WR0" "D0100" "02")) == stx("00FF" "0064BEEF"));
  CHECK(ask(kit, enq("00FF" "WW0" "D0200" "02" "1234ABCD")) == ack("00FF"));
  CHECK(kit.memory_get("D", 201) == 0xABCD);
  CHECK(ask(kit, enq("00FF" "BW0" "M0010" "03" "101")) == ack("00FF"));
  CHECK(ask(kit, enq("00FF" "BR0" "M0010" "04")) == stx("00FF" "1010"));
  CHECK(ask(kit, enq("00FF" "BW0" "X0040" "01" "1")) == ack("00FF"));  // X numbers are hex
  CHECK(kit.memory_get("X", 0x40) == 1);
  CHECK(ask(kit, enq("00FF" "WW0" "TN010" "01" "0007")) == ack("00FF"));
  CHECK(kit.memory_get("TN", 10) == 7);
  // the example of a public 1C client: station 00, PC FF, WR, wait A
  CHECK(ask(kit, enq("00FF" "WRA" "D0100" "01")) == stx("00FF" "0064"));
  // errors: 2 digits
  CHECK(ask(kit, enq("00FF" "XX0" "D0100" "01")) == nak("00FF" "06"));
  CHECK(ask(kit, enq("00FF" "BR0" "D0100" "01")) == nak("00FF" "06"));  // D is not a bit device
  CHECK(ask(kit, enq("00FF" "WR0" "SM100" "01")) == nak("00FF" "06"));  // not a 1C device
  CHECK(ask(kit, "\x05" "00FFWR0D010001" "00" "\r\n") == nak("00FF" "02"));
}

TEST_CASE("MC serial server: format 5, the manual's example") {
  register_protocol();
  testing::ServerKit kit("mc-serial");
  kit.memory_set("X", 0x40, 1);
  kit.memory_set("X", 0x42, 1);
  // X40.. 5 points as bits, station 05, network 07, PC 03, I/O 0004, unit 00, self 01
  Bytes req = *parse_hex("10 02 12 00 F8 05 07 03 04 00 01 00 01 04 01 00 40 00 00 9C 05 00 10 03 30 35");
  Bytes answer = kit.exchange(req);
  // length 0F: F8, the route, FF FF, end code 0000, 3 bytes of bits (1 0 1 0 0)
  CHECK(to_hex(answer) == "10 02 0F 00 F8 05 07 03 04 00 01 00 FF FF 00 00 10 10 10 10 00 10 03 33 39");
  // an error answer: FF FF and the end code
  Bytes bad = *parse_hex("10 02 0C 00 F8 05 07 03 04 00 01 00 99 09 00 00 10 03");
  testing::ServerKit plain("mc-serial", "sum_check: off");
  CHECK(to_hex(plain.exchange(bad)) == "10 02 0C 00 F8 05 07 03 04 00 01 00 FF FF 59 C0 10 03");
}

TEST_CASE("MC serial server: station and faults") {
  register_protocol();
  testing::ServerKit kit("mc-serial", "station: 3");
  const std::string r0 = "F80000FF03FF0000";
  const std::string r3 = "F80300FF03FF0000";
  CHECK(ask(kit, enq(r0 + "04010000D*0000000001")).empty());
  CHECK(kit.logged(LogKind::Info, "not ours"));
  CHECK(ask(kit, enq(r3 + "04010000D*0000000001")) == stx(r3 + "0000"));
  kit.faults("[ { action: exception, exception_code: 0xC051, function: batch_write } ]");
  CHECK(ask(kit, enq(r3 + "14010000D*0000000001000A")) == nak(r3 + "C051"));
  CHECK(kit.memory_get("D", 0) == 10);  // done before the fault changes the answer
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(ask(kit, enq(r3 + "04010000D*0000000001")) == stx("F80400FF03FF0000" "000A"));
  kit.faults("[ { action: bad_checksum } ]");
  CHECK(ask(kit, enq(r3 + "04010000D*0000000001")) != stx(r3 + "000A"));
  kit.faults("[ { action: no_response, area: D, address: 7 } ]");
  CHECK(ask(kit, enq(r3 + "04010000D*0000070001")).empty());
  CHECK_FALSE(ask(kit, enq(r3 + "04010000D*0000080001")).empty());
  kit.faults("[ { action: exception, exception_code: 0x06 } ]");
  CHECK(ask(kit, enq("03FF" "WR0" "D0000" "01")) == nak("03FF" "06"));
}

TEST_CASE("MC serial server: a frame cut short, then a whole one") {
  register_protocol();
  testing::ServerKit kit("mc-serial");
  const std::string r4 = "F80000FF03FF0000";
  CHECK(ask(kit, "\x05" "F800" + enq(r4 + "04010000D*0000000001")) == stx(r4 + "0000"));
  CHECK(ask(kit, "junk" + enq("00FFWR0D000001")) == stx("00FF0000"));
}

TEST_CASE("MC serial scenarios: every frame against the built-in server") {
  register_protocol();
  for (const char* client : {"mc_frame: 4c", "mc_frame: 4c\nformat: 5", "mc_frame: 4c\nformat: 5\nsum_check: off",
                             "mc_frame: 3c", "mc_frame: 2c", "mc_frame: 1c", "mc_frame: 1c\nsum_check: off"}) {
    CAPTURE(client);
    const bool off = std::string(client).find("off") != std::string::npos;
    std::string text = std::string("name: t\nprotocol: mc-serial\ntarget: { type: builtin }\nstation: 2\n") + client +
                       "\nserver:\n  station: 2\n" + (off ? "  sum_check: off\n" : "") +
                       "  data: { D: { 100: [1, 2, 0x10] } }\n"
                       "steps:\n"
                       "  - request: { read: D100, count: 3 }\n"
                       "    expect: { status: ok, values: [1, 2, 16] }\n"
                       "  - request: { write: D200, values: [0x1010, 7] }\n"
                       "  - request: { read: D200, count: 2 }\n"
                       "    expect: { values: [0x1010, 7] }\n"
                       "  - request: { write: M5, values: [1, 0, 1], units: bit }\n"
                       "  - request: { read: M5, count: 3, units: bit }\n"
                       "    expect: { values: [1, 0, 1] }\n"
                       "  - request: { read: Y1F, units: bit }\n"
                       "    expect: { values: [0] }\n";
    auto r = scenario::run_scenario(scenario::parse_scenario(text));
    CHECK_MESSAGE(r.passed, failures(r));
  }
}

TEST_CASE("MC serial client: what 1C cannot send") {
  register_protocol();
  std::string text =
      "name: t\nprotocol: mc-serial\ntarget: { type: builtin }\nmc_frame: 1c\n"
      "steps:\n"
      "  - request: { read_random: [D0] }\n"
      "    expect: { status: error }\n"
      "  - request: { read: ZR0 }\n"
      "    expect: { status: error }\n"
      "  - request: { read: D10000 }\n"
      "    expect: { status: error }\n"
      "  - request: { text: \"WR0D000001\" }\n"
      "    expect: { status: ok }\n";
  auto r = scenario::run_scenario(scenario::parse_scenario(text));
  CHECK_MESSAGE(r.passed, failures(r));
}

TEST_CASE("MC serial scenario example") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "mc-serial-builtin.yaml");
  std::stringstream text;
  text << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(text.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
