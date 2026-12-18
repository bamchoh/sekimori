// Example ASCII protocol: the server through the test kit (text in, text out), and scenarios
// against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "example_ascii/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  // A protocol in the registry (src/core/protocol/protocol.cpp) is already there.
  if (!protocol::find("example-ascii")) protocol::add_protocol(example_ascii::make_protocol());
}

// The kit sends and returns bytes; these frames are text.
Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }
std::string text(const Bytes& b) { return std::string(b.begin(), b.end()); }

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

}  // namespace

TEST_CASE("Example ASCII server: text in, text out") {
  register_protocol();
  testing::ServerKit kit("example-ascii", "station: 1");
  kit.memory_set("words", 10, 0x1234);

  // read 1 word at 0x000A from station 01: '@' 01 RD 000A 01, FCS 27
  CHECK(text(kit.exchange(text("@01RD000A0127*\r"))) == "@01RD00123453*\r");
  // write 2 words at 0x0014
  CHECK(text(kit.exchange(text("@01WR0014020001FFFF42*\r"))) == "@01WR0044*\r");
  CHECK(kit.memory_get("words", 21) == 65535);
  // another station: no answer
  CHECK(kit.exchange(text("@05RD000A0123*\r")).empty());
  CHECK(kit.logged(LogKind::Info, "not ours"));
  // a wrong FCS: status 04
  CHECK(text(kit.exchange(text("@01RD000A0100*\r"))).rfind("@01RD04", 0) == 0);
  // a request split over two sends is cut back into one frame
  kit.exchange(text("@01RD00"), 50);
  CHECK(text(kit.exchange(text("0A0127*\r"))) == "@01RD00123453*\r");
  // noise before '@' is discarded; the frame after it is answered
  CHECK(text(kit.exchange(text("xx@01RD000A0127*\r"))) == "@01RD00123453*\r");
  CHECK(kit.logged(LogKind::Info, "not a Example ASCII frame"));
}

TEST_CASE("Example ASCII server: faults") {
  register_protocol();
  testing::ServerKit kit("example-ascii");
  const Bytes read10 = text("@01RD000A0127*\r");

  kit.faults("[ { action: exception, exception_code: 9 } ]");
  CHECK(text(kit.exchange(read10)).rfind("@01RD09", 0) == 0);
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(text(kit.exchange(read10)).rfind("@02RD000000", 0) == 0);
  kit.faults("[ { action: bad_checksum } ]");
  CHECK(text(kit.exchange(read10)) == "@01RD00000056*\r");  // FCS 57 sent as 56
  kit.faults("[ { action: no_response, area: words, address: 10 } ]");
  CHECK(kit.exchange(read10).empty());
  CHECK(kit.logged(LogKind::Fault, "no_response"));
  kit.faults("[ { action: no_response, area: words, address: 11 } ]");  // another address: answered
  CHECK_FALSE(kit.exchange(read10).empty());
}

TEST_CASE("Example ASCII scenario against the built-in server") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "example-ascii-builtin.yaml");
  std::stringstream yaml;
  yaml << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(yaml.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
