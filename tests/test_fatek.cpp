// FATEK FBs: the server through the test kit with the manual's examples (appendix 2), and the
// scenario against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "fatek/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("fatek")) protocol::add_protocol(fatek::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

// STX text checksum ETX
Bytes frame(const std::string& text) {
  Bytes out{0x02};
  out.insert(out.end(), text.begin(), text.end());
  unsigned sum = 0;
  for (auto b : out) sum += b;
  char buf[4];
  std::snprintf(buf, sizeof buf, "%02X", sum & 0xFF);
  out.push_back(static_cast<std::uint8_t>(buf[0]));
  out.push_back(static_cast<std::uint8_t>(buf[1]));
  out.push_back(0x03);
  return out;
}

Bytes bytes(const std::string& t) { return Bytes(t.begin(), t.end()); }

}  // namespace

TEST_CASE("FATEK server: the manual's examples") {
  register_protocol();
  testing::ServerKit kit("fatek", "{ station: 1 }");
  // checksums as printed in the manual
  CHECK(frame("0140") == bytes("\x02" "0140C7\x03"));
  CHECK(frame("014406X0050") == bytes("\x02" "014406X00504E\x03"));
  // 46: R12..R14
  kit.memory_set("R", 12, 0x10A5);
  kit.memory_set("R", 13, 0x7FC4);
  kit.memory_set("R", 14, 0x0001);
  CHECK(kit.exchange(bytes("\x02" "014603R0001275\x03")) == frame("014601" "0A57FC40001"));
  // 44: X50..X55 = 0 1 0 1 1 0
  kit.memory_set("X", 51, 1);
  kit.memory_set("X", 53, 1);
  kit.memory_set("X", 54, 1);
  CHECK(kit.exchange(bytes("\x02" "014406X00504E\x03")) == bytes("\x02" "01440010110" "1E\x03"));
  // 45: Y0..Y3 = 1 0 0 1
  CHECK(kit.exchange(bytes("\x02" "014504Y000010010B\x03")) == bytes("\x02" "01450FC\x03"));
  CHECK(kit.memory_get("Y", 0) == 1);
  CHECK(kit.memory_get("Y", 3) == 1);
  // 47: WY8 = AAAA, WY24 = 5555
  CHECK(kit.exchange(bytes("\x02" "014702WY0008AAAA555580\x03")) == bytes("\x02" "01470FE\x03"));
  CHECK(kit.memory_get("Y", 9) == 1);
  CHECK(kit.memory_get("Y", 8) == 0);
  CHECK(kit.memory_get("Y", 24) == 1);
  // 48: R1, Y9, DWM0
  kit.memory_set("R", 1, 0x5C34);
  for (int i = 0; i < 32; ++i) kit.memory_set("M", i, (0x003547BA >> i) & 1);
  CHECK(kit.exchange(frame("014803R00001Y0009DWM0000")) == frame("0148" "0" "5C34" "1" "003547BA"));
  // 49: Y0 = 1, Y1 = 0, WM8 = 5555, DR2 = FF
  CHECK(kit.exchange(frame("014904Y00001Y00010WM00085555DR00002000000FF")) == frame("01490"));
  CHECK(kit.memory_get("R", 2) == 0xFF);
  CHECK(kit.memory_get("R", 3) == 0);
  CHECK(kit.memory_get("M", 8) == 1);
  // 41 RUN, 40 status, 4E loopback (as in the manual)
  CHECK(kit.exchange(bytes("\x02" "01411F9\x03")) == bytes("\x02" "01410F8\x03"));
  CHECK(kit.exchange(frame("0140")) == frame("01400" "010000"));
  CHECK(kit.exchange(bytes("\x02" "014EABCDEFGB8\x03")) == bytes("\x02" "014EABCDEFGB8\x03"));
  // 42 disable X16, 43 reads it back
  CHECK(kit.exchange(bytes("\x02" "01421X001619\x03")) == bytes("\x02" "01420F9\x03"));
  CHECK(kit.exchange(frame("014303X0015")) == frame("01430" "010"));
  // errors: illegal address, format, value; another station; a bad checksum
  CHECK(kit.exchange(frame("014601R99999")) == frame("0146A"));
  CHECK(kit.exchange(frame("014641R00000")) == frame("01464"));
  CHECK(kit.exchange(frame("01410")) == frame("01410"));
  CHECK(kit.exchange(frame("01412")) == frame("01412"));
  CHECK(kit.exchange(frame("024601R00000")).empty());
  CHECK(kit.exchange(bytes("\x02" "014601R0000000\x03")).empty());
  // faults
  kit.faults("[ { action: exception, exception_code: 9, function: read_registers, area: R, address: 12 } ]");
  CHECK(kit.exchange(frame("014601R00012")) == frame("01469"));
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(kit.exchange(frame("014601R00012")) == frame("02460" "10A5"));
}

TEST_CASE("FATEK scenario example") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "fatek-builtin.yaml");
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
