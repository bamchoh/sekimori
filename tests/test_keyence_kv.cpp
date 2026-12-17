// KEYENCE KV host link: the server through the test kit (text in, text out), and the example
// scenario against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "keyence_kv/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("keyence-kv")) protocol::add_protocol(keyence_kv::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

Bytes line(const std::string& s) { return Bytes(s.begin(), s.end()); }
std::string str(const Bytes& b) { return std::string(b.begin(), b.end()); }

}  // namespace

TEST_CASE("KEYENCE KV server: commands and formats") {
  register_protocol();
  testing::ServerKit kit("keyence-kv");
  kit.memory_set("DM", 100, 100);
  kit.memory_set("DM", 101, 65535);

  CHECK(str(kit.exchange(line("RD DM100\r"))) == "00100\r\n");
  CHECK(str(kit.exchange(line("RD DM101.S\r"))) == "-00001\r\n");
  CHECK(str(kit.exchange(line("RD DM101.H\r"))) == "FFFF\r\n");
  CHECK(str(kit.exchange(line("RDS DM100 2\r"))) == "00100 65535\r\n");
  CHECK(str(kit.exchange(line("RD DM100.D\r"))) == "4294901860\r\n");  // 0xFFFF0064
  CHECK(str(kit.exchange(line("RD DM100.L\r"))) == "-0000065436\r\n");
  // writes
  CHECK(str(kit.exchange(line("WR DM10 1234\r"))) == "OK\r\n");
  CHECK(kit.memory_get("DM", 10) == 1234);
  CHECK(str(kit.exchange(line("WRS DM20.S 2 -1 +2\r"))) == "OK\r\n");
  CHECK(kit.memory_get("DM", 20) == 65535);
  CHECK(kit.memory_get("DM", 21) == 2);
  CHECK(str(kit.exchange(line("WR DM30.L -2\r"))) == "OK\r\n");
  CHECK(kit.memory_get("DM", 30) == 0xFFFE);
  CHECK(kit.memory_get("DM", 31) == 0xFFFF);
  // relays: channel + bit; a word format reads 16 points
  CHECK(str(kit.exchange(line("ST R1015\r"))) == "OK\r\n");
  CHECK(kit.memory_get("R", 10 * 16 + 15) == 1);
  CHECK(str(kit.exchange(line("STS R000 3\r"))) == "OK\r\n");
  CHECK(str(kit.exchange(line("RD R000.H\r"))) == "0007\r\n");
  CHECK(str(kit.exchange(line("RDS R000 4\r"))) == "1 1 1 0\r\n");
  CHECK(str(kit.exchange(line("RS R001\r"))) == "OK\r\n");
  CHECK(str(kit.exchange(line("RD R001\r"))) == "0\r\n");
  // queries; CR LF and lower case are accepted
  CHECK(str(kit.exchange(line("?K\r\n"))) == "55\r\n");
  CHECK(str(kit.exchange(line("rd dm100\r"))) == "00100\r\n");
  // errors
  CHECK(str(kit.exchange(line("RD DM65535\r"))) == "E0\r\n");
  CHECK(str(kit.exchange(line("RD R016\r"))) == "E0\r\n");  // bit 16 is not a bit
  CHECK(str(kit.exchange(line("RDS DM65534 2\r"))) == "E0\r\n");
  CHECK(str(kit.exchange(line("ST DM0\r"))) == "E0\r\n");
  CHECK(str(kit.exchange(line("XX\r"))) == "E1\r\n");
  CHECK(str(kit.exchange(line("WR DM0 70000\r"))) == "E1\r\n");
  CHECK(str(kit.exchange(line("WRS DM0 2 1\r"))) == "E1\r\n");
  // a command split over two sends
  kit.exchange(line("RD DM"), 50);
  CHECK(str(kit.exchange(line("100\r"))) == "00100\r\n");
}

TEST_CASE("KEYENCE KV server: model code and faults") {
  register_protocol();
  testing::ServerKit kit("keyence-kv", "model_code: \"54\"");
  CHECK(str(kit.exchange(line("?K\r"))) == "54\r\n");
  kit.faults("[ { action: exception, exception_code: 4, function: WR } ]");
  CHECK(str(kit.exchange(line("WR DM0 1\r"))) == "E4\r\n");
  // As with every protocol here, the request was carried out; only the answer is changed.
  CHECK(str(kit.exchange(line("RD DM0\r"))) == "00001\r\n");
  kit.faults("[ { action: no_response, area: DM, address: 5..6 } ]");
  CHECK(kit.exchange(line("RDS DM0 6\r")).empty());
  CHECK_FALSE(kit.exchange(line("RDS DM0 5\r")).empty());
}

TEST_CASE("KEYENCE KV scenario against the built-in server") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "keyence-kv-builtin.yaml");
  std::stringstream text;
  text << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(text.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}

TEST_CASE("KEYENCE KV over TCP and UDP") {
  register_protocol();
  for (const char* type : {"tcp", "udp"}) {
    CAPTURE(type);
    auto r = scenario::run_scenario(scenario::parse_scenario(std::string("protocol: keyence-kv\ntarget: { type: ") + type +
                                                             R"(, host: 127.0.0.1, port: 18501 }
timeout_ms: 300
server: { data: { DM: { 0: [7, 8] } } }
steps:
  - request: { read: DM0, count: 2 }
    expect: { values: [7, 8] }
  - request: { write: DM1, value: 9 }
  - request: { read: DM1 }
    expect: { values: [9] }
)"));
    CHECK_MESSAGE(r.passed, failures(r));
  }
}
