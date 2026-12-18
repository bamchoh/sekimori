// The protocol SDK's parts: byte order, the frame cutter, ResponseFaults, ServerBase through the
// server kit (tests/server_kit.hpp) with real protocols.
#include <doctest/doctest.h>

#include "byte_order.hpp"
#include "checksum.hpp"
#include "hex_text.hpp"
#include "protocol/server_base.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {
Bytes text_bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }
}  // namespace

TEST_CASE("byte order helpers") {
  Bytes b;
  put_be16(b, 0x1234);
  put_be32(b, 0x89ABCDEF);
  put_le16(b, 0x1234);
  put_le24(b, 0x563412);
  put_le32(b, 0x89ABCDEF);
  put_le64(b, 0x0123456789ABCDEFull);
  CHECK(to_hex(b) == "12 34 89 AB CD EF 34 12 12 34 56 EF CD AB 89 EF CD AB 89 67 45 23 01");
  CHECK(get_be16(b, 0) == 0x1234);
  CHECK(get_be32(b, 2) == 0x89ABCDEFu);
  CHECK(get_le16(b, 6) == 0x1234);
  CHECK(get_le24(b, 8) == 0x563412u);
  CHECK(get_le32(b, 11) == 0x89ABCDEFu);
  CHECK(get_le64(b, 15) == 0x0123456789ABCDEFull);
  Bytes neg;
  put_be16(neg, static_cast<std::uint64_t>(-1));
  CHECK(to_hex(neg) == "FF FF");
}

TEST_CASE("hexadecimal text helpers") {
  CHECK(hex_text(0x1A, 2) == "1A");
  CHECK(hex_text(0x1234, 2) == "34");  // the low digits
  CHECK(hex_text(0xF, 4) == "000F");
  Bytes out;
  put_hex(out, 0xBEEF, 4);
  CHECK(std::string(out.begin(), out.end()) == "BEEF");
  CHECK(get_hex<std::uint16_t>(std::string("@01ab12"), 3, 4) == 0xAB12);
  CHECK_FALSE(get_hex(std::string("ab"), 0, 2, HexCase::Upper));
  CHECK(get_hex(out, 0, 4, HexCase::Upper) == 0xBEEFu);
  CHECK_FALSE(get_hex(out, 2, 4));  // past the end
  CHECK_FALSE(get_hex(std::string("1G"), 0, 2));
  CHECK(hex_digit('f') == 15);
  CHECK(hex_digit('f', HexCase::Upper) == -1);
}

TEST_CASE("checksums: the usual check values") {
  const std::string digits = "123456789";
  CHECK(crc16_ibm(digits) == 0x4B37);     // CRC-16/MODBUS
  CHECK(crc16_ibm(digits, 0) == 0xBB3D);  // CRC-16/ARC (DF1)
  CHECK(crc16_ccitt(digits) == 0x31C3);   // CRC-16/XMODEM
  CHECK(sum8(digits) == 0xDD);
  CHECK(xor8(digits) == 0x31);
  CHECK(lrc8(digits) == 0x23);
  CHECK(sum8(digits, 1, 3) == '2' + '3');
  CHECK(xor8(digits, 0, 100) == 0x31);  // to is clamped
  // Host Link: "@00RD00000001" has the FCS 57.
  CHECK(hex_text(xor8(std::string("@00RD00000001")), 2) == "57");
}

TEST_CASE("Delimited: frames that end with a byte") {
  std::vector<Bytes> frames;
  std::string error;
  auto text = [](const Bytes& b) { return std::string(b.begin(), b.end()); };

  protocol::FrameCutter lines(protocol::Delimited("\r", 16));
  CHECK(lines.feed(text_bytes("AB\rCD"), frames, error));
  REQUIRE(frames.size() == 1);
  CHECK(text(frames[0]) == "AB\r");
  CHECK(lines.feed(text_bytes("\r"), frames, error));
  CHECK(text(frames[1]) == "CD\r");
  CHECK_FALSE(lines.feed(Bytes(17, 'x'), frames, error));
  CHECK(error.find("17 bytes") != std::string::npos);

  frames.clear();
  protocol::FrameCutter crlf(protocol::Delimited("\r\n", 64).lf_after_cr());
  CHECK(crlf.feed(text_bytes("A\r\nB\nC\r"), frames, error));
  REQUIRE(frames.size() == 3);
  CHECK(text(frames[0]) == "A\r\n");
  CHECK(text(frames[1]) == "B\n");
  CHECK(text(frames[2]) == "C\r");

  frames.clear();
  // STX ... ETX BCC; junk before STX is a frame of its own; an STX before the end starts again.
  protocol::FrameCutter stx(protocol::Delimited("\x03", 64).starts("\x02").trailer(1).restart());
  CHECK(stx.feed(text_bytes("zz\x02" "AB\x03"), frames, error));
  REQUIRE(frames.size() == 1);
  CHECK(text(frames[0]) == "zz");
  CHECK(stx.feed(text_bytes("K\x02" "C\x02" "D\x03" "L"), frames, error));
  REQUIRE(frames.size() == 4);
  CHECK(text(frames[1]) == "\x02" "AB\x03" "K");
  CHECK(text(frames[2]) == "\x02" "C");
  CHECK(text(frames[3]) == "\x02" "D\x03" "L");
  CHECK(stx.check_datagram(text_bytes("\x02" "AB\x03" "K"), error));
}

namespace {
// Frames of the form: length(1) then that many bytes; 0xFF cannot start one.
protocol::FrameCutter cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    if (b[0] == 0xFF) return protocol::Measured::bad("bad start");
    return protocol::Measured::frame(1u + b[0]);
  });
}
}  // namespace

TEST_CASE("frame cutter: streams and datagrams") {
  auto c = cutter();
  std::vector<Bytes> frames;
  std::string error;
  CHECK(c.feed(*parse_hex("02 AA"), frames, error));
  CHECK(frames.empty());
  CHECK(c.buffered() == 2);
  CHECK(c.feed(*parse_hex("BB 01 CC 03"), frames, error));
  REQUIRE(frames.size() == 2);
  CHECK(to_hex(frames[0]) == "02 AA BB");
  CHECK(to_hex(frames[1]) == "01 CC");
  CHECK(c.buffered() == 1);

  frames.clear();
  CHECK_FALSE(c.feed(*parse_hex("01 02 03 FF 00"), frames, error));  // a frame, then garbage
  CHECK(frames.size() == 1);
  CHECK(error == "bad start");
  CHECK(c.buffered() == 0);

  CHECK(c.check_datagram(*parse_hex("01 AA"), error));
  CHECK_FALSE(c.check_datagram(*parse_hex("01 AA BB"), error));
  CHECK(error == "a datagram of 3 bytes holds a frame of 2 bytes");
  CHECK_FALSE(c.check_datagram(*parse_hex("FF"), error));
}

TEST_CASE("ResponseFaults changes only what the rule says") {
  int code = 0, unit = 1, id = 1;
  protocol::ResponseFaults f;
  f.exception = [&](std::uint32_t c) { code = static_cast<int>(c); };
  f.wrong_unit = [&] { unit += 1; };
  f.bad_checksum = [](Bytes& b) { b.back() ^= 0xFF; };
  FaultRule rule;
  rule.action = FaultAction::Exception;
  rule.exc_code = 7;
  f.edit(rule);
  CHECK(code == 7);
  rule.action = FaultAction::WrongTransactionId;  // not set: nothing happens
  f.edit(rule);
  CHECK(id == 1);
  rule.action = FaultAction::WrongUnit;
  f.edit(rule);
  CHECK(unit == 2);
  f.edit(std::nullopt);
  Bytes out{1, 2};
  rule.action = FaultAction::BadChecksum;
  f.finish(rule, out);
  CHECK(to_hex(out) == "01 FD");

  CHECK(protocol::supports_fault(FaultAction::Delay, {}));
  CHECK(protocol::supports_fault(FaultAction::WrongUnit, {FaultAction::WrongUnit}));
  CHECK_FALSE(protocol::supports_fault(FaultAction::WrongUnit, {FaultAction::Exception}));
}

TEST_CASE("server kit: Modbus TCP server through ServerBase") {
  testing::ServerKit kit("modbus-tcp", "unit: 1");
  kit.memory_set("holding_registers", 0, 0x1234);
  const Bytes read0 = *parse_hex("00 01 00 00 00 06 01 03 00 00 00 01");
  CHECK(to_hex(kit.exchange(read0)) == "00 01 00 00 00 05 01 03 02 12 34");
  CHECK(kit.logged(LogKind::Info, "connected"));
  kit.faults("[ { action: exception, exception_code: 2, area: holding_registers, address: 0 } ]");
  CHECK(to_hex(kit.exchange(read0)) == "00 01 00 00 00 03 01 83 02");
  CHECK(kit.logged(LogKind::Fault, "exception"));
  kit.faults("[ { action: split, split_at: 3, split_delay_ms: 10 } ]");
  CHECK(to_hex(kit.exchange(read0)) == "00 01 00 00 00 05 01 03 02 12 34");
  kit.faults("[ { action: disconnect } ]");
  CHECK(kit.exchange(read0).empty());
  CHECK(kit.closed());
}

TEST_CASE("server kit: SLMP over a datagram channel") {
  testing::ServerKit kit("slmp", "{}", true);
  kit.memory_set("D", 100, 0x1234);
  // 3E batch read D100, 1 word
  const Bytes read = *parse_hex("50 00 00 FF FF 03 00 0C 00 10 00 01 04 00 00 64 00 00 A8 01 00");
  CHECK(to_hex(kit.exchange(read)) == "D0 00 00 FF FF 03 00 04 00 00 00 34 12");
  // two frames in one datagram: refused
  Bytes twice = read;
  twice.insert(twice.end(), read.begin(), read.end());
  CHECK(kit.exchange(twice).empty());
  CHECK(kit.logged(LogKind::Error, "holds a frame"));
}
