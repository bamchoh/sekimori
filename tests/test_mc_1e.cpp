// MC protocol 1E frame (binary and ASCII): the server through the test kit (bytes in, bytes out),
// and scenarios against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "mc_1e/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("mc-1e")) protocol::add_protocol(mc_1e::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

std::string hex(testing::ServerKit& kit, const std::string& request) { return to_hex(kit.exchange(*parse_hex(request))); }
std::string text(testing::ServerKit& kit, const std::string& request) {
  Bytes b = kit.exchange(Bytes(request.begin(), request.end()));
  return std::string(b.begin(), b.end());
}

}  // namespace

TEST_CASE("1E server: the manual's examples (M100..M111 as bits)") {
  register_protocol();
  testing::ServerKit kit("mc-1e");
  for (int i = 0; i < 12; i += 2) kit.memory_set("M", static_cast<std::size_t>(100 + i), 1);
  // binary: subheader 00, PC FF, timer 000A, M100 (number 100, code 4D20), 12 points
  CHECK(hex(kit, "00 FF 0A 00 64 00 00 00 20 4D 0C 00") == "80 00 10 10 10 10 10 10");
  // ASCII: the device is its code then its number
  CHECK(text(kit, "00FF000A4D20000000640C00") == "8000101010101010");
  CHECK(text(kit, "00FF000A4D20000000640B00") == "800010101010101" "0");  // an odd count gets a "0"
}

TEST_CASE("1E server: words, writes, tests and errors") {
  register_protocol();
  testing::ServerKit kit("mc-1e");
  kit.memory_set("D", 100, 0x1234);
  kit.memory_set("D", 101, 5);
  CHECK(hex(kit, "01 FF 0A 00 64 00 00 00 20 44 02 00") == "81 00 34 12 05 00");
  CHECK(text(kit, "01FF000A4420000000640200") == "810012340005");
  CHECK(hex(kit, "03 FF 0A 00 C8 00 00 00 20 44 02 00 CD AB 01 00") == "83 00");
  CHECK(kit.memory_get("D", 200) == 0xABCD);
  CHECK(text(kit, "03FF000A4420000000C901000007") == "8300");
  CHECK(kit.memory_get("D", 201) == 7);
  CHECK(hex(kit, "02 FF 0A 00 0A 00 00 00 20 4D 03 00 10 10") == "82 00");
  CHECK(kit.memory_get("M", 10) == 1);
  CHECK(kit.memory_get("M", 11) == 0);
  CHECK(kit.memory_get("M", 12) == 1);
  // test (random write): points, 00, then device and value
  CHECK(hex(kit, "05 FF 0A 00 02 00 01 00 00 00 20 44 11 00 02 00 00 00 20 44 22 00") == "85 00");
  CHECK(kit.memory_get("D", 2) == 0x22);
  CHECK(hex(kit, "04 FF 0A 00 01 00 14 00 00 00 20 59 01") == "84 00");
  CHECK(kit.memory_get("Y", 0x14) == 1);
  CHECK(hex(kit, "13 FF 0A 00") == "93 00");
  CHECK(hex(kit, "15 FF 0A 00") == "95 00 F3");
  CHECK(hex(kit, "16 FF 0A 00 03 41 42 43") == "96 00 03 41 42 43");
  // errors: the completion code
  CHECK(hex(kit, "01 FF 0A 00 00 00 00 00 20 5A 01 00") == "81 56");  // "Z " is not a device
  CHECK(hex(kit, "01 FF 0A 00 FF FF FF 00 20 44 02 00") == "81 56");  // past the end
  CHECK(hex(kit, "00 FF 0A 00 00 00 00 00 20 44 01 00") == "80 57");  // D is not a bit device
  CHECK(text(kit, "01FF000A4420000000G40100") == "8154");
}

TEST_CASE("1E server: faults") {
  register_protocol();
  testing::ServerKit kit("mc-1e");
  kit.faults("[ { action: exception, exception_code: 0x5B, function: batch_write_words } ]");
  CHECK(hex(kit, "03 FF 0A 00 00 00 00 00 20 44 01 00 09 00") == "83 5B 10");
  CHECK(kit.memory_get("D", 0) == 9);
  kit.faults("[ { action: wrong_function } ]");
  CHECK(hex(kit, "01 FF 0A 00 00 00 00 00 20 44 01 00") == "80 00 09 00");
  kit.faults("[ { action: no_response, area: D, address: 7 } ]");
  CHECK(hex(kit, "01 FF 0A 00 07 00 00 00 20 44 01 00").empty());
}

TEST_CASE("1E scenarios: binary and ASCII against the built-in server") {
  register_protocol();
  for (const char* code : {"binary", "ascii"}) {
    CAPTURE(code);
    std::string t = std::string("name: t\nprotocol: mc-1e\ntarget: { type: builtin }\ncode: ") + code +
                    "\nserver:\n  data: { D: { 100: [1, 2, 0x10] } }\n"
                    "steps:\n"
                    "  - request: { read: D100, count: 3 }\n"
                    "    expect: { status: ok, values: [1, 2, 16] }\n"
                    "  - request: { write: D200, values: [0x1010, 7] }\n"
                    "  - request: { read: D200, count: 2 }\n"
                    "    expect: { values: [0x1010, 7] }\n"
                    "  - request: { write: M5, values: [1, 0, 1], units: bit }\n"
                    "  - request: { read: M5, count: 3, units: bit }\n"
                    "    expect: { values: [1, 0, 1] }\n"
                    "  - request: { write_random: { D0: 5, D9: 6 } }\n"
                    "  - request: { read: D9 }\n"
                    "    expect: { values: [6] }\n"
                    "  - request: { command: read_type_name }\n"
                    "    expect: { status: ok }\n"
                    "  - request: { command: loopback, data: \"HELLO\" }\n"
                    "    expect: { status: ok }\n"
                    "  - request: { remote: stop }\n"
                    "    expect: { status: ok }\n"
                    "  - request: { read_random: [D0] }\n"
                    "    expect: { status: error }\n";
    auto r = scenario::run_scenario(scenario::parse_scenario(t));
    CHECK_MESSAGE(r.passed, failures(r));
  }
}

TEST_CASE("1E scenario example") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "mc-1e-builtin.yaml");
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
