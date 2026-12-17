// The protocol SDK's parts: byte order, the frame cutter, ResponseFaults, ServerBase through the
// server kit (tests/server_kit.hpp) with real protocols.
#include <doctest/doctest.h>

#include "byte_order.hpp"
#include "protocol/server_base.hpp"
#include "server_kit.hpp"

using namespace sekimori;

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
