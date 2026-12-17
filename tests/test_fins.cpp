#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "fins/fins.hpp"
#include "scenario/scenario.hpp"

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

TEST_CASE("FINS addresses") {
  auto a = fins::parse_address("DM100");
  REQUIRE(a);
  CHECK(fins::format_address(*a) == "DM100");
  CHECK(to_hex(*fins::encode_address(*a)) == "82 00 64 00");
  a = fins::parse_address("cio 10.03");
  REQUIRE(a);
  CHECK(a->is_bit);
  CHECK(fins::format_address(*a) == "CIO10.03");
  CHECK(to_hex(*fins::encode_address(*a)) == "30 00 0A 03");
  a = fins::parse_address("C5");
  REQUIRE(a);
  CHECK(to_hex(*fins::encode_address(*a)) == "89 80 05 00");
  CHECK(fins::format_address(*fins::decode_address(0x89, 0x8005, 0)) == "CNT5");
  CHECK(fins::format_address(*fins::parse_address("E0_7")) == "E0_7");
  CHECK_FALSE(fins::parse_address("DM"));
  CHECK_FALSE(fins::parse_address("XX1"));
  CHECK_FALSE(fins::parse_address("CIO1.16"));
  CHECK_FALSE(fins::parse_address("TIM40000"));
  CHECK_FALSE(fins::encode_address(*fins::parse_address("TIM1.01")));
  CHECK_FALSE(fins::decode_address(0x55, 0, 0));
}

TEST_CASE("FINS commands answered from memory") {
  protocol::Memory m(fins::memory_areas());
  Bytes data;
  // memory_write DM10 = 0x1234, 0xABCD; memory_read it back
  CHECK(fins::process(m, fins::cmd::memory_write, *parse_hex("82 00 0A 00 00 02 12 34 AB CD"), data) == 0);
  data.clear();
  CHECK(fins::process(m, fins::cmd::memory_read, *parse_hex("82 00 0A 00 00 02"), data) == 0);
  CHECK(to_hex(data) == "12 34 AB CD");
  // bits of DM10 from bit 2: 0x1234 = ...0100 -> bit2=1, bit3=0
  data.clear();
  CHECK(fins::process(m, fins::cmd::memory_read, *parse_hex("02 00 0A 02 00 02"), data) == 0);
  CHECK(to_hex(data) == "01 00");
  // errors
  data.clear();
  CHECK(fins::process(m, fins::cmd::memory_read, *parse_hex("82 00 0A 00 00"), data) == fins::end::too_short);
  CHECK(fins::process(m, fins::cmd::memory_read, *parse_hex("55 00 0A 00 00 01"), data) == fins::end::no_area);
  CHECK(fins::process(m, fins::cmd::memory_read, *parse_hex("82 FF FF 00 00 02"), data) == fins::end::address_exceeds);
  CHECK(fins::process(m, fins::cmd::memory_write, *parse_hex("82 00 0A 00 00 02 12 34"), data) == fins::end::count_mismatch);
  CHECK(fins::process(m, 0x2301, {}, data) == fins::end::undefined_command);
  // fault request: a bit read from CIO 3.15 of 2 bits touches words 3 and 4
  auto q = fins::fault_request(fins::cmd::memory_read, *parse_hex("30 00 03 0F 00 02"), 1);
  CHECK(q.area == "CIO");
  CHECK(q.address == 3u);
  CHECK(q.count == 2u);
}

TEST_CASE("FINS/TCP framing") {
  fins::tcp::Framer f;
  std::vector<fins::tcp::Packet> out;
  std::string error;
  Bytes a = fins::tcp::wrap(fins::tcp::frame, {1, 2, 3});
  Bytes b = fins::tcp::wrap(fins::tcp::node_request, {0, 0, 0, 0});
  Bytes both = a;
  both.insert(both.end(), b.begin(), b.end());
  CHECK(f.feed(Bytes(both.begin(), both.begin() + 5), out, error));
  CHECK(out.empty());
  CHECK(f.feed(Bytes(both.begin() + 5, both.end()), out, error));
  REQUIRE(out.size() == 2);
  CHECK(out[0].payload == Bytes{1, 2, 3});
  CHECK(out[1].command == fins::tcp::node_request);
  CHECK_FALSE(f.feed(*parse_hex("46 49 4E 58 00 00 00 08"), out, error));
}

TEST_CASE("the FINS example passes") {
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "fins-builtin.yaml");
  std::ostringstream ss;
  ss << in.rdbuf();
  auto r = run_text(ss.str());
  INFO(failures(r));
  CHECK(r.passed);
}

TEST_CASE("FINS over UDP and TCP with real sockets") {
  for (const char* type : {"udp", "tcp"}) {
    CAPTURE(type);
    auto r = run_text(std::string(R"(
protocol: fins
target: { type: )") + type + R"(, host: 127.0.0.1, port: 19600 }
timeout_ms: 300
server: { node: 5, data: { HR: { 1: 11 } } }
steps:
  - request: { read: HR1 }
    expect: { values: [11] }
  - faults: [ { action: no_response } ]
    request: { read: HR1 }
    expect: { status: timeout }
  - request: { write: HR2, value: 22 }
  - request: { read: HR1, count: 2 }
    expect: { values: [11, 22] }
  - faults: [ { action: bad_checksum } ]
    request: { read: HR1 }
    expect: { status: error }
)");
    INFO(failures(r));
    CHECK(r.passed);
  }
}

TEST_CASE("a FINS server answers only its node") {
  auto r = run_text(R"(
protocol: fins
target: { type: udp, host: 127.0.0.1, port: 19601 }
node: 3
timeout_ms: 200
server: { node: 4 }
steps:
  - request: { read: DM0 }
    expect: { status: timeout }
)");
  INFO(failures(r));
  CHECK(r.passed);
}

TEST_CASE("FINS requests in a scenario are checked") {
  auto step = [](const std::string& req) {
    return scenario::parse_scenario("protocol: fins\ntarget: { type: builtin }\nsteps:\n  - request: " + req);
  };
  CHECK_NOTHROW(step("{ raw: \"01 01 82 00 00 00 01\" }"));
  CHECK_THROWS_WITH_AS(step("{ read: ZZ1 }"), doctest::Contains("not a FINS address"), ConfigError);
  CHECK_THROWS_WITH_AS(step("{ write: DM1 }"), doctest::Contains("value"), ConfigError);
  CHECK_THROWS_WITH_AS(step("{ write: CIO1.00, value: 2 }"), doctest::Contains("0..1"), ConfigError);
  CHECK_THROWS_WITH_AS(step("{ read: TIM1.01 }"), doctest::Contains("no bit access"), ConfigError);
  CHECK_THROWS_WITH_AS(step("{ command: nope }"), doctest::Contains("unknown command"), ConfigError);
  CHECK_THROWS_WITH_AS(scenario::parse_scenario("protocol: fins\ntarget: { type: serial, port: COM1 }\nsteps: []"),
                       doctest::Contains("does not run over serial"), ConfigError);
}
