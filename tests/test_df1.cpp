// Allen-Bradley DF1: the server through the test kit (bytes in, bytes out), and scenarios against the
// built-in server (client and server together).
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "df1/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("df1")) protocol::add_protocol(df1::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

Bytes hex(const std::string& t) { return *parse_hex(t); }

// DLE STX app (DLE doubled) DLE ETX CRC (low first), or the BCC.
Bytes frame(const Bytes& app, bool use_bcc = false) {
  Bytes out{0x10, 0x02};
  std::uint16_t crc = 0;
  std::uint8_t sum = 0;
  auto add = [&](std::uint8_t b) {
    crc ^= b;
    for (int i = 0; i < 8; ++i) crc = (crc & 1) ? static_cast<std::uint16_t>((crc >> 1) ^ 0xA001) : static_cast<std::uint16_t>(crc >> 1);
  };
  for (auto b : app) {
    out.push_back(b);
    if (b == 0x10) out.push_back(0x10);
    add(b);
    sum = static_cast<std::uint8_t>(sum + b);
  }
  add(0x03);
  out.push_back(0x10);
  out.push_back(0x03);
  if (use_bcc) {
    out.push_back(static_cast<std::uint8_t>(-sum));
  } else {
    out.push_back(static_cast<std::uint8_t>(crc));
    out.push_back(static_cast<std::uint8_t>(crc >> 8));
  }
  return out;
}
Bytes frame(const std::string& app, bool use_bcc = false) { return frame(hex(app), use_bcc); }

// The server's ACK and then its reply.
Bytes acked(const std::string& app, bool use_bcc = false) {
  Bytes out{0x10, 0x06};
  Bytes f = frame(app, use_bcc);
  out.insert(out.end(), f.begin(), f.end());
  return out;
}

}  // namespace

TEST_CASE("DF1: frames of a published implementation (pydf1)") {
  // the DF1 manual's CRC test frame
  CHECK(frame("07 11 41 00 53 B9 00 00 00 00 00 00 00 00 00 00 00 00") ==
        hex("10 02 07 11 41 00 53 B9 00 00 00 00 00 00 00 00 00 00 00 00 10 03 6B 4C"));
  // protected typed logical read, three address fields: N7:254.179, 20 bytes
  CHECK(frame("01 00 0F 00 E4 3A A2 14 07 89 FE B3") == hex("10 02 01 00 0F 00 E4 3A A2 14 07 89 FE B3 10 03 01 79"));
  // a 10h in the data is sent twice
  CHECK(frame("01 00 0F 00 61 51 A1 10 00 00 00") == hex("10 02 01 00 0F 00 61 51 A1 10 10 00 00 00 10 03 D2 61"));
  // write with mask: N7:30/3 on
  CHECK(frame("01 00 0F 00 E4 3A AB 02 07 89 1E 00 08 00 08 00") ==
        hex("10 02 01 00 0F 00 E4 3A AB 02 07 89 1E 00 08 00 08 00 10 03 80 FC"));
}

TEST_CASE("DF1 server: typed logical read and write, the files") {
  register_protocol();
  testing::ServerKit kit("df1");
  kit.memory_set("N7", 0, 100);
  kit.memory_set("N7", 1, -2);
  // read N7:0, 4 bytes
  CHECK(kit.exchange(frame("01 00 0F 00 34 12 A2 04 07 89 00 00")) == acked("00 01 4F 00 34 12 64 00 FE FF"));
  // write N7:5 = 16 (10h: doubled on the wire), 0x1234
  CHECK(kit.exchange(frame("01 00 0F 00 35 12 AA 04 07 89 05 00 10 00 34 12")) == acked("00 01 4F 00 35 12"));
  CHECK(kit.memory_get("N7", 5) == 16);
  CHECK(kit.memory_get("N7", 6) == 0x1234);
  // two address fields
  CHECK(kit.exchange(frame("01 00 0F 00 36 12 A1 02 07 89 05")) == acked("00 01 4F 00 36 12 10 00"));
  CHECK(kit.exchange(frame("01 00 0F 00 37 12 A9 02 07 89 07 2A 00")) == acked("00 01 4F 00 37 12"));
  CHECK(kit.memory_get("N7", 7) == 42);
  // masked write: N7:7 bit 0 on, bit 1 off (mask 0003, data 0001)
  CHECK(kit.exchange(frame("01 00 0F 00 38 12 AB 02 07 89 07 00 03 00 01 00")) == acked("00 01 4F 00 38 12"));
  CHECK(kit.memory_get("N7", 7) == 41);
  // F8:1 = 1.5, T4:2.ACC = 7
  CHECK(kit.exchange(frame("01 00 0F 00 39 12 AA 04 08 8A 01 00 00 00 C0 3F")) == acked("00 01 4F 00 39 12"));
  CHECK(kit.memory_get("F8", 1) == 1.5);
  CHECK(kit.exchange(frame("01 00 0F 00 3A 12 AA 02 04 86 02 02 07 00")) == acked("00 01 4F 00 3A 12"));
  CHECK(kit.memory_get("T4", 8) == 7);
  // an element of 255 and more: FFh and two bytes
  kit.memory_set("N7", 255, 9);
  CHECK(kit.exchange(frame("01 00 0F 00 3B 12 A2 02 07 89 FF FF 00 00")) == acked("00 01 4F 00 3B 12 09 00"));
  // echo
  CHECK(kit.exchange(frame("01 00 06 00 3C 12 00 41 42")) == acked("00 01 46 00 3C 12 41 42"));
  // unprotected read / write: byte addresses in file 9
  CHECK(kit.exchange(frame("01 00 08 00 3D 12 04 00 05 00")) == acked("00 01 48 00 3D 12"));
  CHECK(kit.memory_get("N9", 2) == 5);
  CHECK(kit.exchange(frame("01 00 01 00 3E 12 04 00 02")) == acked("00 01 41 00 3E 12 05 00"));
  // errors
  CHECK(kit.exchange(frame("01 00 0F 00 40 12 A2 02 32 89 00 00")) == acked("00 01 4F F0 40 12 06"));  // no file 50
  CHECK(kit.exchange(frame("01 00 0F 00 41 12 A2 02 07 8A 00 00")) == acked("00 01 4F F0 41 12 06"));  // N7 is not F
  CHECK(kit.exchange(frame("01 00 0F 00 42 12 A2 04 07 89 FF FF 00 00")) == acked("00 01 4F F0 42 12 07"));  // past the end
  CHECK(kit.exchange(frame("01 00 0F 00 43 12 A2 03 07 89 00 00")) == acked("00 01 4F 10 43 12"));  // odd size
  CHECK(kit.exchange(frame("01 00 0F 00 44 12 99 00")) == acked("00 01 4F 10 44 12"));  // no such FNC
  CHECK(kit.exchange(frame("01 00 01 00 45 12 03 00 02")) == acked("00 01 41 10 45 12"));  // odd byte address
  // the link layer: a wrong CRC is NAKed; ENQ repeats the last ACK / NAK; NAK repeats the reply
  Bytes bad = frame("01 00 0F 00 46 12 A2 02 07 89 00 00");
  bad.back() ^= 1;
  CHECK(kit.exchange(bad) == hex("10 15"));
  CHECK(kit.exchange(hex("10 05")) == hex("10 15"));
  CHECK(kit.exchange(frame("01 00 06 00 47 12 00 58")) == acked("00 01 46 00 47 12 58"));
  CHECK(kit.exchange(hex("10 15")) == frame("00 01 46 00 47 12 58"));
  CHECK(kit.exchange(hex("10 06")).empty());
}

TEST_CASE("DF1 server: files, node, BCC and faults") {
  register_protocol();
  testing::ServerKit kit("df1", "{ node: 3, check: bcc, files: { N10: 20, L11: 4 } }");
  CHECK(kit.exchange(frame("01 00 0F 00 01 00 A2 02 0A 89 00 00", true)) == hex("10 06"));
  CHECK(kit.logged(LogKind::Info, "not ours"));
  CHECK(kit.exchange(frame("03 00 0F 00 02 00 AA 04 0B 91 01 00 70 11 01 00", true)) == acked("00 03 4F 00 02 00", true));
  CHECK(kit.memory_get("L11", 1) == 70000);
  CHECK(kit.exchange(frame("03 00 0F 00 03 00 A2 02 07 89 00 00", true)) == acked("00 03 4F F0 03 00 06", true));  // no N7
  CHECK(kit.exchange(frame("03 00 0F 00 04 00 A2 02 0A 89 13 00", true)) == acked("00 03 4F 00 04 00 00 00", true));
  kit.faults("[ { action: exception, exception_code: 0x70, function: logical_write } ]");
  CHECK(kit.exchange(frame("03 00 0F 00 05 00 AA 02 0A 89 00 00 09 00", true)) == acked("00 03 4F 70 05 00", true));
  CHECK(kit.memory_get("N10", 0) == 9);
  kit.faults("[ { action: exception, exception_code: 0x10A } ]");
  CHECK(kit.exchange(frame("03 00 0F 00 06 00 A2 02 0A 89 00 00", true)) == acked("00 03 4F F0 06 00 0A", true));
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(kit.exchange(frame("03 00 0F 00 07 00 A2 02 0A 89 00 00", true)) == acked("00 04 4F 00 07 00 09 00", true));
  kit.faults("[ { action: wrong_function } ]");
  CHECK(kit.exchange(frame("03 00 0F 00 08 00 A2 02 0A 89 00 00", true)) == acked("00 03 50 00 08 00 09 00", true));
  kit.faults("[ { action: wrong_transaction_id } ]");
  CHECK(kit.exchange(frame("03 00 0F 00 09 00 A2 02 0A 89 00 00", true)) == acked("00 03 4F 00 0A 00 09 00", true));
  kit.faults("[ { action: no_response, area: N10, address: 7 } ]");
  CHECK(kit.exchange(frame("03 00 0F 00 0A 00 A2 02 0A 89 07 00", true)) == hex("10 06"));
  CHECK(kit.exchange(frame("03 00 0F 00 0B 00 A2 02 0A 89 08 00", true)) == acked("00 03 4F 00 0B 00 00 00", true));
}

TEST_CASE("DF1 scenario example") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "df1-builtin.yaml");
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
