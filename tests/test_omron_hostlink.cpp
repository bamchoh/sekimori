// Omron Host Link protocol (C-mode and FINS): the server through the test kit (bytes in, bytes out), and scenarios
// against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "omron_hostlink/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  // A protocol in the registry (src/core/protocol/protocol.cpp) is already there.
  if (!protocol::find("omron-hostlink")) protocol::add_protocol(omron_hostlink::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

}  // namespace

static std::string fcs(const std::string& s) {
  unsigned x = 0;
  for (unsigned char c : s) x ^= c;
  char buf[4];
  std::snprintf(buf, sizeof buf, "%02X", x);
  return buf;
}

static Bytes bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }

// A command frame with its FCS.
static std::string cmd(const std::string& text) { return text + fcs(text) + "*\r"; }

static std::string ask(testing::ServerKit& kit, const std::string& text) {
  Bytes out = kit.exchange(bytes(cmd(text)));
  return std::string(out.begin(), out.end());
}

TEST_CASE("C-mode server: reads, writes and frames") {
  register_protocol();
  testing::ServerKit kit("omron-hostlink");
  kit.memory_set("DM", 0, 100);
  kit.memory_set("DM", 1, 0x1234);
  CHECK(ask(kit, "@00RD00000002") == cmd("@00RD0000641234"));
  CHECK(ask(kit, "@05WD00100001ABCD") == cmd("@05WD00"));
  CHECK(kit.memory_get("DM", 10) == 1);
  CHECK(kit.memory_get("DM", 11) == 0xABCD);
  CHECK(ask(kit, "@00WR0100FFFF") == cmd("@00WR00"));
  CHECK(ask(kit, "@00RR01000001") == cmd("@00RR00FFFF"));
  CHECK(ask(kit, "@00WH00050007") == cmd("@00WH00"));
  CHECK(kit.memory_get("HR", 5) == 7);
  CHECK(ask(kit, "@00RL00000001") == cmd("@00RL000000"));
  CHECK(ask(kit, "@00WL00020042") == cmd("@00WL00"));
  CHECK(kit.memory_get("CIO", 1002) == 0x42);  // LR is CIO 1000..1199
  CHECK(ask(kit, "@00WJ09590001") == cmd("@00WJ00"));  // AR959, the last
  CHECK(ask(kit, "@00WJ09600001") == cmd("@00WJ15"));
  CHECK(ask(kit, "@00WC00030009") == cmd("@00WC00"));
  CHECK(kit.memory_get("TIM", 3) == 9);
  CHECK(ask(kit, "@00RC00030001") == cmd("@00RC000009"));
  CHECK(ask(kit, "@00TSHELLO") == cmd("@00TS00HELLO"));
  // errors
  CHECK(ask(kit, "@00XX0000") == cmd("@00IC"));
  CHECK(ask(kit, "@00RD99990002") == cmd("@00RD15"));  // past the end
  CHECK(ask(kit, "@00RD00A00001") == cmd("@00RD15"));  // not BCD
  CHECK(ask(kit, "@00RD0000") == cmd("@00RD14"));
  CHECK(ask(kit, "@00WD0000123") == cmd("@00WD14"));
  std::string bad = "@00RD00000001" "00*\r";
  Bytes b = kit.exchange(bytes(bad));
  CHECK(std::string(b.begin(), b.end()) == cmd("@00RD13"));
  // a broken frame before a good one: the good one is answered
  Bytes r = kit.exchange(bytes("@00RD00" + cmd("@00RD00000001")));
  CHECK(std::string(r.begin(), r.end()) == cmd("@00RD000064"));
}

TEST_CASE("Host Link server: FINS (FA) like the real PLC") {
  register_protocol();
  testing::ServerKit kit("omron-hostlink");
  kit.memory_set("HR", 7, 0x0005);  // HR7.00 and HR7.02 on
  // An example from a real PLC: the whole 10-byte header, a memory read of 4 bits from HR7.00.
  Bytes out = kit.exchange(bytes("@00FA5800007013C00000000010101320007000004" "0F*\r"));
  CHECK(std::string(out.begin(), out.end()) == "@00FA00C00002000000013C00010101000001000100" "46*\r");
  // The short form: ICF DA2 SA2 SID; the answer's ICF is 40.
  kit.memory_set("DM", 100, 0x1234);
  CHECK(ask(kit, "@00FA0" "00000007" "0101" "82006400" "0001") == cmd("@00FA00" "40000007" "0101" "0000" "1234"));
  CHECK(ask(kit, "@00FA0" "00000008" "0102" "82006500" "0001" "ABCD") == cmd("@00FA00" "40000008" "0102" "0000"));
  CHECK(kit.memory_get("DM", 101) == 0xABCD);
  // FINS end codes come back in the FINS part; Host Link errors in the end code.
  CHECK(ask(kit, "@00FA0" "00000009" "0101" "FF000000" "0001") == cmd("@00FA00" "40000009" "0101" "1101"));
  CHECK(ask(kit, "@00FA0ZZ") == cmd("@00FA14"));
  Bytes bad = kit.exchange(bytes("@00FA5800007013C00000000010101320007000004" "1F*\r"));
  CHECK(std::string(bad.begin(), bad.end()) == cmd("@00FA13"));
  // C-mode and FINS share the memory
  CHECK(ask(kit, "@00RD01010001") == cmd("@00RD00ABCD"));
  // faults by FINS command
  kit.faults("[ { action: exception, exception_code: 0x1103, function: memory_read } ]");
  CHECK(ask(kit, "@00FA0" "0000000A" "0101" "82006400" "0001") == cmd("@00FA00" "4000000A" "0101" "1103"));
  kit.faults("[ { action: no_response, area: DM, address: 100 } ]");
  CHECK(ask(kit, "@00FA0" "0000000B" "0101" "82006400" "0001").empty());
  CHECK(ask(kit, "@00RD01000001").empty());  // the same place by C-mode
}

TEST_CASE("C-mode server: an answer in frames") {
  register_protocol();
  testing::ServerKit kit("omron-hostlink");
  for (std::uint32_t i = 0; i < 70; ++i) kit.memory_set("DM", i, i);
  std::string data;
  for (std::uint32_t i = 0; i < 70; ++i) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "%04X", i);
    data += buf;
  }
  Bytes first = kit.exchange(bytes(cmd("@00RD00000070")));
  std::string head = "@00RD00" + data.substr(0, 120);
  CHECK(std::string(first.begin(), first.end()) == head + fcs(head) + "\r");
  Bytes second = kit.exchange(bytes("\r"));
  std::string mid = data.substr(120, 124);
  CHECK(std::string(second.begin(), second.end()) == mid + fcs(mid) + "\r");
  Bytes third = kit.exchange(bytes("\r"));
  std::string last = data.substr(244);
  CHECK(std::string(third.begin(), third.end()) == last + fcs(last) + "*\r");
  CHECK(kit.exchange(bytes("\r")).empty());  // nothing more
}

TEST_CASE("C-mode server: unit and faults") {
  register_protocol();
  testing::ServerKit kit("omron-hostlink", "unit: 3");
  CHECK(ask(kit, "@00RD00000001").empty());
  CHECK(kit.logged(LogKind::Info, "not ours"));
  CHECK(ask(kit, "@03RD00000001") == cmd("@03RD000000"));
  kit.faults("[ { action: exception, exception_code: 1, function: WD } ]");
  CHECK(ask(kit, "@03WD00000005") == cmd("@03WD01"));
  CHECK(kit.memory_get("DM", 0) == 5);  // done before the fault changes the answer
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(ask(kit, "@03RD00000001") == cmd("@04RD000005"));
  kit.faults("[ { action: wrong_function } ]");
  CHECK(ask(kit, "@03RD00000001") == cmd("@03RR000005"));
  kit.faults("[ { action: bad_checksum } ]");
  CHECK(ask(kit, "@03RD00000001") != cmd("@03RD000005"));
  kit.faults("[ { action: no_response, area: DM, address: 7 } ]");  // FINS area names
  CHECK(ask(kit, "@03RD00070001").empty());
  CHECK_FALSE(ask(kit, "@03RD00080001").empty());
}

TEST_CASE("C-mode scenario against the built-in server") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "omron-hostlink-builtin.yaml");
  std::stringstream text;
  text << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(text.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
