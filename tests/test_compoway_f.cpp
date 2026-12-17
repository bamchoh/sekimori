// Omron CompoWay/F: the server through the test kit (bytes in, bytes out), and scenarios against the
// built-in server (client and server together).
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "compoway_f/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("compoway-f")) protocol::add_protocol(compoway_f::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

// STX text ETX BCC
std::string frame(const std::string& text) {
  unsigned x = 0x03;
  for (unsigned char c : text) x ^= c;
  return "\x02" + text + "\x03" + std::string(1, static_cast<char>(x));
}

std::string ask(testing::ServerKit& kit, const std::string& text) {
  std::string f = frame(text);
  Bytes b = kit.exchange(Bytes(f.begin(), f.end()));
  return std::string(b.begin(), b.end());
}

}  // namespace

TEST_CASE("CompoWay/F: the manual's BCC example") {
  // node 00, sub-address 00, SID 0, MRC 05 SRC 03: the BCC is 35H
  CHECK(static_cast<unsigned char>(frame("000000503").back()) == 0x35);
}

TEST_CASE("CompoWay/F server: variable area, attributes, echoback") {
  register_protocol();
  testing::ServerKit kit("compoway-f");
  kit.memory_set("C0", 0, 250);
  kit.memory_set("C1", 3, -5);
  CHECK(ask(kit, "010000101C00000000001") == frame("0100000101" "0000" "000000FA"));
  CHECK(ask(kit, "010000101C10003000001") == frame("0100000101" "0000" "FFFFFFFB"));
  CHECK(ask(kit, "0100001018100030000010") .empty() == false);
  CHECK(ask(kit, "010000101810003000001") == frame("0100000101" "0000" "FFFB"));  // the low word
  CHECK(ask(kit, "010000102C10010000002" "000000640000012C") == frame("0100000102" "0000"));
  CHECK(kit.memory_get("C1", 0x10) == 100);
  CHECK(kit.memory_get("C1", 0x11) == 300);
  CHECK(ask(kit, "0100001028300050000010007") == frame("0100000102" "0000"));
  CHECK(kit.memory_get("C3", 5) == 7);
  CHECK(ask(kit, "010000503") == frame("0100000503" "0000" "E5CN      00D9"));
  CHECK(ask(kit, "010000801HELLO") == frame("0100000801" "0000" "HELLO"));
  CHECK(ask(kit, "0100030050100") == frame("0100003005" "0000"));
  // errors: response codes
  CHECK(ask(kit, "010000101C20000000001") == frame("0100000101" "1101"));  // no type C2
  CHECK(ask(kit, "010000102C00000000001" "00000001") == frame("0100000102" "1100"));  // C0 is read-only
  CHECK(ask(kit, "010000102C10000000002" "00000001") == frame("0100000102" "1003"));
  CHECK(ask(kit, "010000101C1FFFF000002") == frame("0100000101" "1104"));
  CHECK(ask(kit, "010000101C1") == frame("0100000101" "1002"));
  CHECK(ask(kit, "010000999") == frame("0100000999" "0401"));
  // end codes: the frame
  std::string bad = frame("010000101C00000000001");
  bad.back() ^= 1;
  Bytes b = kit.exchange(Bytes(bad.begin(), bad.end()));
  CHECK(std::string(b.begin(), b.end()) == frame("010013"));
  CHECK(ask(kit, "01000") == frame("010014"));
  CHECK(ask(kit, "XX0000801HI").empty());  // broadcast: no answer
}

TEST_CASE("CompoWay/F server: node and faults") {
  register_protocol();
  testing::ServerKit kit("compoway-f", "node: 3");
  CHECK(ask(kit, "010000101C00000000001").empty());
  CHECK(kit.logged(LogKind::Info, "not ours"));
  CHECK(ask(kit, "030000101C00000000001") == frame("0300000101" "0000" "00000000"));
  kit.faults("[ { action: exception, exception_code: 0x2203, function: write_variable } ]");
  CHECK(ask(kit, "030000102C10000000001" "00000009") == frame("0300000102" "2203"));
  CHECK(kit.memory_get("C1", 0) == 9);
  kit.faults("[ { action: exception, exception_code: 0x14 } ]");
  CHECK(ask(kit, "030000101C10000000001") == frame("030014"));
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(ask(kit, "030000101C10000000001") == frame("0400000101" "0000" "00000009"));
  kit.faults("[ { action: wrong_function } ]");
  CHECK(ask(kit, "030000101C10000000001") == frame("0300000102" "0000" "00000009"));
  kit.faults("[ { action: no_response, area: C1, address: 7 } ]");
  CHECK(ask(kit, "030000101C10007000001").empty());
  CHECK_FALSE(ask(kit, "030000101C10008000001").empty());
}

TEST_CASE("CompoWay/F scenario example") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "compoway-f-builtin.yaml");
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
