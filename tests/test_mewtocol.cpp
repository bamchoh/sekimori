// Panasonic MEWTOCOL protocol: the server through the test kit (bytes in, bytes out), and scenarios
// against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "mewtocol/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  // A protocol in the registry (src/core/protocol/protocol.cpp) is already there.
  if (!protocol::find("mewtocol")) protocol::add_protocol(mewtocol::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

}  // namespace

static std::string bcc(const std::string& s) {
  unsigned x = 0;
  for (unsigned char c : s) x ^= c;
  char buf[4];
  std::snprintf(buf, sizeof buf, "%02X", x);
  return buf;
}

static Bytes bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }

// Sends a command (BCC added) and returns the answer without its BCC and CR ("" for none).
static std::string ask(testing::ServerKit& kit, const std::string& command) {
  Bytes out = kit.exchange(bytes(command + bcc(command) + "\r"));
  std::string a(out.begin(), out.end());
  if (a.empty()) return a;
  REQUIRE(a.size() >= 3);
  REQUIRE(a.back() == '\r');
  a.pop_back();
  std::string body = a.substr(0, a.size() - 2);
  CHECK(a.substr(a.size() - 2) == bcc(body));
  return body;
}

TEST_CASE("MEWTOCOL server: the manual's examples and every command") {
  register_protocol();
  testing::ServerKit kit("mewtocol");
  kit.memory_set("DT", 400, 100);
  // FP7 SCU manual: read DT400..DT401 of station 1, write DT400..DT401
  CHECK(to_hex(kit.exchange(bytes("%01#RDD004000040154\r"))) == to_hex(bytes("%01$RD6400000014\r")));
  CHECK(to_hex(kit.exchange(bytes("%01#WDD00400004016400000053\r"))) == to_hex(bytes("%01$WD13\r")));
  // "**" instead of the BCC
  CHECK(to_hex(kit.exchange(bytes("%01#RDD0040000400**\r"))) == to_hex(bytes("%01$RD640014\r")));

  CHECK(ask(kit, "%01#WDD0010000101FF001234") == "%01$WD");
  CHECK(kit.memory_get("DT", 100) == 0x00FF);
  CHECK(kit.memory_get("DT", 101) == 0x3412);
  CHECK(ask(kit, "%01#RDD0010000101") == "%01$RDFF001234");
  CHECK(ask(kit, "%01#WDL0000000000FFFF") == "%01$WD");
  CHECK(kit.memory_get("LD", 0) == 0xFFFF);
  CHECK(ask(kit, "%01#WDF9999999999FFFF") == "%01$WD");  // FL99999, the last

  // contacts: R010F is word 10, bit 15
  CHECK(ask(kit, "%01#WCSR010F1") == "%01$WC");
  CHECK(kit.memory_get("R", 10 * 16 + 15) == 1);
  CHECK(ask(kit, "%01#RCSR010F") == "%01$RC1");
  CHECK(ask(kit, "%01#RCSR0100") == "%01$RC0");
  CHECK(ask(kit, "%01#WCP2Y00011T00051") == "%01$WC");
  CHECK(ask(kit, "%01#RCP3Y0001T0005R010F") == "%01$RC111");
  CHECK(kit.memory_get("T", 5) == 1);
  // contact words: WR10 is R100..R10F
  CHECK(ask(kit, "%01#RCCR00100010") == "%01$RC0080");
  CHECK(ask(kit, "%01#WCCX0000000134120100") == "%01$WC");
  CHECK(kit.memory_get("X", 2) == 1);   // 0x1234: bit 2
  CHECK(kit.memory_get("X", 16) == 1);  // 0x0001 in the second word
  CHECK(ask(kit, "%01#RCCX00000001") == "%01$RC34120100");

  CHECK(ask(kit, "%01#RT") == "%01$RT2015320100000000");
  // station EE answers whatever the station, "<" header kept
  CHECK(ask(kit, "%EE#RCSR010F") == "%EE$RC1");
  CHECK(ask(kit, "<01#RCSR010F") == "<01$RC1");
  // station FF: done, no answer
  CHECK(ask(kit, "%FF#WCSR00001").empty());
  CHECK(kit.memory_get("R", 0) == 1);
  // a request split over two sends
  kit.exchange(bytes("%01#RCS"), 50);
  CHECK(to_hex(kit.exchange(bytes("R010F**\r"))) == to_hex(bytes(std::string("%01$RC1") + bcc("%01$RC1") + "\r")));
}

TEST_CASE("MEWTOCOL server: errors, station and faults") {
  register_protocol();
  testing::ServerKit kit("mewtocol", "unit: 3\nmodel_code: \"76\"");
  CHECK(ask(kit, "%01#RDD0000000000").empty());  // another station
  CHECK(kit.logged(LogKind::Info, "not ours"));
  CHECK(ask(kit, "%03#RT") == "%03$RT7615320100000000");
  CHECK(to_hex(kit.exchange(bytes("%03#RDD000000000000\r"))) == to_hex(bytes(std::string("%03!40") + bcc("%03!40") + "\r")));
  CHECK(ask(kit, "%03#XXX") == "%03!42");
  CHECK(ask(kit, "%03#RDD00000") == "%03!41");
  CHECK(ask(kit, "%03#RDD9999999999") == "%03$RD0000");
  CHECK(ask(kit, "%03#RDD0000500004") == "%03!61");  // end before start
  CHECK(ask(kit, "%03#RDQ0000000000") == "%03!61");  // no such data code
  CHECK(ask(kit, "%03#RCSQ0000") == "%03!61");       // no such contact code
  CHECK(ask(kit, "%03#WCSR00002") == "%03!61");
  CHECK(ask(kit, "%03#RCP9R0000") == "%03!61");
  CHECK(ask(kit, "%03#WDD0000000000XYZW") == "%03!61");
  CHECK(ask(kit, "%03#WDD0000000001FFFF") == "%03!41");  // one word short

  kit.faults("[ { action: exception, exception_code: 0x63, function: WD } ]");
  CHECK(ask(kit, "%03#WDD0000000000FFFF") == "%03!63");
  CHECK(kit.memory_get("DT", 0) == 0xFFFF);  // done before the fault changes the answer
  CHECK(ask(kit, "%03#RDD0000000000") == "%03$RDFFFF");
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(ask(kit, "%03#RT") == "%04$RT7615320100000000");
  kit.faults("[ { action: wrong_function } ]");
  CHECK(ask(kit, "%03#RDD0000000000") == "%03$WDFFFF");
  kit.faults("[ { action: bad_checksum } ]");
  Bytes bad = kit.exchange(bytes("%03#RT**\r"));
  std::string b(bad.begin(), bad.end());
  CHECK(b.substr(b.size() - 3, 2) != bcc(b.substr(0, b.size() - 3)));
  kit.faults("[ { action: no_response, area: DT, address: 5..6 } ]");
  CHECK(ask(kit, "%03#RDD0000600006").empty());
  CHECK_FALSE(ask(kit, "%03#RDD0000700007").empty());
}

TEST_CASE("MEWTOCOL scenario against the built-in server") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "mewtocol-builtin.yaml");
  std::stringstream text;
  text << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(text.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}

TEST_CASE("MEWTOCOL over TCP and UDP") {
  register_protocol();
  for (const char* type : {"tcp", "udp"}) {
    CAPTURE(type);
    auto r = scenario::run_scenario(scenario::parse_scenario(std::string("protocol: mewtocol\ntarget: { type: ") + type +
                                                             R"(, host: 127.0.0.1, port: 19094 }
timeout_ms: 300
server: { data: { DT: { 0: [7, 8] } } }
steps:
  - request: { read: DT0, count: 2 }
    expect: { values: [7, 8] }
  - request: { write: DT1, value: 9 }
  - request: { read: DT1 }
    expect: { values: [9] }
  - request: { write: R5, value: 1 }
  - request: { read: WR0 }
    expect: { values: [32] }
)"));
    CHECK_MESSAGE(r.passed, failures(r));
  }
}
