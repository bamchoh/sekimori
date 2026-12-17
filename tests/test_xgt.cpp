// LS ELECTRIC XGT (FEnet): the server through the test kit (bytes in, bytes out), the variable
// names, and the scenario against the built-in server (client and server together).
#include <doctest/doctest.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "byte_order.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"
#include "xgt/device.hpp"
#include "xgt/protocol.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("ls-xgt")) protocol::add_protocol(xgt::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

Bytes hex(const std::string& t) { return *parse_hex(t); }

// A frame around an instruction: from the client (33h), or the server's answer (11h, XGK RUN).
Bytes frame(const Bytes& ins, std::uint16_t invoke, bool answer = false) {
  Bytes out(10, 0);
  std::memcpy(out.data(), "LSIS-XGT", 8);
  put_le16(out, answer ? 0x0101 : 0);
  out.push_back(answer ? 0xA0 : 0);
  out.push_back(answer ? 0x11 : 0x33);
  put_le16(out, invoke);
  put_le16(out, static_cast<std::uint16_t>(ins.size()));
  out.push_back(0);
  unsigned sum = 0;
  for (auto b : out) sum += b;
  out.push_back(static_cast<std::uint8_t>(sum));
  out.insert(out.end(), ins.begin(), ins.end());
  return out;
}

}  // namespace

TEST_CASE("XGT variable names") {
  xgt::Variable v;
  CHECK(xgt::parse_variable("%MW100", false, v) == xgt::NameError::None);
  CHECK(xgt::word_of(v) == 100);
  CHECK(xgt::parse_variable("%MX1615", false, v) == xgt::NameError::None);
  CHECK(v.index == 1615);
  CHECK(xgt::parse_variable("%MX100F", true, v) == xgt::NameError::None);
  CHECK(v.index == 1615);
  CHECK(xgt::format_variable(v, true) == "%MX100F");
  CHECK(xgt::parse_variable("%DD50", false, v) == xgt::NameError::None);
  CHECK(xgt::word_of(v) == 100);
  CHECK(xgt::parse_variable("%YW0", false, v) == xgt::NameError::Device);
  CHECK(xgt::parse_variable("%MQ0", false, v) == xgt::NameError::Size);
  CHECK(xgt::parse_variable("%ZW256", false, v) == xgt::NameError::Range);
  CHECK(xgt::parse_variable("MW0", false, v) == xgt::NameError::Format);
}

TEST_CASE("XGT server: individual and continuous access") {
  register_protocol();
  testing::ServerKit kit("ls-xgt");
  kit.memory_set("D", 0, 100);
  kit.memory_set("D", 1, 0x1234);
  // individual read of two words
  CHECK(kit.exchange(frame(hex("54 00 02 00 00 00 02 00 05 00 25 44 57 30 30 06 00 25 44 57 30 30 31"), 1)) ==
        frame(hex("55 00 02 00 00 00 00 00 02 00 02 00 64 00 02 00 34 12"), 1, true));
  // a byte and a bit
  CHECK(kit.exchange(frame(hex("54 00 01 00 00 00 01 00 04 00 25 44 42 33"), 2)) == frame(hex("55 00 01 00 00 00 00 00 01 00 01 00 12"), 2, true));
  CHECK(kit.exchange(frame(hex("54 00 00 00 00 00 01 00 05 00 25 44 58 31 36"), 3)) == frame(hex("55 00 00 00 00 00 00 00 01 00 01 00 00"), 3, true));
  // individual write of a double word, then continuous read of its bytes
  CHECK(kit.exchange(frame(hex("58 00 03 00 00 00 01 00 05 00 25 44 44 31 30 04 00 70 11 01 00"), 4)) ==
        frame(hex("59 00 03 00 00 00 00 00 01 00"), 4, true));
  CHECK(kit.memory_get("D", 20) == 0x1170);
  CHECK(kit.memory_get("D", 21) == 1);
  CHECK(kit.exchange(frame(hex("54 00 14 00 00 00 01 00 05 00 25 44 42 34 30 04 00"), 5)) ==
        frame(hex("55 00 14 00 00 00 00 00 01 00 04 00 70 11 01 00"), 5, true));
  // continuous write
  CHECK(kit.exchange(frame(hex("58 00 14 00 00 00 01 00 05 00 25 4D 42 31 30 02 00 AA BB"), 6)) ==
        frame(hex("59 00 14 00 00 00 00 00 01 00"), 6, true));
  CHECK(kit.memory_get("M", 5) == 0xBBAA);
  // errors: device, size letter, range, continuous over a word name, too many blocks, command
  CHECK(kit.exchange(frame(hex("54 00 02 00 00 00 01 00 05 00 25 59 57 30 30"), 7)) == frame(hex("55 00 02 00 00 00 FF FF 03 00"), 7, true));
  CHECK(kit.exchange(frame(hex("54 00 02 00 00 00 01 00 05 00 25 44 44 30 30"), 8)) == frame(hex("55 00 02 00 00 00 FF FF 02 00"), 8, true));
  CHECK(kit.exchange(frame(hex("54 00 02 00 00 00 01 00 06 00 25 5A 57 32 35 36"), 9)) == frame(hex("55 00 02 00 00 00 FF FF 04 00"), 9, true));
  CHECK(kit.exchange(frame(hex("54 00 14 00 00 00 01 00 05 00 25 44 57 30 30 02 00"), 10)) == frame(hex("55 00 14 00 00 00 FF FF 02 00"), 10, true));
  CHECK(kit.exchange(frame(hex("54 00 02 00 00 00 11 00"), 11)) == frame(hex("55 00 02 00 00 00 FF FF 01 00"), 11, true));
  CHECK(kit.exchange(frame(hex("60 00 02 00 00 00"), 12)) == frame(hex("61 00 02 00 00 00 FF FF 77 00"), 12, true));
  // a wrong BCC
  Bytes bad = frame(hex("54 00 02 00 00 00 01 00 05 00 25 44 57 30 30"), 13);
  bad[19] ^= 0xFF;
  CHECK(kit.exchange(bad) == frame(hex("55 00 02 00 00 00 FF FF 76 00"), 13, true));
}

TEST_CASE("XGT server: status and faults") {
  register_protocol();
  testing::ServerKit kit("ls-xgt");
  Bytes st = kit.exchange(frame(hex("B0 00 00 00 00 00"), 1));
  REQUIRE(st.size() == 20 + 10 + 24);
  CHECK(get_le16(st, 20) == 0xB1);
  CHECK(get_le16(st, 28) == 24);
  const Bytes read = frame(hex("54 00 02 00 00 00 01 00 05 00 25 44 57 31 30"), 2);
  kit.faults("[ { action: exception, exception_code: 0x1201, function: read, area: D, address: 10 } ]");
  CHECK(kit.exchange(read) == frame(hex("55 00 02 00 00 00 FF FF 01 12"), 2, true));
  kit.faults("[ { action: wrong_transaction_id } ]");
  CHECK(kit.exchange(read) == frame(hex("55 00 02 00 00 00 00 00 01 00 02 00 00 00"), 3, true));
  kit.faults("[ { action: wrong_function } ]");
  CHECK(kit.exchange(read) == frame(hex("57 00 02 00 00 00 00 00 01 00 02 00 00 00"), 2, true));
}

TEST_CASE("XGT scenario example") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "ls-xgt-builtin.yaml");
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}

namespace {

void register_cnet() {
  if (!protocol::find("ls-xgt-cnet")) protocol::add_protocol(xgt::make_cnet_protocol());
}

// A Cnet frame: head (ENQ / ACK / NAK), the text, the tail (EOT / ETX) and, with bcc, the BCC.
Bytes cnet(std::uint8_t head, const std::string& text, std::uint8_t tail, bool bcc) {
  Bytes out{head};
  out.insert(out.end(), text.begin(), text.end());
  out.push_back(tail);
  if (bcc) {
    unsigned sum = 0;
    for (auto b : out) sum += b;
    char buf[4];
    std::snprintf(buf, sizeof buf, "%02X", sum & 0xFF);
    out.push_back(static_cast<std::uint8_t>(buf[0]));
    out.push_back(static_cast<std::uint8_t>(buf[1]));
  }
  return out;
}
Bytes req(const std::string& text, bool bcc = false) { return cnet(0x05, text, 0x04, bcc); }
Bytes ack(const std::string& text, bool bcc = false) { return cnet(0x06, text, 0x03, bcc); }
Bytes nak(const std::string& text, bool bcc = false) { return cnet(0x15, text, 0x03, bcc); }

}  // namespace

TEST_CASE("XGT Cnet server") {
  register_cnet();
  testing::ServerKit kit("ls-xgt-cnet", "{ station: 1 }");
  kit.memory_set("M", 10, 0x1234);
  kit.memory_set("D", 0, 0xBEEF);
  // individual read of two words, with and without the BCC
  CHECK(kit.exchange(req("01RSS0206%MW01006%DW000")) == ack("01RSS02021234" "02BEEF"));
  CHECK(kit.exchange(req("01rSS0106%MW010", true)) == ack("01rSS01021234", true));
  // a bit, then individual write of a bit and a double word
  CHECK(kit.exchange(req("01RSS0107%MX0162")) == ack("01RSS010101"));
  CHECK(kit.exchange(req("01WSS0207%MX016001" "07%MX0162" "01")) == ack("01WSS"));
  CHECK(kit.memory_get("M", 10) == 0x1235);
  CHECK(kit.exchange(req("01WSS0105%DD5000011170")) == ack("01WSS"));
  CHECK(kit.memory_get("D", 100) == 0x1170);
  CHECK(kit.memory_get("D", 101) == 1);
  // continuous write and read of words
  CHECK(kit.exchange(req("01WSB06%DW200020001FFFF")) == ack("01WSB"));
  CHECK(kit.exchange(req("01RSB06%DW20002")) == ack("01RSB040001FFFF"));
  // errors: device, size letter, sizes differ, range, not hex, extra data
  CHECK(kit.exchange(req("01RSS0106%YW000")) == nak("01RSS1132"));
  CHECK(kit.exchange(req("01RSS0106%MQ000")) == nak("01RSS0007"));
  CHECK(kit.exchange(req("01RSS0206%MW00006%MD000")) == nak("01RSS1332"));
  CHECK(kit.exchange(req("01RSS0106%ZW256")) == nak("01RSS7132"));
  CHECK(kit.exchange(req("01WSS0106%DW00012G4")) == nak("01WSS1432"));
  CHECK(kit.exchange(req("01RSS0106%DW000XX")) == nak("01RSS1234"));
  // another station, and a bad BCC: no response
  CHECK(kit.exchange(req("02RSS0106%DW000")).empty());
  Bytes bad = req("01rSS0106%DW000", true);
  bad.back() = bad.back() == '0' ? '1' : '0';
  CHECK(kit.exchange(bad).empty());
  // faults
  kit.faults("[ { action: exception, exception_code: 0x0011, function: read, area: D, address: 0 } ]");
  CHECK(kit.exchange(req("01RSS0106%DW000")) == nak("01RSS0011"));
  kit.faults("[ { action: wrong_unit } ]");
  CHECK(kit.exchange(req("01RSS0106%DW000")) == ack("02RSS0102BEEF"));
}

TEST_CASE("XGT Cnet scenario example") {
  register_cnet();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "ls-xgt-cnet-builtin.yaml");
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
