#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "scenario/scenario.hpp"
#include "scenario/server_host.hpp"
#include "slmp/slmp.hpp"

using namespace sekimori;

namespace {

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

scenario::RunResult run_text(const std::string& yaml) { return scenario::run_scenario(scenario::parse_scenario(yaml)); }

}  // namespace

TEST_CASE("SLMP devices") {
  auto a = slmp::parse_address("D100");
  REQUIRE(a);
  CHECK(to_hex(slmp::encode_device(*a)) == "64 00 00 A8");
  a = slmp::parse_address("x1f");
  REQUIRE(a);
  CHECK(slmp::format_address(*a) == "X1F");
  CHECK(to_hex(slmp::encode_device(*a)) == "1F 00 00 9C");
  CHECK(slmp::format_address(*slmp::parse_address("SM400")) == "SM400");
  CHECK(slmp::format_address(*slmp::parse_address("ZR10")) == "ZR10");
  CHECK(slmp::format_address(*slmp::parse_address("SW1A")) == "SW1A");
  CHECK_FALSE(slmp::parse_address("D1F"));
  CHECK_FALSE(slmp::parse_address("Q1"));
  CHECK_FALSE(slmp::parse_address("D65536"));
}

TEST_CASE("SLMP frames") {
  slmp::Frame f;
  f.timer = 0x10;
  f.body = *parse_hex("01 04 00 00 64 00 00 A8 03 00");
  Bytes req = slmp::build_request(f);
  // the batch read of D100, 3 points from the manuals' 3E example form
  CHECK(to_hex(req) == "50 00 00 FF FF 03 00 0C 00 10 00 01 04 00 00 64 00 00 A8 03 00");
  CHECK(slmp::frame_length(req, false) == static_cast<long>(req.size()));
  std::string error;
  auto back = slmp::parse_frame(req, false, error);
  REQUIRE(back);
  CHECK(back->body == f.body);
  f.four_e = true;
  f.serial = 0x1234;
  req = slmp::build_request(f);
  CHECK(to_hex(Bytes(req.begin(), req.begin() + 6)) == "54 00 34 12 00 00");
  back = slmp::parse_frame(req, false, error);
  REQUIRE(back);
  CHECK(back->serial == 0x1234);
  CHECK(slmp::frame_length(*parse_hex("11 22"), false) == -1);
  CHECK_FALSE(slmp::parse_frame(Bytes(req.begin(), req.end() - 1), false, error));
}

TEST_CASE("SLMP commands answered from memory") {
  protocol::Memory m(slmp::memory_areas());
  Bytes data;
  // batch write D10..11, read back
  CHECK(slmp::process(m, *parse_hex("01 14 00 00 0A 00 00 A8 02 00 34 12 CD AB"), data) == 0);
  CHECK(slmp::process(m, *parse_hex("01 04 00 00 0A 00 00 A8 02 00"), data) == 0);
  CHECK(to_hex(data) == "34 12 CD AB");
  // bit units: M0..2 = 1,0,1 then read 3 bits
  data.clear();
  CHECK(slmp::process(m, *parse_hex("01 14 01 00 00 00 00 90 03 00 10 10"), data) == 0);
  CHECK(slmp::process(m, *parse_hex("01 04 01 00 00 00 00 90 03 00"), data) == 0);
  CHECK(to_hex(data) == "10 10");
  // the long device form (subcommand 0002)
  data.clear();
  CHECK(slmp::process(m, *parse_hex("01 04 02 00 0A 00 00 00 A8 00 01 00"), data) == 0);
  CHECK(to_hex(data) == "34 12");
  // errors
  data.clear();
  CHECK(slmp::process(m, *parse_hex("01 04 01 00 0A 00 00 A8 01 00"), data) == slmp::end::content);  // bits of a word device
  CHECK(slmp::process(m, *parse_hex("01 04 00 00 FF FF 00 A8 02 00"), data) == slmp::end::device_range);
  CHECK(slmp::process(m, *parse_hex("01 04 00 00 00 00 00 A8 C1 03"), data) == slmp::end::points);
  CHECK(slmp::process(m, *parse_hex("01 14 00 00 00 00 00 A8 02 00 01 00"), data) == slmp::end::length);
  CHECK(slmp::process(m, *parse_hex("01 99 00 00"), data) == slmp::end::unsupported);
  // fault request: words of a bit device count 16 points each
  auto q = slmp::fault_request(*parse_hex("01 04 00 00 10 00 00 90 02 00"), 0xFF);
  CHECK(q.area == "M");
  CHECK(q.address == 16u);
  CHECK(q.count == 32u);
}

TEST_CASE("the SLMP example passes") {
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "slmp-builtin.yaml");
  std::ostringstream ss;
  ss << in.rdbuf();
  auto r = run_text(ss.str());
  INFO(failures(r));
  CHECK(r.passed);
}

TEST_CASE("SLMP 3E and 4E over TCP and UDP with real sockets") {
  for (const char* type : {"tcp", "udp"}) {
    for (const char* frame : {"3e", "4e"}) {
      CAPTURE(type);
      CAPTURE(frame);
      auto r = run_text(std::string("protocol: slmp\ntarget: { type: ") + type + ", host: 127.0.0.1, port: 15007 }\nframe: " +
                        frame + R"(
timeout_ms: 300
server: { data: { W: { 0x10: 11 } } }
steps:
  - request: { read: W10 }
    expect: { values: [11] }
  - faults: [ { action: no_response } ]
    request: { read: W10 }
    expect: { status: timeout }
  - request: { write: W11, value: 22 }
  - request: { read: W10, count: 2 }
    expect: { values: [11, 22] }
  - faults: [ { action: wrong_transaction_id } ]
    request: { read: W10 }
    expect: { status: )" + (std::string(frame) == "4e" ? "timeout" : "ok") + R"( }
)");
      INFO(failures(r));
      CHECK(r.passed);
    }
  }
}

TEST_CASE("SLMP requests in a scenario are checked") {
  auto step = [](const std::string& req) {
    return scenario::parse_scenario("protocol: slmp\ntarget: { type: builtin }\nsteps:\n  - request: " + req);
  };
  CHECK_NOTHROW(step("{ raw: \"01 04 00 00 00 00 00 A8 01 00\" }"));
  CHECK_NOTHROW(step("{ command: loopback, data: HELLO }"));
  CHECK_THROWS_WITH_AS(step("{ read: Q1 }"), doctest::Contains("not an SLMP device"), ConfigError);
  CHECK_THROWS_WITH_AS(step("{ read: D0, units: bit }"), doctest::Contains("word device"), ConfigError);
  CHECK_THROWS_WITH_AS(step("{ write: M0, value: 2 }"), doctest::Contains("0..1"), ConfigError);
  CHECK_THROWS_WITH_AS(step("{ write_random: { D0: 1, M0: 1 } }"), doctest::Contains("only"), ConfigError);
  CHECK_THROWS_WITH_AS(scenario::parse_scenario("protocol: slmp\ntarget: { type: builtin }\nserver:\n  faults: [ { action: wrong_function } ]\nsteps: []"),
                       doctest::Contains("does not support"), ConfigError);
}

TEST_CASE("the example server files are valid") {
  for (const char* name : {"server-faults.yaml", "server-fins.yaml", "server-slmp.yaml", "server-enip.yaml"}) {
    CAPTURE(name);
    std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / name);
    std::ostringstream ss;
    ss << in.rdbuf();
    CHECK_NOTHROW(scenario::parse_server_text(ss.str()));
  }
}
