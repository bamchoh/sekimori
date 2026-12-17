// BACnet/IP: the server through the test kit (frames built by hand: a global Who-Is as networks send
// it, routed requests, refusals), and the scenario against the built-in server.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "bacnet/protocol.hpp"
#include "scenario/scenario.hpp"
#include "server_kit.hpp"

using namespace sekimori;

namespace {

void register_protocol() {
  if (!protocol::find("bacnet-ip")) protocol::add_protocol(bacnet::make_protocol());
}

std::string failures(const scenario::RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

Bytes hex(const char* t) { return *parse_hex(t); }

// BVLC Original-Unicast-NPDU around an NPDU and an APDU (both in hex)
Bytes msg(const char* npdu, const char* apdu, std::uint8_t function = 0x0A) {
  Bytes body = hex(npdu);
  Bytes a = hex(apdu);
  body.insert(body.end(), a.begin(), a.end());
  Bytes out{0x81, function, 0, static_cast<std::uint8_t>(body.size() + 4)};
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

}  // namespace

TEST_CASE("BACnet/IP server") {
  register_protocol();
  testing::ServerKit kit("bacnet-ip", "{ device_instance: 1001 }", true);
  // a global Who-Is (DNET FFFFh) in an Original-Broadcast-NPDU -> I-Am: DEV1001, 1476, no segmentation, vendor 0
  CHECK(kit.exchange(hex("81 0B 00 0C 01 20 FF FF 00 FF 10 08")) == msg("01 00", "10 00 C4 02 00 03 E9 22 05 C4 91 03 21 00"));
  // Who-Is with a range: inside, outside
  CHECK(!kit.exchange(msg("01 00", "10 08 0A 03 E8 1A 03 E9")).empty());
  CHECK(kit.exchange(msg("01 00", "10 08 09 01 19 05")).empty());
  // ReadProperty AV0 present-value (the default objects: AV0 is 0.0)
  kit.memory_set("AV", 0, 1.5);
  CHECK(kit.exchange(msg("01 04", "00 05 01 0C 0C 00 80 00 00 19 55")) ==
        msg("01 00", "30 01 0C 0C 00 80 00 00 19 55 3E 44 3F C0 00 00 3F"));
  // WriteProperty BV1 present-value active (enumerated 1) -> SimpleACK
  CHECK(kit.exchange(msg("01 04", "00 05 02 0F 0C 01 40 00 01 19 55 3E 91 01 3F")) == msg("01 00", "20 02 0F"));
  CHECK(kit.memory_get("BV", 1) == 1);
  // through a router: the answer goes back to SNET 5, SADR 0Ah
  CHECK(kit.exchange(msg("01 0C 00 05 01 0A", "00 05 03 0C 0C 01 40 00 01 19 55")) ==
        msg("01 20 00 05 01 0A FF", "30 03 0C 0C 01 40 00 01 19 55 3E 91 01 3F"));
  // for another network: not a router, no answer
  CHECK(kit.exchange(msg("01 24 00 07 01 0B FF", "00 05 04 0C 0C 01 40 00 01 19 55")).empty());
  // an unknown object: Error object / unknown-object
  CHECK(kit.exchange(msg("01 04", "00 05 05 0C 0C 00 00 00 63 19 55")) == msg("01 00", "50 05 0C 91 01 91 1F"));
  // an unknown service: Reject unrecognized-service
  CHECK(kit.exchange(msg("01 04", "00 05 06 1F")) == msg("01 00", "60 06 09"));
  // a segmented request: Abort segmentation-not-supported
  CHECK(kit.exchange(msg("01 04", "08 05 07 00 01 0C 0C 00 00 00 00 19 55")) == msg("01 00", "71 07 04"));
  // the object list does not fit a 50-byte APDU: Abort
  CHECK(kit.exchange(msg("01 04", "00 00 08 0C 0C 02 00 03 E9 19 4C")) == msg("01 00", "71 08 04"));
  // ... but its length does
  CHECK(kit.exchange(msg("01 04", "00 00 09 0C 0C 02 00 03 E9 19 4C 29 00")) ==
        msg("01 00", "30 09 0C 0C 02 00 03 E9 19 4C 29 00 3E 21 19 3F"));
  // not a BBMD: Register-Foreign-Device gets a NAK
  CHECK(kit.exchange(hex("81 05 00 06 00 3C")) == hex("81 00 00 06 00 30"));
  // faults: an error code, another invoke ID, another service
  kit.faults("[{ action: exception, exception_code: 40, function: write_property }]");
  CHECK(kit.exchange(msg("01 04", "00 05 0A 0F 0C 01 40 00 01 19 55 3E 91 00 3F")) == msg("01 00", "50 0A 0F 91 02 91 28"));
  CHECK(kit.memory_get("BV", 1) == 0);  // done, as with every protocol: only the answer changes
  kit.faults("[{ action: wrong_transaction_id }]");
  CHECK(kit.exchange(msg("01 04", "00 05 0B 0C 0C 01 40 00 01 19 55")) ==
        msg("01 00", "30 0C 0C 0C 01 40 00 01 19 55 3E 91 00 3F"));
  kit.faults("[{ action: wrong_function, function: who_is }]");
  CHECK(kit.exchange(msg("01 00", "10 08")) == msg("01 00", "10 01 C4 02 00 03 E9 22 05 C4 91 03 21 00"));
}

TEST_CASE("BACnet/IP server objects") {
  register_protocol();
  testing::ServerKit kit("bacnet-ip",
                         "{ objects: [ { type: AO, instance: 3, relinquish_default: 5 }, "
                         "{ type: MSV, instance: 0, states: [A, B], value: 2 } ] }",
                         true);
  CHECK(kit.memory_get("AO", 3) == 5);
  CHECK(kit.memory_get("MSV", 0) == 2);
  // ReadPropertyMultiple MSV0 present-value and state-text[1]
  CHECK(kit.exchange(msg("01 04", "00 05 01 0E 0C 04 C0 00 00 1E 09 55 09 6E 19 01 1F")) ==
        msg("01 00", "30 01 0E 0C 04 C0 00 00 1E 29 55 4E 21 02 4F 29 6E 39 01 4E 72 00 41 4F 1F"));
  // AO3 at priority 1 (11.0), then Null relinquishes it
  CHECK(kit.exchange(msg("01 04", "00 05 02 0F 0C 00 40 00 03 19 55 3E 44 41 30 00 00 3F 49 01")) == msg("01 00", "20 02 0F"));
  CHECK(kit.memory_get("AO", 3) == 11);
  CHECK(kit.exchange(msg("01 04", "00 05 03 0F 0C 00 40 00 03 19 55 3E 00 3F 49 01")) == msg("01 00", "20 03 0F"));
  CHECK(kit.memory_get("AO", 3) == 5);
}

TEST_CASE("BACnet/IP scenario example") {
  register_protocol();
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / "bacnet-ip-builtin.yaml");
  std::stringstream t;
  t << in.rdbuf();
  auto r = scenario::run_scenario(scenario::parse_scenario(t.str()));
  CHECK_MESSAGE(r.passed, failures(r));
}
