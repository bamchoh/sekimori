// Pro-face Memory Link: the display (server) through the test kit with the manual's examples,
// and the host (client) in scenarios against the built-in display.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "memlink/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }
std::string str(const Bytes& b) { return std::string(b.begin(), b.end()); }

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

bool run_file(const std::string& name) {
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / name);
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
  return r.passed;
}

// A scenario for one link: keys such as "frame: serial, code: binary", the same for the host
// and the display.
bool run_link(const std::string& link) {
  std::string yaml = "name: link\nprotocol: memlink\ntarget: { type: builtin }\ntimeout_ms: 300\n";
  std::string server = "server:\n  data: { memory: { 5: [0x0502, 0x0205] } }\n";
  std::stringstream keys(link);
  for (std::string key; std::getline(keys, key, ',');) {
    key.erase(0, key.find_first_not_of(' '));
    yaml += key + "\n";
    server += "  " + key + "\n";
  }
  yaml += server +
          "steps:\n"
          "  - request: { read: 5, count: 2 }\n"
          "    expect: { status: ok, values: [0x0502, 0x0205] }\n"
          "  - request: { write: 10, values: [0x0505, 2, 0xFFFF] }\n"
          "    expect: { status: ok }\n"
          "  - request: { read: 10, count: 3 }\n"
          "    expect: { values: [0x0505, 2, 65535] }\n"
          "  - request: { read: 9998, count: 3 }\n"
          "    expect: { status: exception }\n";
  auto r = scenario::run_scenario(scenario::parse_scenario(yaml));
  std::string why = link + failures(r);
  CHECK_MESSAGE(r.passed, why);
  return r.passed;
}

}  // namespace

TEST_CASE("Memory Link display, Ethernet: the manual's examples") {
  testing::ServerKit kit("memlink");
  // write 1A2C, 145B at 100: 'B' 00 00 00, length 10, ESC W 0064 0002 1A2C 145B -> 'b' ... ACK
  CHECK(to_hex(kit.exchange(*parse_hex("42 00 00 00 00 00 00 0A 1B 57 00 64 00 02 1A 2C 14 5B"))) ==
        "62 00 00 00 00 00 00 01 06");
  CHECK(kit.memory_get("memory", 101) == 0x145B);
  // read them back: length 6, ESC R 0064 0002 -> ESC A 1A2C 145B
  CHECK(to_hex(kit.exchange(*parse_hex("42 00 00 00 00 00 00 06 1B 52 00 64 00 02"))) ==
        "62 00 00 00 00 00 00 06 1B 41 1A 2C 14 5B");
  // past the end, an unknown command, a write whose count does not match its words: NAK
  CHECK(to_hex(kit.exchange(*parse_hex("42 00 00 00 00 00 00 06 1B 52 27 0F 00 02"))) == "62 00 00 00 00 00 00 01 15");
  CHECK(to_hex(kit.exchange(*parse_hex("42 00 00 00 00 00 00 02 1B 5A"))) == "62 00 00 00 00 00 00 01 15");
  CHECK(to_hex(kit.exchange(*parse_hex("42 00 00 00 00 00 00 08 1B 57 00 64 00 02 00 01"))) == "62 00 00 00 00 00 00 01 15");
  // split over two sends
  kit.exchange(*parse_hex("42 00 00 00 00"), 50);
  CHECK(to_hex(kit.exchange(*parse_hex("00 00 06 1B 52 00 64 00 01"))) == "62 00 00 00 00 00 00 04 1B 41 1A 2C");
}

TEST_CASE("Memory Link display, serial ASCII 1:1: the manual's examples") {
  testing::ServerKit kit("memlink", "{ frame: serial }");
  // ESC W 0064 0002 1A2C 145B, sum C1, CR LF -> ACK CR LF
  CHECK(str(kit.exchange(text("\x1bW006400021A2C145BC1\r\n"))) == "\x06\r\n");
  // ESC R 0064 0002, sum F9 -> ESC A 1A2C 145B ETX, sum 22
  CHECK(str(kit.exchange(text("\x1bR00640002F9\r\n"))) == "\x1b" "A1A2C145B\x03" "22\r\n");
  // a host that puts ETX before the sum is understood too
  CHECK(str(kit.exchange(text("\x1bR00640002\x03" "FC\r\n"))) == "\x1b" "A1A2C145B\x03" "22\r\n");
  // a wrong sum, an unknown command: NAK
  CHECK(str(kit.exchange(text("\x1bR00640002F8\r\n"))) == "\x15\r\n");
  CHECK(kit.logged(LogKind::Info, "sum"));
  CHECK(str(kit.exchange(text("\x1bZ1234\r\n"))) == "\x15\r\n");
}

TEST_CASE("Memory Link display, serial binary and 1:n") {
  {
    testing::ServerKit kit("memlink", "{ frame: serial, code: binary }");
    // the binary example: sum 8D -> ACK; read: sum D3 -> ESC A 1A2C 145B ETX 14
    CHECK(to_hex(kit.exchange(*parse_hex("1B 57 00 64 00 02 1A 2C 14 5B 8D"))) == "06");
    CHECK(to_hex(kit.exchange(*parse_hex("1B 52 00 64 00 02 D3"))) == "1B 41 1A 2C 14 5B 03 14");
  }
  {
    testing::ServerKit kit("memlink", "{ frame: serial, station: 2 }");
    CHECK(str(kit.exchange(text("\x05" "02\x1bW006400021A2C145BC1\r\n"))) == "02\x06\r\n");
    CHECK(kit.exchange(text("\x05" "03\x1bR00640002F9\r\n")).empty());  // another station
    CHECK(kit.logged(LogKind::Info, "not ours"));
    // FF: every station does it, none answers
    CHECK(kit.exchange(text("\x05" "FF\x1bW0064000100C8D8\r\n")).empty());
    CHECK(kit.memory_get("memory", 100) == 200);
  }
  {
    testing::ServerKit kit("memlink", "{ frame: serial, code: binary, station: 1 }");
    kit.memory_set("memory", 5, 0x0502);
    // address 0005 and the word 0502 have bytes 05 and 02: each is sent twice
    CHECK(to_hex(kit.exchange(*parse_hex("05 30 31 1B 52 00 05 05 00 01 73"))) == "30 31 1B 41 05 05 02 02 03 66");
    CHECK(kit.exchange(*parse_hex("05 30 31 1B 52 00 05 00 01 73")).empty());  // 05 not doubled: dropped
  }
}

TEST_CASE("Memory Link display, compatible mode") {
  testing::ServerKit kit("memlink", "{ frame: serial, mode: compatible }");
  CHECK(kit.exchange(text("\x1bW00641A2C145B\r")).empty());  // a write has no answer
  CHECK(kit.memory_get("memory", 100) == 0x1A2C);
  CHECK(str(kit.exchange(text("\x1bR00640002\r"))) == "\x1b" "A1A2C145B\r");
}

TEST_CASE("Memory Link display faults") {
  testing::ServerKit kit("memlink", "{ frame: serial }");
  const Bytes read = text("\x1bR00640002F9\r\n");
  kit.faults("[ { action: exception } ]");
  CHECK(str(kit.exchange(read)) == "\x15\r\n");
  kit.faults("[ { action: bad_checksum } ]");
  CHECK(str(kit.exchange(read)) == "\x1b" "A00000000\x03" "E0\r\n");
  kit.faults("[ { action: no_response, function: write } ]");
  CHECK_FALSE(kit.exchange(read).empty());
}

TEST_CASE("Memory Link host against the built-in display") {
  CHECK(run_file("memlink-builtin.yaml"));
  CHECK(run_file("memlink-serial-builtin.yaml"));
  CHECK(run_link("frame: ethernet"));
  CHECK(run_link("frame: serial"));
  CHECK(run_link("frame: serial, checksum: false, crlf: false"));
  CHECK(run_link("frame: serial, crlf: false"));
  CHECK(run_link("frame: serial, code: binary"));
  CHECK(run_link("frame: serial, code: binary, station: 31"));
  CHECK(run_link("frame: serial, code: binary, checksum: false, station: 0"));
  CHECK(run_link("frame: serial, mode: compatible"));
}

TEST_CASE("Memory Link host sends the manual's frames") {
  auto sent = [](const std::string& link) {
    std::string yaml = "name: s\nprotocol: memlink\ntarget: { type: builtin }\ntimeout_ms: 300\n" + link +
                       "\nsteps:\n  - request: { write: 100, values: [0x1A2C, 0x145B] }\n"
                       "  - request: { read: 100, count: 2 }\n";
    auto r = scenario::run_scenario(scenario::parse_scenario(yaml));
    std::vector<std::string> out;
    for (const auto& s : r.steps) out.push_back(s.result ? to_hex(s.result->request) : "");
    return out;
  };
  auto ascii = sent("frame: ethernet");
  REQUIRE(ascii.size() == 2);
  CHECK(ascii[0] == "42 00 00 00 00 00 00 0A 1B 57 00 64 00 02 1A 2C 14 5B");
  CHECK(ascii[1] == "42 00 00 00 00 00 00 06 1B 52 00 64 00 02");
  auto binary = sent("frame: serial\ncode: binary\nserver: { frame: serial, code: binary }");
  REQUIRE(binary.size() == 2);
  CHECK(binary[0] == "1B 57 00 64 00 02 1A 2C 14 5B 8D");
  CHECK(binary[1] == "1B 52 00 64 00 02 D3");
  auto serial = sent("frame: serial\nserver: { frame: serial }");
  REQUIRE(serial.size() == 2);
  CHECK(serial[0] == to_hex(text("\x1bW006400021A2C145BC1\r\n")));
  CHECK(serial[1] == to_hex(text("\x1bR00640002F9\r\n")));
}
