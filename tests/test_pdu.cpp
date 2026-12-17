#include <doctest/doctest.h>

#include "modbus/pdu.hpp"

using namespace sekimori;
using namespace sekimori::modbus;

static Bytes hex(const char* s) { return *parse_hex(s); }

TEST_CASE("function names") {
  CHECK(parse_function("read_holding_registers") == fc::read_holding_registers);
  CHECK(parse_function("3") == 3);
  CHECK(parse_function("0x10") == 0x10);
  CHECK_FALSE(parse_function("nope"));
  CHECK_FALSE(parse_function("0"));
  CHECK_FALSE(parse_function("128"));
}

TEST_CASE("requests are encoded as the specification says") {
  std::string error;
  Request r;
  r.function = fc::write_multiple_coils;
  r.address = 0x13;
  r.bits = {1, 0, 1, 1, 0, 0, 1, 1, 1, 0};
  CHECK(encode_request(r, error) == hex("0F 00 13 00 0A 02 CD 01"));

  r = {};
  r.function = fc::write_multiple_registers;
  r.address = 1;
  r.words = {0x000A, 0x0102};
  CHECK(encode_request(r, error) == hex("10 00 01 00 02 04 00 0A 01 02"));

  r = {};
  r.function = fc::write_single_coil;
  r.address = 0xAC;
  r.bits = {true};
  CHECK(encode_request(r, error) == hex("05 00 AC FF 00"));

  r = {};
  r.function = 0x2B;
  CHECK_FALSE(encode_request(r, error));
}

TEST_CASE("the server answers from the data store") {
  protocol::Memory store(memory_areas());
  store.set(area::holding_registers, 0x6B, 0x022B);
  store.set(area::holding_registers, 0x6C, 0x0000);
  store.set(area::holding_registers, 0x6D, 0x0064);
  CHECK(process_request(store, hex("03 00 6B 00 03")) == hex("03 06 02 2B 00 00 00 64"));

  store.set(area::coils, 0x13, 1);
  store.set(area::coils, 0x15, 1);
  CHECK(process_request(store, hex("01 00 13 00 03")) == hex("01 01 05"));

  CHECK(process_request(store, hex("06 00 01 00 03")) == hex("06 00 01 00 03"));
  CHECK(store.get(area::holding_registers, 1) == 3);

  CHECK(process_request(store, hex("0F 00 00 00 0A 02 CD 01")) == hex("0F 00 00 00 0A"));
  CHECK(store.get(area::coils, 0) == 1);
  CHECK(store.get(area::coils, 1) == 0);
  CHECK(store.get(area::coils, 9) == 0);
  CHECK(store.get(area::coils, 8) == 1);
}

TEST_CASE("the server rejects bad requests with the right exception") {
  protocol::Memory store(memory_areas());
  CHECK(process_request(store, hex("03 00 00 00 00")) == hex("83 03"));     // quantity 0
  CHECK(process_request(store, hex("03 00 00 00 7E")) == hex("83 03"));     // 126 > 125
  CHECK(process_request(store, hex("03 FF FF 00 02")) == hex("83 02"));     // past the end
  CHECK(process_request(store, hex("03 00 00")) == hex("83 03"));           // too short
  CHECK(process_request(store, hex("05 00 00 12 34")) == hex("85 03"));     // coil value not FF00/0000
  CHECK(process_request(store, hex("10 00 00 00 02 03 00 01 00")) == hex("90 03"));  // byte count
  CHECK(process_request(store, hex("2B 0E 01 00")) == hex("AB 01"));        // unknown function
}

TEST_CASE("responses are checked against the request") {
  std::string error;
  Request r;
  r.function = fc::read_holding_registers;
  r.count = 2;
  auto ok = decode_response(r, hex("03 04 00 01 00 02"), error);
  REQUIRE(ok);
  CHECK(ok->words == std::vector<std::uint16_t>{1, 2});

  auto ex = decode_response(r, hex("83 02"), error);
  REQUIRE(ex);
  CHECK(ex->is_exception);
  CHECK(ex->exc_code == 2);

  CHECK_FALSE(decode_response(r, hex("03 02 00 01"), error));        // too few registers
  CHECK_FALSE(decode_response(r, hex("04 04 00 01 00 02"), error));  // other function
  CHECK_FALSE(decode_response(r, hex("83 02 00"), error));           // exception too long

  Request w;
  w.function = fc::write_single_register;
  w.address = 1;
  w.words = {5};
  CHECK(decode_response(w, hex("06 00 01 00 05"), error));
  CHECK_FALSE(decode_response(w, hex("06 00 01 00 06"), error));     // echo differs
}

TEST_CASE("a request's area and addresses for fault rules") {
  auto q = fault_request(Bytes{0x03, 0x00, 0x64, 0x00, 0x0A}, 1);
  CHECK(q.function == 3);
  CHECK(q.area == "holding_registers");
  CHECK(q.address == 100u);
  CHECK(q.count == 10u);
  q = fault_request(Bytes{0x05, 0x00, 0x02, 0xFF, 0x00}, 1);
  CHECK(q.area == "coils");
  CHECK(q.count == 1u);
  q = fault_request(Bytes{0x02, 0x00, 0x00, 0x00, 0x08}, std::nullopt);
  CHECK(q.area == "discrete_inputs");
  q = fault_request(Bytes{0x2B, 0x0E, 0x01, 0x00}, 1);  // no addresses
  CHECK(q.area.empty());
  CHECK_FALSE(q.address);
  CHECK(fault_request(Bytes{0x03}, 1).function == 3);  // too short: function only
}
