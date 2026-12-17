#include <doctest/doctest.h>

#include "bytes.hpp"
#include "modbus/frame.hpp"

using namespace sekimori;
using namespace sekimori::modbus;

static Bytes hex(const char* s) { return *parse_hex(s); }

TEST_CASE("hex text round trip") {
  CHECK(to_hex({0x01, 0xAB, 0xFF}) == "01 AB FF");
  CHECK(to_hex({0x01, 0xAB}, "") == "01AB");
  CHECK(parse_hex("01 ab:FF-10\n") == Bytes{0x01, 0xAB, 0xFF, 0x10});
  CHECK(parse_hex("") == Bytes{});
  CHECK_FALSE(parse_hex("1"));
  CHECK_FALSE(parse_hex("0 1"));
  CHECK_FALSE(parse_hex("zz"));
}

TEST_CASE("CRC-16 matches the specification example") {
  // Modbus over Serial Line: 01 03 00 00 00 0A -> CRC C5 CD (sent CD C5? low byte first: C5 CD)
  Bytes f = hex("01 03 00 00 00 0A");
  CHECK(crc16(f.data(), f.size()) == 0xCDC5);
  CHECK(build_adu(Mode::Rtu, {0, 0, 1, hex("03 00 00 00 0A")}) == hex("01 03 00 00 00 0A C5 CD"));
}

TEST_CASE("TCP ADU build and parse") {
  Bytes f = build_adu(Mode::Tcp, {0x1234, 0, 7, hex("03 00 01 00 02")});
  CHECK(f == hex("12 34 00 00 00 06 07 03 00 01 00 02"));
  std::string error;
  auto adu = parse_adu(Mode::Tcp, f, error);
  REQUIRE(adu);
  CHECK(adu->transaction_id == 0x1234);
  CHECK(adu->unit == 7);
  CHECK(adu->pdu == hex("03 00 01 00 02"));
  CHECK_FALSE(parse_adu(Mode::Tcp, hex("12 34 00 00 00 09 07 03"), error));
}

TEST_CASE("TCP framer cuts by the MBAP length") {
  Framer fr(Mode::Tcp, Framer::Side::Response);
  Framer::Output out;
  Bytes a = hex("00 01 00 00 00 05 01 03 02 00 2A");
  Bytes b = hex("00 02 00 00 00 05 01 03 02 00 2B");
  SUBCASE("in pieces") {
    fr.feed(Bytes(a.begin(), a.begin() + 3), out);
    CHECK(out.frames.empty());
    fr.feed(Bytes(a.begin() + 3, a.end()), out);
    REQUIRE(out.frames.size() == 1);
    CHECK(out.frames[0] == a);
  }
  SUBCASE("two at once") {
    Bytes both = a;
    both.insert(both.end(), b.begin(), b.end());
    fr.feed(both, out);
    REQUIRE(out.frames.size() == 2);
    CHECK(out.frames[1] == b);
  }
  SUBCASE("a length that cannot be right throws the buffer away") {
    fr.feed(hex("00 01 00 00 01 00 01 03"), out);
    CHECK(out.frames.empty());
    CHECK(out.errors.size() == 1);
    CHECK_FALSE(fr.has_pending());
  }
}

TEST_CASE("RTU framer knows lengths from the function code") {
  Framer::Output out;
  SUBCASE("request") {
    Framer fr(Mode::Rtu, Framer::Side::Request);
    Bytes req = build_adu(Mode::Rtu, {0, 0, 1, hex("10 00 00 00 02 04 00 01 00 02")});
    fr.feed(Bytes(req.begin(), req.begin() + 6), out);
    CHECK(out.frames.empty());
    fr.feed(Bytes(req.begin() + 6, req.end()), out);
    REQUIRE(out.frames.size() == 1);
    CHECK(out.frames[0] == req);
  }
  SUBCASE("response, normal and exception") {
    Framer fr(Mode::Rtu, Framer::Side::Response);
    Bytes ok = build_adu(Mode::Rtu, {0, 0, 1, hex("03 04 00 01 00 02")});
    Bytes ex = build_adu(Mode::Rtu, {0, 0, 1, hex("83 02")});
    Bytes both = ok;
    both.insert(both.end(), ex.begin(), ex.end());
    fr.feed(both, out);
    REQUIRE(out.frames.size() == 2);
    CHECK(out.frames[1] == ex);
  }
  SUBCASE("bad CRC") {
    Framer fr(Mode::Rtu, Framer::Side::Response);
    Bytes bad = build_adu(Mode::Rtu, {0, 0, 1, hex("83 02")});
    bad.back() ^= 1;
    fr.feed(bad, out);
    CHECK(out.frames.empty());
    CHECK(out.errors.size() == 1);
  }
  SUBCASE("unknown function code ends at the gap") {
    Framer fr(Mode::Rtu, Framer::Side::Request);
    Bytes req = build_adu(Mode::Rtu, {0, 0, 1, hex("2B 0E 01 00")});
    fr.feed(req, out);
    CHECK(out.frames.empty());
    fr.flush_idle(out);
    REQUIRE(out.frames.size() == 1);
    CHECK(out.frames[0] == req);
  }
  SUBCASE("incomplete frame is discarded at the gap") {
    Framer fr(Mode::Rtu, Framer::Side::Response);
    fr.feed(hex("01 03 04 00"), out);
    fr.flush_idle(out);
    CHECK(out.frames.empty());
    CHECK(out.errors.size() == 1);
  }
}
