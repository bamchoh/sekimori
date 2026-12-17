// Yokogawa FA-M3 protocol: the server through the test kit (bytes in, bytes out), and scenarios
// against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "fa_m3/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  // A protocol in the registry (src/core/protocol/protocol.cpp) is already there.
  if (!protocol::find("fa-m3")) protocol::add_protocol(fa_m3::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

}  // namespace

static Bytes bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }

static std::string text_of(const Bytes& b) { return std::string(b.begin(), b.end()); }

// Ethernet: sends "01" + command + CR LF, returns the answer without CR LF.
static std::string ask(testing::ServerKit& kit, const std::string& command, const std::string& cpu = "1") {
  std::string a = text_of(kit.exchange(bytes("0" + cpu + command + "\r\n")));
  if (a.size() >= 2 && a.substr(a.size() - 2) == "\r\n") a.resize(a.size() - 2);
  return a;
}

TEST_CASE("FA-M3 server: Ethernet commands") {
  register_protocol();
  testing::ServerKit kit("fa-m3");
  kit.memory_set("D", 0, 100);  // D00001
  kit.memory_set("D", 1, 0xF0A5);
  CHECK(ask(kit, "WRDD00001,02") == "11OK0064F0A5");
  CHECK(ask(kit, "WRDD1,01") == "11OK0064");  // a short number reads too
  CHECK(ask(kit, "WWRD00010,02,1234ABCD") == "11OK");
  CHECK(kit.memory_get("D", 9) == 0x1234);
  CHECK(kit.memory_get("D", 10) == 0xABCD);
  CHECK(ask(kit, "BWRY00301,004,1011") == "11OK");
  CHECK(ask(kit, "BRDY00301,005") == "11OK10110");
  CHECK(ask(kit, "WRDY00301,01") == "11OK000D");  // 16 bits from Y00301
  CHECK(ask(kit, "WWRI00001,01,8001") == "11OK");
  CHECK(kit.memory_get("I", 0) == 1);
  CHECK(kit.memory_get("I", 15) == 1);
  CHECK(ask(kit, "BRR03Y00301,Y00302,I00016") == "11OK101");
  CHECK(ask(kit, "BRW02M00001,1,M00003,1") == "11OK");
  CHECK(ask(kit, "BRDM00001,003") == "11OK101");
  CHECK(ask(kit, "WRR03D00001,D00010,TP0001") == "11OK006412340000");
  CHECK(ask(kit, "WRW02D00001,0001,CP3072,FFFF") == "11OK");
  CHECK(kit.memory_get("CP", 3071) == 0xFFFF);
  CHECK(ask(kit, "WRDD00001,01", "3") == "13OK0001");  // CPU 3: the same memory
  // a request split over two sends
  kit.exchange(bytes("01WRD"), 50);
  CHECK(text_of(kit.exchange(bytes("D00001,01\r\n"))) == "11OK0001\r\n");
  // errors: EC1 EC2
  CHECK(ask(kit, "XYZD00001,01") == "11ER0200");
  CHECK(ask(kit, "WRDQ00001,01") == "11ER0300");
  CHECK(ask(kit, "WRDD65535,02") == "11ER0300");  // past the end
  CHECK(ask(kit, "BRDD00001,001") == "11ER0300");  // bits of a word device
  CHECK(ask(kit, "WRDD00001,65") == "11ER0500");
  CHECK(ask(kit, "WWRD00001,01,12") == "11ER0400");
  CHECK(ask(kit, "BWRY00301,001,2") == "11ER0400");
  CHECK(ask(kit, "WRDD00001,01", "5") == "15ER0100");
}

TEST_CASE("FA-M3 server: serial frames, checksum and faults") {
  register_protocol();
  testing::ServerKit kit("fa-m3", "frame: serial\nstation: 2\nchecksum: true");
  auto sum = [](const std::string& s) {
    unsigned x = 0;
    for (unsigned char c : s) x += c;
    char buf[4];
    std::snprintf(buf, sizeof buf, "%02X", x & 0xFF);
    return std::string(buf);
  };
  auto frame = [&](const std::string& inner) { return "\x02" + inner + sum(inner) + "\x03\r"; };
  CHECK(sum("0101ABRDX00201,16") == "B9");  // the manual's example
  kit.memory_set("D", 0, 7);
  CHECK(text_of(kit.exchange(bytes(frame("02010WRDD00001,01")))) == frame("0201OK0007"));
  CHECK(text_of(kit.exchange(bytes(frame("0201AWWRD00001,01,0008")))) == frame("0201OK"));
  CHECK(kit.memory_get("D", 0) == 8);
  // another station: no answer; a wrong sum: error 42
  CHECK(kit.exchange(bytes(frame("01010WRDD00001,01"))).empty());
  CHECK(text_of(kit.exchange(bytes("\x02" "02010WRDD00001,0100\x03\r"))) == frame("0201ER4200"));

  kit.faults("[ { action: exception, exception_code: 6, function: WWR } ]");
  CHECK(text_of(kit.exchange(bytes(frame("02010WWRD00001,01,0009")))) == frame("0201ER0600"));
  CHECK(kit.memory_get("D", 0) == 9);  // done before the fault changes the answer
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(text_of(kit.exchange(bytes(frame("02010WRDD00001,01")))) == frame("0301OK0009"));
  kit.faults("[ { action: bad_checksum } ]");
  CHECK(text_of(kit.exchange(bytes(frame("02010WRDD00001,01")))) != frame("0201OK0009"));
  kit.faults("[ { action: no_response, area: D, address: 4 } ]");
  CHECK(kit.exchange(bytes(frame("02010WRDD00005,01"))).empty());
  CHECK_FALSE(kit.exchange(bytes(frame("02010WRDD00006,01"))).empty());
}

TEST_CASE("FA-M3 scenario against the built-in server") {
  register_protocol();
  for (const char* name : {"fa-m3-builtin.yaml", "fa-m3-serial-builtin.yaml"}) {
    CAPTURE(name);
    std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / name);
    std::stringstream text;
    text << in.rdbuf();
    auto r = scenario::run_scenario(scenario::parse_scenario(text.str()));
    CHECK_MESSAGE(r.passed, failures(r));
  }
}

TEST_CASE("FA-M3 over TCP and UDP") {
  register_protocol();
  for (const char* type : {"tcp", "udp"}) {
    CAPTURE(type);
    auto r = scenario::run_scenario(scenario::parse_scenario(std::string("protocol: fa-m3\ntarget: { type: ") + type +
                                                             R"(, host: 127.0.0.1, port: 12389 }
timeout_ms: 300
server: { data: { D: { 0: [7, 8] } } }
steps:
  - request: { read: D00001, count: 2 }
    expect: { values: [7, 8] }
  - request: { write: D00002, value: 9 }
  - request: { read: D00002 }
    expect: { values: [9] }
)"));
    CHECK_MESSAGE(r.passed, failures(r));
  }
}
