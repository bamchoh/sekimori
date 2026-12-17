// Example protocol: the server through the test kit (bytes in, bytes out), and scenarios
// against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "example/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  // A protocol in the registry (src/core/protocol/protocol.cpp) is already there.
  if (!protocol::find("example")) protocol::add_protocol(example::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

}  // namespace

TEST_CASE("Example server: bytes in, bytes out") {
  register_protocol();
  testing::ServerKit kit("example", "unit: 1");
  kit.memory_set("words", 10, 0x1234);

  // read 1 word at 10: id 7, length 6, unit 1, function 1, address 10, count 1
  CHECK(to_hex(kit.exchange(*parse_hex("00 07 00 06 01 01 00 0A 00 01"))) == "00 07 00 05 01 01 00 12 34");
  // write 2 words at 20
  CHECK(to_hex(kit.exchange(*parse_hex("00 08 00 0A 01 02 00 14 00 02 00 01 FF FF"))) == "00 08 00 03 01 02 00");
  CHECK(kit.memory_get("words", 21) == 65535);
  // another unit: no answer
  CHECK(kit.exchange(*parse_hex("00 09 00 06 05 01 00 0A 00 01")).empty());
  CHECK(kit.logged(LogKind::Info, "not ours"));
  // a request split over two sends is cut back into one frame
  kit.exchange(*parse_hex("00 0A 00 06 01"), 50);
  CHECK(to_hex(kit.exchange(*parse_hex("01 00 0A 00 01"))) == "00 0A 00 05 01 01 00 12 34");
}

TEST_CASE("Example server: faults") {
  register_protocol();
  testing::ServerKit kit("example");
  const Bytes read10 = *parse_hex("00 07 00 06 01 01 00 0A 00 01");

  kit.faults("[ { action: exception, exception_code: 9 } ]");
  CHECK(to_hex(kit.exchange(read10)) == "00 07 00 03 01 01 09");
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(to_hex(kit.exchange(read10)) == "00 07 00 05 02 01 00 00 00");
  kit.faults("[ { action: no_response, area: words, address: 10 } ]");
  CHECK(kit.exchange(read10).empty());
  CHECK(kit.logged(LogKind::Fault, "no_response"));
  kit.faults("[ { action: no_response, area: words, address: 11 } ]");  // another address: answered
  CHECK_FALSE(kit.exchange(read10).empty());
  kit.faults("[ { action: duplicate } ]");  // a common (byte-level) action
  CHECK(kit.exchange(read10).size() == 2 * 9);
}

TEST_CASE("Example scenario against the built-in server") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "example-builtin.yaml");
  std::stringstream text;
  text << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(text.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
