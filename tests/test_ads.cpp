// Beckhoff ADS: the server through the test kit (bytes in, bytes out), and scenarios against the
// built-in server (client and server together). pyads (tools/interop_pyads.py) checks it with
// Beckhoff's own ADS library.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "ads/protocol.hpp"
#include "byte_order.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("ads")) protocol::add_protocol(ads::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

Bytes hex(const std::string& t) { return *parse_hex(t); }

const Bytes kPlc{5, 1, 2, 3, 1, 1}, kHmi{10, 9, 8, 7, 1, 1};

// AMS/TCP and AMS headers around data, from the HMI (port 30000) to the PLC (port 851), or back.
Bytes ams(std::uint16_t command, const Bytes& data, std::uint32_t invoke, bool response = false, std::uint32_t error = 0,
          std::uint16_t plc_port = 851) {
  Bytes out{0, 0};
  put_le32(out, 32 + data.size());
  const Bytes& to = response ? kHmi : kPlc;
  const Bytes& from = response ? kPlc : kHmi;
  out.insert(out.end(), to.begin(), to.end());
  put_le16(out, response ? 30000 : plc_port);
  out.insert(out.end(), from.begin(), from.end());
  put_le16(out, response ? plc_port : 30000);
  put_le16(out, command);
  put_le16(out, response ? 5 : 4);
  put_le32(out, data.size());
  put_le32(out, error);
  put_le32(out, invoke);
  out.insert(out.end(), data.begin(), data.end());
  return out;
}

Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
Bytes le32(std::uint32_t v) {
  Bytes b;
  put_le32(b, v);
  return b;
}
Bytes name(const std::string& n) {
  Bytes b(n.begin(), n.end());
  b.push_back(0);
  return b;
}

const char* kServer = "{ tags: { MAIN.Counter: INT, MAIN.Levels: \"DINT[4]\", GVL.Speed: REAL }, memory: { M: 16, I: 0, Q: 0 } }";

}  // namespace

TEST_CASE("ADS server: symbols by name and handle, index groups") {
  register_protocol();
  testing::ServerKit kit("ads", kServer);
  kit.memory_set("MAIN.Counter", 0, -2);
  kit.memory_set("MAIN.Levels", 2, 70000);
  // value by name (ReadWrite F004h)
  CHECK(kit.exchange(ams(9, cat({le32(0xF004), le32(0), le32(2), le32(13), name("MAIN.Counter")}), 1)) ==
        ams(9, hex("00 00 00 00 02 00 00 00 FE FF"), 1, true));
  // case does not matter; an element of an array
  CHECK(kit.exchange(ams(9, cat({le32(0xF004), le32(0), le32(4), le32(15), name("main.levels[2]")}), 2)) ==
        ams(9, hex("00 00 00 00 04 00 00 00 70 11 01 00"), 2, true));
  // a handle (F003h), write by it (F005h), release it (F006h)
  CHECK(kit.exchange(ams(9, cat({le32(0xF003), le32(0), le32(4), le32(10), name("GVL.Speed")}), 3)) ==
        ams(9, hex("00 00 00 00 04 00 00 00 01 00 00 00"), 3, true));
  CHECK(kit.exchange(ams(3, cat({le32(0xF005), le32(1), le32(4), hex("00 00 C0 3F")}), 4)) == ams(3, hex("00 00 00 00"), 4, true));
  CHECK(kit.memory_get("GVL.Speed", 0) == 1.5);
  CHECK(kit.exchange(ams(2, cat({le32(0xF005), le32(1), le32(4)}), 5)) == ams(2, hex("00 00 00 00 04 00 00 00 00 00 C0 3F"), 5, true));
  CHECK(kit.exchange(ams(3, cat({le32(0xF006), le32(0), le32(4), le32(1)}), 6)) == ams(3, hex("00 00 00 00"), 6, true));
  CHECK(kit.exchange(ams(2, cat({le32(0xF005), le32(1), le32(4)}), 7)) == ams(2, hex("10 07 00 00 00 00 00 00"), 7, true));
  // the symbols' memory (4040h): MAIN.Counter at 0, MAIN.Levels at 4 (aligned), GVL.Speed at 20
  CHECK(kit.exchange(ams(2, cat({le32(0x4040), le32(12), le32(4)}), 8)) == ams(2, hex("00 00 00 00 04 00 00 00 70 11 01 00"), 8, true));
  // %MB and %MX
  CHECK(kit.exchange(ams(3, cat({le32(0x4020), le32(2), le32(2), hex("05 80")}), 9)) == ams(3, hex("00 00 00 00"), 9, true));
  CHECK(kit.exchange(ams(2, cat({le32(0x4021), le32(31), le32(2)}), 10)) == ams(2, hex("00 00 00 00 02 00 00 00 01 00"), 10, true));
  CHECK(kit.exchange(ams(3, cat({le32(0x4021), le32(17), le32(1), hex("01")}), 11)) == ams(3, hex("00 00 00 00"), 11, true));
  CHECK(kit.memory_get("%M", 2) == 7);
  // sum read (F080h): two sub-requests, their results, then their data
  CHECK(kit.exchange(ams(9, cat({le32(0xF080), le32(2), le32(8 + 2 + 2), le32(24), le32(0x4020), le32(2), le32(2), le32(0x4040), le32(0), le32(2)}), 12)) ==
        ams(9, hex("00 00 00 00 0C 00 00 00 00 00 00 00 00 00 00 00 07 80 FE FF"), 12, true));
  // state, control, device info
  CHECK(kit.exchange(ams(4, {}, 13)) == ams(4, hex("00 00 00 00 05 00 00 00"), 13, true));
  CHECK(kit.exchange(ams(5, hex("06 00 00 00 00 00 00 00"), 14)) == ams(5, hex("00 00 00 00"), 14, true));
  CHECK(kit.exchange(ams(4, {}, 15)) == ams(4, hex("00 00 00 00 06 00 00 00"), 15, true));
  CHECK(kit.exchange(ams(1, {}, 16)) ==
        ams(1, hex("00 00 00 00 03 01 B8 0F 50 6C 63 33 30 20 41 70 70 00 00 00 00 00 00 00"), 16, true));
  // errors: the fixed fields stay, zero
  CHECK(kit.exchange(ams(9, cat({le32(0xF004), le32(0), le32(2), le32(5), name("Nope")}), 17)) == ams(9, hex("10 07 00 00 00 00 00 00"), 17, true));
  CHECK(kit.exchange(ams(2, cat({le32(0x1234), le32(0), le32(2)}), 18)) == ams(2, hex("02 07 00 00 00 00 00 00"), 18, true));
  CHECK(kit.exchange(ams(2, cat({le32(0x4020), le32(15), le32(2)}), 19)) == ams(2, hex("03 07 00 00 00 00 00 00"), 19, true));
  CHECK(kit.exchange(ams(6, hex("00 00 00 00"), 20)) == ams(6, hex("01 07 00 00 00 00 00 00"), 20, true));
}

TEST_CASE("ADS server: net id, port and faults") {
  register_protocol();
  testing::ServerKit kit("ads", "{ net_id: 5.1.2.3.1.1, ams_port: 851, tags: { MAIN.Counter: INT } }");
  Bytes read = cat({le32(0xF004), le32(0), le32(2), le32(13), name("MAIN.Counter")});
  CHECK(kit.exchange(ams(9, read, 1, false, 0, 852)) == ams(9, {}, 1, true, 6, 852));
  CHECK(kit.exchange(ams(9, read, 2)) == ams(9, hex("00 00 00 00 02 00 00 00 00 00"), 2, true));
  kit.faults("[ { action: exception, exception_code: 0x706, function: read_write, area: MAIN.Counter } ]");
  CHECK(kit.exchange(ams(9, read, 3)) == ams(9, hex("06 07 00 00 00 00 00 00"), 3, true));
  kit.faults("[ { action: exception, exception_code: 0x7 } ]");
  CHECK(kit.exchange(ams(9, read, 4)) == ams(9, {}, 4, true, 7));
  kit.faults("[ { action: wrong_transaction_id } ]");
  CHECK(kit.exchange(ams(9, read, 5)) == ams(9, hex("00 00 00 00 02 00 00 00 00 00"), 6, true));
  kit.faults("[ { action: wrong_function } ]");
  CHECK(kit.exchange(ams(9, read, 7)) == ams(10, hex("00 00 00 00 02 00 00 00 00 00"), 7, true));
}

TEST_CASE("ADS scenario example") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "ads-builtin.yaml");
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
