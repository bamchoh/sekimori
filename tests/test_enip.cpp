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

enip::Controller controller() {
  enip::Controller c;
  c.add_udt("", {});
  REQUIRE(c.add_tag("Speed", "REAL") == "");
  REQUIRE(c.add_tag("Counts", "DINT[10]") == "");
  REQUIRE(c.add_tag("Program:Main.Step", "INT") == "");
  return c;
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
  auto c = controller();
  protocol::Memory m(c.areas());
  auto run = [&](const std::string& hex) {
    auto req = enip::parse_mr_request(*parse_hex(hex));
    REQUIRE(req);
    return enip::process(m, c, *req, 504);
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
  r = enip::process(m, c, *req, 2 + 16);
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
  auto q = enip::fault_request(m, c, enip::MrRequest{0x52, {0x20, 0x06, 0x24, 0x01}, us});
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
server: { tags: { Level: LREAL, Flags: "BOOL[64]" }, data: { Level: -2.25 } }
steps:
  - request: { read: Level }
    expect: { values: [-2.25] }
  - request: { write: "Flags[1]", type: DWORD, values: [6] }
  - request: { read: Flags, count: 2 }
    expect: { values: [0, 6] }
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
  CHECK_NOTHROW(sc("server: { tags: { A: STRING } }\nsteps: []"));
  CHECK_THROWS_WITH_AS(sc("server: { tags: { A: Motor } }\nsteps: []"), doctest::Contains("unknown type"), ConfigError);
  CHECK_THROWS_WITH_AS(sc("server: { types: { M: { A: \"BOOL[8]\" } } }\nsteps: []"), doctest::Contains("BOOL arrays"), ConfigError);
  CHECK_THROWS_WITH_AS(sc("server: { identity: { revision: x } }\nsteps: []"), doctest::Contains("major.minor"), ConfigError);
  CHECK_THROWS_WITH_AS(sc("server: { tags: { A: \"INT[0]\" } }\nsteps: []"), doctest::Contains("not a tag type"), ConfigError);
  CHECK_THROWS_WITH_AS(sc("steps:\n  - request: { read: \"A[x]\" }"), doctest::Contains("not a tag name"), ConfigError);
  CHECK_THROWS_WITH_AS(sc("steps:\n  - request: { write: A, type: SINT, value: 300 }"), doctest::Contains("does not fit"), ConfigError);
  CHECK_THROWS_WITH_AS(scenario::parse_scenario("protocol: enip\ntarget: { type: udp, host: 127.0.0.1, port: 1 }\nsteps: []"),
                       doctest::Contains("does not run over udp"), ConfigError);
}

namespace {
enip::Controller logix() {
  enip::Controller c;
  c.add_udt("", {});
  REQUIRE(c.add_udt("Motor", {{"Speed", "REAL"}, {"Run", "BOOL"}, {"Fault", "BOOL"}, {"Count", "INT"}, {"Name", "STRING"}}) == "");
  REQUIRE(c.add_udt("Line", {{"Id", "DINT"}, {"Motors", "Motor[2]"}}) == "");
  REQUIRE(c.add_tag("M1", "Motor") == "");
  REQUIRE(c.add_tag("Ms", "Motor[3]") == "");
  REQUIRE(c.add_tag("L", "Line") == "");
  REQUIRE(c.add_tag("Msg", "STRING") == "");
  REQUIRE(c.add_tag("Bits", "BOOL[40]") == "");
  REQUIRE(c.add_tag("N", "DINT") == "");
  return c;
}
std::string hexpath(const std::string& tag) { return to_hex(enip::symbolic_path(tag)); }
enip::MrRequest req(std::uint8_t service, const std::string& tag, const std::string& data) {
  return enip::MrRequest{service, enip::symbolic_path(tag), *parse_hex(data)};
}
}  // namespace

TEST_CASE("Logix structures: layout, areas and the template") {
  auto c = logix();
  const auto& motor = c.udts[static_cast<std::size_t>(c.find_udt("Motor"))];
  // Speed REAL @0, host SINT @4 (Run bit 0, Fault bit 1), Count INT @6, Name STRING @8 (88): 96 bytes
  CHECK(motor.size == 96);
  REQUIRE(motor.members.size() == 6);
  CHECK(motor.members[1].hidden);
  CHECK(motor.members[2].bit == 0);
  CHECK(motor.members[3].bit == 1);
  CHECK(motor.members[4].offset == 6);
  CHECK(motor.members[5].offset == 8);
  const auto& str = c.udts[0];
  CHECK(str.size == 88);
  CHECK(str.handle == enip::kStringHandle);
  auto areas = c.areas();
  std::vector<std::string> names;
  for (const auto& a : areas) names.push_back(a.name);
  CHECK(names[0] == "M1.Speed");
  CHECK(names[4] == "M1.Name.LEN");
  CHECK(names[5] == "M1.Name.DATA");
  CHECK(areas[5].size == 82);
  CHECK(areas[6].name == "Ms.Speed");
  CHECK(areas[6].size == 3);
  CHECK(areas[11].size == 3 * 82);
  CHECK(std::find(names.begin(), names.end(), "L.Motors.Name.DATA") != names.end());
  CHECK(std::find(names.begin(), names.end(), "Bits") != names.end());
  // the template begins with the member info: Speed REAL @0
  CHECK(to_hex(Bytes(motor.template_data.begin(), motor.template_data.begin() + 8)) == "00 00 CA 00 00 00 00 00");
}

TEST_CASE("Logix structures: read and write over CIP") {
  auto c = logix();
  protocol::Memory m(c.areas());
  auto run = [&](const enip::MrRequest& r) { return enip::process(m, c, r, 504); };
  {
    std::lock_guard lock(m.mutex());
    m.set_real(static_cast<std::size_t>(m.find("Ms.Speed")), 1, 2.5);
    m.set(static_cast<std::size_t>(m.find("Ms.Fault")), 1, 1);
    m.set(static_cast<std::size_t>(m.find("Ms.Count")), 1, -2);
  }
  // a member of an element
  auto r = run(req(0x4C, "Ms[1].Speed", "01 00"));
  CHECK(r.general == 0);
  CHECK(to_hex(r.data) == "CA 00 00 00 20 40");
  // a whole element: 0x02A0, the handle, 96 bytes
  r = run(req(0x4C, "Ms[1]", "01 00"));
  REQUIRE(r.general == 0);
  REQUIRE(r.data.size() == 4 + 96);
  CHECK(r.data[0] == 0xA0);
  CHECK(r.data[4 + 4] == 0x02);  // Fault is bit 1 of the host
  CHECK(r.data[4 + 6] == 0xFE);   // Count -2
  // write the whole element back with another name and read the member
  Bytes w = {r.data[0], r.data[1], r.data[2], r.data[3], 0x01, 0x00};
  Bytes value(r.data.begin() + 4, r.data.end());
  value[4] = 0x01;            // Run on, Fault off
  value[8] = 3;               // Name.LEN
  value[12] = 'a', value[13] = 'b', value[14] = 'c';
  w.insert(w.end(), value.begin(), value.end());
  CHECK(run(enip::MrRequest{0x4D, enip::symbolic_path("Ms[2]"), w}).general == 0);
  r = run(req(0x4C, "Ms[2].Name", "01 00"));
  REQUIRE(r.data.size() == 4 + 88);
  CHECK(to_hex(Bytes(r.data.begin(), r.data.begin() + 4)) == "A0 02 CE 0F");
  CHECK(std::string(r.data.begin() + 8, r.data.begin() + 11) == "abc");
  {
    std::lock_guard lock(m.mutex());
    CHECK(m.get(static_cast<std::size_t>(m.find("Ms.Run")), 2) == 1);
    CHECK(m.get(static_cast<std::size_t>(m.find("Ms.Fault")), 2) == 0);
    CHECK(m.get(static_cast<std::size_t>(m.find("Ms.Name.DATA")), 2 * 82 + 1) == 'b');
  }
  // a wrong structure handle, a member that is not there, past the end
  w[2] ^= 1;
  CHECK(run(enip::MrRequest{0x4D, enip::symbolic_path("Ms[2]"), w}).extended == std::vector<std::uint16_t>{enip::status::ext_type});
  CHECK(run(req(0x4C, "Ms[1].Nope", "01 00")).general == enip::status::path_unknown);
  CHECK(run(req(0x4C, "Ms[3]", "01 00")).extended == std::vector<std::uint16_t>{enip::status::ext_range});
  // nested: L.Motors[1].Count
  CHECK(run(req(0x4D, "L.Motors[1].Count", "C3 00 01 00 07 00")).general == 0);
  r = run(req(0x4C, "L.Motors[1].Count", "01 00"));
  CHECK(to_hex(r.data) == "C3 00 07 00");
  // fragmented read of 3 structures in 120-byte pieces
  std::size_t offset = 0;
  Bytes all;
  for (int i = 0; i < 10; ++i) {
    char data[32];
    std::snprintf(data, sizeof data, "03 00 %02X %02X 00 00", static_cast<unsigned>(offset & 0xFF), static_cast<unsigned>(offset >> 8));
    auto fr = enip::process(m, c, req(0x52, "Ms", data), 4 + 120);
    all.insert(all.end(), fr.data.begin() + 4, fr.data.end());
    offset += fr.data.size() - 4;
    if (fr.general == 0) break;
    CHECK(fr.general == enip::status::partial);
  }
  CHECK(all.size() == 3 * 96);
  CHECK(all[96 + 6] == 0xFE);
}

TEST_CASE("Logix BOOL arrays, bits and the symbol list") {
  auto c = logix();
  protocol::Memory m(c.areas());
  auto run = [&](const enip::MrRequest& r) { return enip::process(m, c, r, 504); };
  // BOOL[40] is 64 bits: two DWORDs
  CHECK(run(req(0x4D, "Bits[1]", "D3 00 01 00 05 00 00 00")).general == 0);
  auto r = run(req(0x4C, "Bits", "02 00"));
  CHECK(to_hex(r.data) == "D3 00 00 00 00 00 05 00 00 00");
  {
    std::lock_guard lock(m.mutex());
    CHECK(m.get(static_cast<std::size_t>(m.find("Bits")), 32) == 1);
    CHECK(m.get(static_cast<std::size_t>(m.find("Bits")), 34) == 1);
  }
  // Read Modify Write: set bit 3 and clear bit 0 of N, then of Bits[1]
  CHECK(run(req(0x4D, "N", "C4 00 01 00 01 00 00 00")).general == 0);
  CHECK(run(req(0x4E, "N", "04 00 08 00 00 00 FE FF FF FF")).general == 0);
  CHECK(to_hex(run(req(0x4C, "N", "01 00")).data) == "C4 00 08 00 00 00");
  CHECK(run(req(0x4E, "Bits[1]", "04 00 00 01 00 00 FF FF FF FF")).general == 0);
  CHECK(to_hex(run(req(0x4C, "Bits[1]", "01 00")).data) == "D3 00 05 01 00 00");
  CHECK(run(req(0x4E, "N", "02 00 08 00 FF FF")).extended == std::vector<std::uint16_t>{enip::status::ext_type});
  // the symbol list: a structure tag's type is 0x8000 | its template instance
  r = run(enip::MrRequest{0x55, *parse_hex("20 6B 24 00"), *parse_hex("02 00 02 00 07 00")});
  REQUIRE(r.general == 0);
  CHECK(to_hex(Bytes(r.data.begin(), r.data.begin() + 8)) == "01 00 00 00 01 81 60 00");  // M1: Motor (0x101), 96 bytes
  // the template object: attributes, then the template
  r = run(enip::MrRequest{0x03, *parse_hex("20 6C 25 00 01 01"), *parse_hex("04 00 04 00 05 00 02 00 01 00")});
  REQUIRE(r.general == 0);
  CHECK(to_hex(Bytes(r.data.begin(), r.data.begin() + 2)) == "04 00");
  const auto& motor = c.udts[1];
  r = run(enip::MrRequest{0x4C, *parse_hex("20 6C 25 00 01 01"), *parse_hex("00 00 00 00 00 01")});
  CHECK(r.data == motor.template_data);
  // by symbol instance, then a member
  r = run(enip::MrRequest{0x4C, *parse_hex("20 6B 25 00 02 00 28 01 91 05 43 6F 75 6E 74 00"), *parse_hex("01 00")});
  CHECK(r.general == 0);
  CHECK(r.data.at(0) == 0xC3);
}

TEST_CASE("EtherNet/IP structures and strings from a scenario") {
  auto r = run_text(R"(
protocol: enip
target: { type: builtin }
timeout_ms: 300
server:
  types: { Motor: { Speed: REAL, Run: BOOL, Name: STRING } }
  tags: { M: Motor, Msg: STRING, N: DINT }
  identity: { product_name: "1769-L33ER/B LOGIX5333ER", revision: "33.11", product_code: 0x0059 }
steps:
  - request: { write: Msg, type: STRING, value: hello }
  - request: { read: Msg }
    expect: { values: [hello] }
  - request: { write: M.Name, type: STRING, value: pump }
  - request: { read: M.Name }
    expect: { values: [pump] }
  - request: { write: M.Speed, type: REAL, value: 1.5 }
  - request: { read: M.Speed }
    expect: { values: [1.5] }
  - request: { write_bit: N, bit: 4, value: 1 }
  - request: { read: N }
    expect: { values: [16] }
  - faults: [ { action: exception, area: M.Speed, exception_code: 5 } ]
    request: { read: M.Speed }
    expect: { exception: 5 }
)");
  INFO(failures(r));
  CHECK(r.passed);
}
