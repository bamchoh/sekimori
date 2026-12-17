#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "enip/cip.hpp"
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

protocol::Memory tags() {
  using protocol::ValueType;
  return protocol::Memory({{"Speed", ValueType::Real, 1}, {"Counts", ValueType::DInt, 10}, {"Program:Main.Step", ValueType::Int, 1}});
}

}  // namespace

TEST_CASE("CIP paths") {
  CHECK(to_hex(enip::symbolic_path("Speed")) == "91 05 53 70 65 65 64 00");
  CHECK(to_hex(enip::symbolic_path("Counts[3]")) == "91 06 43 6F 75 6E 74 73 28 03");
  CHECK(to_hex(enip::symbolic_path("A[300]")) == "91 01 41 00 29 00 2C 01");
  auto p = enip::parse_path(enip::symbolic_path("Program:Main.Step[2]"));
  REQUIRE(p);
  CHECK(p->tag == "Program:Main.Step");
  CHECK(p->elements == std::vector<std::uint32_t>{2});
  p = enip::parse_path(enip::logical_path(0x6B, 0x123, 1));
  REQUIRE(p);
  CHECK(p->class_id == 0x6Bu);
  CHECK(p->instance == 0x123u);
  CHECK(p->attribute == 1u);
  CHECK_FALSE(enip::parse_path(*parse_hex("91 09 41")));
  CHECK_FALSE(enip::parse_path(*parse_hex("77 00")));
}

TEST_CASE("CIP tag services from memory") {
  auto m = tags();
  enip::Identity id;
  auto run = [&](const std::string& hex) {
    auto req = enip::parse_mr_request(*parse_hex(hex));
    REQUIRE(req);
    return enip::process(m, id, *req, 504);
  };
  // Write Tag Counts[2] = 7, 8 (DINT), then Read Tag 2 elements from Counts[2]
  auto r = run("4D 05 91 06 43 6F 75 6E 74 73 28 02 C4 00 02 00 07 00 00 00 08 00 00 00");
  CHECK(r.general == 0);
  r = run("4C 05 91 06 43 6F 75 6E 74 73 28 02 02 00");
  CHECK(r.service == 0xCC);
  CHECK(to_hex(r.data) == "C4 00 07 00 00 00 08 00 00 00");
  // errors
  CHECK(run("4C 02 91 01 5A 00 01 00").general == enip::status::path_unknown);
  r = run("4C 05 91 06 43 6F 75 6E 74 73 28 09 02 00");
  CHECK(r.general == 0xFF);
  CHECK(r.extended == std::vector<std::uint16_t>{0x2105});
  r = run("4D 04 91 05 53 70 65 65 64 00 C4 00 01 00 01 00 00 00");
  CHECK(r.extended == std::vector<std::uint16_t>{0x2107});
  CHECK(run("4D 05 91 06 43 6F 75 6E 74 73 28 02 C4 00 02 00 07 00").general == enip::status::not_enough_data);
  // Read Tag Fragmented with a small reply: partial, then the rest from the offset
  auto req = enip::parse_mr_request(*parse_hex("52 04 91 06 43 6F 75 6E 74 73 0A 00 00 00 00 00"));
  r = enip::process(m, id, *req, 2 + 16);
  CHECK(r.general == enip::status::partial);
  CHECK(r.data.size() == 2 + 16);
  // the symbol list
  r = run("55 02 20 6B 24 00 02 00 01 00 02 00");
  CHECK(r.general == 0);
  CHECK(r.data.size() == 3 * (4 + 2 + 2) + 5 + 6 + 12);  // "Program:Main.Step" is listed as "Program:Main"
  // the symbol list of the program "Program:Main" (symbolic segment, then class 0x6B)
  r = run("55 09 91 0C 50 72 6F 67 72 61 6D 3A 4D 61 69 6E 20 6B 24 00 01 00 01 00");
  CHECK(r.general == 0);
  CHECK(r.data.size() == 4 + 2 + 4);  // "Step"
  CHECK(run("55 09 91 0C 50 72 6F 67 72 61 6D 3A 4D 61 69 4E 20 6B 24 00 01 00 01 00").general ==
        enip::status::path_unknown);
  // identity
  r = run("01 02 20 01 24 01");
  CHECK(r.general == 0);
  CHECK(r.data.at(0) == 1);
  // Multiple Service Packet: a good read and a bad one
  r = run("0A 02 20 02 24 01 02 00 06 00 14 00 4C 05 91 06 43 6F 75 6E 74 73 28 02 01 00 4C 02 91 01 5A 00 01 00");
  CHECK(r.general == enip::status::embedded_failure);
  // fault request through an Unconnected Send
  auto inner = *parse_hex("4C 05 91 06 43 6F 75 6E 74 73 28 02 02 00");
  Bytes us = {0x0A, 0x05, static_cast<std::uint8_t>(inner.size()), 0x00};
  us.insert(us.end(), inner.begin(), inner.end());
  us.insert(us.end(), {0x01, 0x00, 0x01, 0x00});
  auto q = enip::fault_request(m, enip::MrRequest{0x52, {0x20, 0x06, 0x24, 0x01}, us});
  CHECK(q.function == 0x4Cu);
  CHECK(q.area == "Counts");
  CHECK(q.address == 2u);
  CHECK(q.count == 2u);
}

TEST_CASE("the EtherNet/IP example passes") {
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "enip-builtin.yaml");
  std::ostringstream ss;
  ss << in.rdbuf();
  auto r = run_text(ss.str());
  INFO(failures(r));
  CHECK(r.passed);
}

TEST_CASE("EtherNet/IP over TCP: unconnected, through a slot, and connected") {
  for (const char* keys : {"", "slot: 0\n", "connected: true\n", "connected: true\nslot: 2\n"}) {
    CAPTURE(keys);
    auto r = run_text(std::string("protocol: enip\ntarget: { type: tcp, host: 127.0.0.1, port: 14818 }\n") + keys + R"(
timeout_ms: 300
server: { tags: { Level: LREAL, Flags: "BOOL[4]" }, data: { Level: -2.25 } }
steps:
  - request: { read: Level }
    expect: { values: [-2.25] }
  - request: { write: "Flags[1]", type: BOOL, values: [1, 1] }
  - request: { read: Flags, count: 4 }
    expect: { values: [0, 1, 1, 0] }
  - faults: [ { action: no_response } ]
    request: { read: Level }
    expect: { status: timeout }
  - faults: [ { action: wrong_transaction_id } ]
    request: { read: Level }
    expect: { status: timeout }
  - request: { read: Level }
    expect: { values: [-2.25] }
  - faults: [ { action: bad_checksum } ]
    request: { read: Level }
    expect: { status: error }
)");
    INFO(failures(r));
    CHECK(r.passed);
  }
}

TEST_CASE("EtherNet/IP config is checked") {
  auto sc = [](const std::string& body) { return scenario::parse_scenario("protocol: enip\ntarget: { type: builtin }\n" + body); };
  CHECK_NOTHROW(sc("server: { tags: { A: \"INT[3]\" } }\nsteps:\n  - request: { write: \"A[1]\", type: INT, value: -5 }"));
  CHECK_THROWS_WITH_AS(sc("server: { tags: { A: STRING } }\nsteps: []"), doctest::Contains("unknown type"), ConfigError);
  CHECK_THROWS_WITH_AS(sc("server: { tags: { A: \"INT[0]\" } }\nsteps: []"), doctest::Contains("array size"), ConfigError);
  CHECK_THROWS_WITH_AS(sc("steps:\n  - request: { read: \"A[x]\" }"), doctest::Contains("not a tag name"), ConfigError);
  CHECK_THROWS_WITH_AS(sc("steps:\n  - request: { write: A, type: SINT, value: 300 }"), doctest::Contains("does not fit"), ConfigError);
  CHECK_THROWS_WITH_AS(scenario::parse_scenario("protocol: enip\ntarget: { type: udp, host: 127.0.0.1, port: 1 }\nsteps: []"),
                       doctest::Contains("does not run over udp"), ConfigError);
}
