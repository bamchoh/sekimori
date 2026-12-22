// Links: values of the built-in server that follow another value.
#include <doctest/doctest.h>

#include "modbus/protocol.hpp"
#include "protocol/memory.hpp"
#include "scenario/config.hpp"
#include "scenario/link.hpp"
#include "scenario/scenario.hpp"
#include "scenario/server_host.hpp"

using namespace sekimori;
using namespace sekimori::scenario;

namespace {
std::vector<LinkRule> links(const std::string& yaml) { return parse_server_text("links: " + yaml).links; }

struct Linked {
  asio::io_context io;
  std::shared_ptr<protocol::Memory> memory = std::make_shared<protocol::Memory>(modbus::memory_areas());
  protocol::Memory& m = *memory;
  std::shared_ptr<Linker> linker;
  explicit Linked(const std::string& yaml) : linker(Linker::create(io, memory, links(yaml))) {}
  ~Linked() { linker->stop(); }
  void coil(std::size_t i, bool v) { m.set(modbus::area::coils, i, v ? 1 : 0); }
  void set_hr(std::size_t i, std::int64_t v) { m.set(modbus::area::holding_registers, i, v); }
  std::int64_t hr(std::size_t i) const { return m.get(modbus::area::holding_registers, i); }
};
}  // namespace

TEST_CASE("a link sets registers when a coil turns on or off") {
  Linked s("[{ when: on, from_address: 5, action: set, address: 100, count: 2, value: 7 },"
           " { when: off, from_address: 5, action: set, address: 100, value: -1 }]");
  s.coil(4, true);
  CHECK(s.hr(100) == 0);  // another coil
  s.coil(5, true);
  CHECK(s.hr(100) == 7);
  CHECK(s.hr(101) == 7);
  s.set_hr(100, 50);
  s.coil(5, true);  // still on: not a change
  CHECK(s.hr(100) == 50);
  s.coil(5, false);
  CHECK(s.hr(100) == 65535);
  CHECK(s.hr(101) == 7);
}

TEST_CASE("a link counts, toggles, steps through values and copies") {
  Linked s("[{ when: on, action: increment, address: 0, step: 5, max: 10 },"
           " { when: change, action: decrement, address: 1, max: 100 },"
           " { when: on, action: toggle, address: 2, max: 9 },"
           " { when: on, action: sequence, address: 3, values: [4, 8] },"
           " { when: on, action: random, address: 4, min: 20, max: 30 },"
           " { action: copy, address: 5 }]");
  s.coil(0, true);
  CHECK(s.hr(0) == 5);
  CHECK(s.hr(1) == 100);  // below 0: wraps to max
  CHECK(s.hr(2) == 9);
  CHECK(s.hr(3) == 4);
  CHECK(s.hr(4) >= 20);
  CHECK(s.hr(4) <= 30);
  CHECK(s.hr(5) == 1);
  s.coil(0, false);
  CHECK(s.hr(0) == 5);
  CHECK(s.hr(1) == 99);
  CHECK(s.hr(5) == 0);
  s.coil(0, true);
  CHECK(s.hr(0) == 10);
  CHECK(s.hr(1) == 98);
  CHECK(s.hr(2) == 0);
  CHECK(s.hr(3) == 8);
}

TEST_CASE("links chain, and a circle ends") {
  Linked s("[{ action: copy, area: holding_registers, address: 1 },"
           " { from: holding_registers, from_address: 1, action: increment, address: 2 },"
           " { from: holding_registers, from_address: 2, action: increment, address: 1 }]");
  s.coil(0, true);
  CHECK(s.hr(2) == 1);
  CHECK(s.hr(1) == 2);
  s.set_hr(1, 10);  // the guard is released
  CHECK(s.hr(2) == 2);
  CHECK(s.hr(1) == 11);
}

TEST_CASE("links on bits of a word") {
  Linked s("[{ action: copy, address: 0, bit: 3 },"
           " { when: on, action: set, address: 1, bit: 15, value: 1 },"
           " { when: on, action: toggle, address: 2, bit: 0 },"
           " { when: on, from: holding_registers, from_address: 9, from_bit: 2, action: increment, address: 3 },"
           " { from: holding_registers, from_address: 9, from_bit: 15, action: copy, area: coils, address: 7 }]");
  s.set_hr(0, 0x00F0);
  s.coil(0, true);
  CHECK(s.hr(0) == 0x00F8);
  CHECK(s.hr(1) == 0x8000);
  CHECK(s.hr(2) == 1);
  s.coil(0, false);
  CHECK(s.hr(0) == 0x00F0);
  s.coil(0, true);
  CHECK(s.hr(2) == 0);
  s.set_hr(9, 1);  // another bit
  CHECK(s.hr(3) == 0);
  s.set_hr(9, 0x8005);
  CHECK(s.hr(3) == 1);
  CHECK(s.m.get(modbus::area::coils, 7) == 1);
}

TEST_CASE("a link starts when a register becomes a value") {
  Linked s("[{ when: equals, from: holding_registers, from_address: 0, from_value: -1, action: increment, address: 1 }]");
  s.set_hr(0, 3);
  CHECK(s.hr(1) == 0);
  s.set_hr(0, 65535);  // -1 is its bit pattern
  s.set_hr(0, 65535);
  CHECK(s.hr(1) == 1);
}

TEST_CASE("a link with a delay") {
  Linked s("[{ action: copy, address: 0, delay_ms: 30 }, { when: on, action: set, area: coils, address: 0, value: 0, delay_ms: 60 }]");
  s.coil(0, true);
  CHECK(s.hr(0) == 0);
  s.io.run_for(std::chrono::milliseconds(45));
  CHECK(s.hr(0) == 1);
  s.io.run();  // the coil turns itself off, and the register follows
  CHECK(s.m.get(modbus::area::coils, 0) == 0);
  CHECK(s.hr(0) == 0);

  s.io.restart();
  s.coil(0, true);
  s.linker->stop();
  s.io.run();
  CHECK(s.hr(0) == 0);
}

TEST_CASE("copying between types") {
  auto memory = std::make_shared<protocol::Memory>(std::vector<protocol::AreaInfo>{{"Speed", protocol::ValueType::Real, 1}, {"Out", protocol::ValueType::LReal, 1}, {"Flag", protocol::ValueType::Bool, 1}});
  auto& m = *memory;
  asio::io_context io;
  LinkRule copy;
  copy.from = "Speed";
  copy.action = LinkAction::Copy;
  copy.change.area = "Out";
  LinkRule flag = copy;
  flag.change.area = "Flag";
  auto linker = Linker::create(io, memory, {copy, flag});
  m.set_real(0, 0, 1.5);
  CHECK(m.get_real(1, 0) == 1.5);
  CHECK(m.get(2, 0) == 1);
  linker->stop();
  m.set_real(0, 0, 2.5);
  CHECK(m.get_real(1, 0) == 1.5);  // stopped
}

TEST_CASE("links are checked") {
  CHECK_THROWS_WITH_AS(links("[{ address: 0 }]"), doctest::Contains("needs an action"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: grow }]"), doctest::Contains("unknown action"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: set, address: 0 }]"), doctest::Contains("needs a value"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: increment, value: 3 }]"), doctest::Contains("is for action: set"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: set, value: 70000 }]"), doctest::Contains("does not fit"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: copy, when: rise }]"), doctest::Contains("unknown when"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: copy, from: nowhere }]"), doctest::Contains("unknown area"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: copy, area: nowhere }]"), doctest::Contains("unknown area"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: copy, from_address: 65536 }]"), doctest::Contains("past its end"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: copy, address: 65535, count: 2 }]"), doctest::Contains("links: holding_registers"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: copy, when: equals }]"), doctest::Contains("needs from_value"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: copy, from_value: 1 }]"), doctest::Contains("is for when"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: copy, from_bit: 0 }]"), doctest::Contains("no bits"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: copy, bit: 16 }]"), doctest::Contains("0..15"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: increment, bit: 1 }]"), doctest::Contains("is for action"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: set, bit: 1, value: 2 }]"), doctest::Contains("does not fit"), ConfigError);
  CHECK_THROWS_WITH_AS(links("[{ action: sequence }]"), doctest::Contains("needs values"), ConfigError);
}

TEST_CASE("a client that writes a coil reads the linked register at once") {
  auto result = run_scenario(parse_scenario(R"(
name: links
target: { type: builtin }
timeout_ms: 300
server:
  data: { coils: { 1: [1] }, holding_registers: { 100: [10] } }
  links:
    - { when: on, from_address: 0, action: increment, address: 100 }
    - { when: on, from_address: 1, action: set, address: 101, value: 1 }
steps:
  - request: { function: write_multiple_coils, address: 0, values: [1, 1] }
  - request: { function: read_holding_registers, address: 100, count: 2 }
    expect: { values: [11, 0] }   # coil 1 was already on in `data`
)"));
  CHECK(result.passed);
}

TEST_CASE("links follow a value written from the UI") {
  LogBuffer log;
  ServerHost host(log);
  REQUIRE(host.start(parse_server_text("listen: { type: tcp, host: 127.0.0.1, port: 0 }\n"
                                       "links: [ { when: on, action: set, address: 3, value: 9 } ]")) == "");
  REQUIRE(host.write_memory("coils", 0, {1}) == "");
  std::vector<nlohmann::json> v;
  REQUIRE(host.read_memory("holding_registers", 3, 1, v) == "");
  CHECK(v == std::vector<nlohmann::json>{9});
}

TEST_CASE("a condition decides whether a link acts") {
  Linked s("[{ when: on, action: increment, address: 1, if: { address: 0, below: 3 } },"
           " { when: on, action: set, address: 2, value: 1, if: { address: 0, bit: 1, equals: on } },"
           " { when: on, action: set, address: 3, value: 1, if: { address: 9, above: -5 } }]");
  s.set_hr(9, 65535 - 9);  // -10
  auto pulse = [&] {
    s.coil(0, true);
    s.coil(0, false);
  };
  pulse();
  CHECK(s.hr(1) == 1);
  CHECK(s.hr(2) == 0);
  CHECK(s.hr(3) == 0);
  s.set_hr(0, 3);
  s.set_hr(9, 65535);  // -1
  pulse();
  CHECK(s.hr(1) == 1);
  CHECK(s.hr(2) == 1);
  CHECK(s.hr(3) == 1);
}

TEST_CASE("conditions on other types") {
  protocol::Memory m({{"R", protocol::ValueType::Real, 1}, {"U", protocol::ValueType::ULInt, 1}});
  m.set_real(0, 0, 0.1);
  m.set(1, 0, -1);  // the largest ULINT
  CHECK(holds({"R", 0, {}, Compare::Equals, 0.1}, m));
  CHECK(holds({"R", 0, {}, Compare::Below, 1u}, m));
  CHECK(holds({"U", 0, {}, Compare::Above, 5u}, m));
  CHECK_FALSE(holds({"none", 0, {}, Compare::Not, 5u}, m));
}

TEST_CASE("a register counts until another one becomes a value") {
  auto result = run_scenario(parse_scenario(R"(
name: until
target: { type: builtin }
timeout_ms: 300
server:
  simulate:
    - { action: increment, address: 101, every_ms: 10, if: { address: 100, not: 100 } }
  links:
    - { when: equals, from: holding_registers, from_address: 101, from_value: 5, action: set, address: 100, value: 100 }
steps:
  - wait_ms: 300
  - request: { function: read_holding_registers, address: 100, count: 2 }
    expect: { values: [100, 5] }
)"));
  CHECK(result.passed);
}

TEST_CASE("conditions are checked") {
  auto with = [](const std::string& c) { return links("[{ action: copy, if: " + c + " }]"); };
  CHECK_THROWS_WITH_AS(with("5"), doctest::Contains("if must be a map"), ConfigError);
  CHECK_THROWS_WITH_AS(with("{ address: 0 }"), doctest::Contains("one of equals"), ConfigError);
  CHECK_THROWS_WITH_AS(with("{ above: 1, below: 3 }"), doctest::Contains("one of equals"), ConfigError);
  CHECK_THROWS_WITH_AS(with("{ area: nowhere, equals: 1 }"), doctest::Contains("unknown area"), ConfigError);
  CHECK_THROWS_WITH_AS(with("{ address: 65536, equals: 1 }"), doctest::Contains("past its end"), ConfigError);
  CHECK_THROWS_WITH_AS(with("{ equals: 70000 }"), doctest::Contains("does not fit"), ConfigError);
  CHECK_THROWS_WITH_AS(with("{ area: coils, bit: 0, equals: 1 }"), doctest::Contains("no bits"), ConfigError);
  CHECK_THROWS_WITH_AS(parse_server_text("simulate: [{ action: increment, if: { equals: 70000 } }]"), doctest::Contains("does not fit"), ConfigError);
}

TEST_CASE("triggers on what the value does") {
  Linked s("[{ when: above, from: holding_registers, from_value: 10, action: increment, address: 10 },"
           " { when: below, from: holding_registers, from_value: 5, action: increment, address: 11 },"
           " { when: not, from: holding_registers, from_value: 20, action: increment, address: 12 },"
           " { when: increase, from: holding_registers, action: increment, address: 13 },"
           " { when: decrease, from: holding_registers, action: increment, address: 14 },"
           " { when: write, from: holding_registers, action: increment, address: 15 }]");
  for (int v : {10, 11, 20, 20, 3, 2}) s.set_hr(0, v);
  CHECK(s.hr(10) == 1);  // 10 -> 11; still above at 20
  CHECK(s.hr(11) == 1);  // 20 -> 3
  CHECK(s.hr(12) == 1);  // 20 -> 3
  CHECK(s.hr(13) == 3);
  CHECK(s.hr(14) == 2);
  CHECK(s.hr(15) == 6);
}

TEST_CASE("triggers on how long a value stays") {
  Linked s("[{ when: on, for_ms: 60, action: increment, address: 0 },"
           " { when: unchanged, for_ms: 100, from: holding_registers, from_address: 5, action: increment, address: 1 }]");
  s.linker->start();
  using namespace std::chrono_literals;
  s.coil(0, true);
  s.io.run_for(20ms);
  s.coil(0, false);  // too short
  s.set_hr(5, 1);    // the wait begins again
  s.io.run_for(70ms);
  CHECK(s.hr(0) == 0);
  CHECK(s.hr(1) == 0);
  s.coil(0, true);
  s.coil(0, true);
  s.io.run();
  CHECK(s.hr(0) == 1);
  CHECK(s.hr(1) == 1);  // once, until it changes again
}

TEST_CASE("triggers on requests, connections and the start") {
  auto result = run_scenario(parse_scenario(R"(
name: events
target: { type: builtin }
timeout_ms: 300
server:
  data: { holding_registers: { 0: [5] } }
  links:
    - { when: start, action: set, address: 10, value: 7 }
    - { when: connect, action: increment, address: 11 }
    - { when: disconnect, action: increment, address: 12 }
    - { when: request, function: read_holding_registers, from: holding_registers, from_address: 0, action: set, address: 0, value: 0 }
    - { when: request, function: read_coils, action: increment, address: 13 }
steps:
  - request: { function: read_holding_registers, address: 10, count: 4 }
    expect: { values: [7, 1, 0, 0] }
  - request: { function: read_holding_registers, address: 0, count: 2 }
    expect: { values: [5, 0] }          # cleared after the read
  - request: { function: read_holding_registers, address: 0, count: 1 }
    expect: { values: [0] }
  - request: { function: read_coils, address: 50, count: 1 }
  - reconnect: true
  - request: { function: read_holding_registers, address: 10, count: 4 }
    expect: { values: [7, 2, 1, 1] }
)"));
  CHECK(result.passed);
}

TEST_CASE("trigger keys are checked") {
  auto bad = [](const std::string& keys, const char* what) {
    CHECK_THROWS_WITH_AS(links("[{ action: set, value: 1, " + keys + " }]"), doctest::Contains(what), ConfigError);
  };
  bad("when: above", "needs from_value");
  bad("when: unchanged", "needs for_ms");
  bad("when: change, for_ms: 5", "is for when");
  bad("when: on, function: read_coils", "is for when: request");
  bad("when: request, function: fly", "unknown function");
  bad("when: request, from_address: 3", "needs from");
  bad("when: connect, from: coils", "does not go with");
  CHECK_THROWS_WITH_AS(links("[{ action: copy, when: start }]"), doctest::Contains("needs a value to copy"), ConfigError);
}
