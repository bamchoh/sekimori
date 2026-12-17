#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "scenario/scenario.hpp"
#include "scenario/server_host.hpp"
#include "modbus/pdu.hpp"
#include "modbus/protocol.hpp"
#include "scenario/simulate.hpp"

using namespace sekimori;
using namespace sekimori::scenario;

static std::vector<SimRule> rules(const std::string& yaml) { return parse_server_text("simulate: " + yaml).simulate; }

namespace {
// A Modbus memory with names for the areas, for short tests.
struct Store {
  protocol::Memory m{modbus::memory_areas()};
  std::int64_t hr(std::size_t i) const { return m.get(modbus::area::holding_registers, i); }
  std::int64_t ir(std::size_t i) const { return m.get(modbus::area::input_registers, i); }
  bool coil(std::size_t i) const { return m.get(modbus::area::coils, i) != 0; }
  void set_hr(std::size_t i, std::int64_t v) { m.set(modbus::area::holding_registers, i, v); }
  void set_coil(std::size_t i, bool v) { m.set(modbus::area::coils, i, v ? 1 : 0); }
  void apply(const SimRule& r, std::uint64_t index, std::mt19937& rng) {
    apply_sim_rule(m, static_cast<std::size_t>(m.find(r.area)), r, index, rng);
  }
};
}  // namespace

TEST_CASE("simulate rules change values") {
  Store store;
  std::mt19937 rng(1);

  SUBCASE("increment wraps past max, or stops there") {
    auto r = rules("[{ action: increment, address: 0, count: 2, step: 3, max: 7 }]")[0];
    store.set_hr(0, 5);
    store.apply(r, 0, rng);
    CHECK(store.hr(0) == 0);  // 8 > 7: back to min
    CHECK(store.hr(1) == 3);
    r.wrap = false;
    store.set_hr(0, 6);
    store.apply(r, 0, rng);
    CHECK(store.hr(0) == 7);
  }
  SUBCASE("16-bit counter rolls over") {
    auto r = rules("[{ action: increment, address: 0 }]")[0];
    store.set_hr(0, 65535);
    store.apply(r, 0, rng);
    CHECK(store.hr(0) == 0);
  }
  SUBCASE("signed range") {
    auto r = rules("[{ action: decrement, address: 0, step: 10, min: -20, max: 20 }]")[0];
    store.set_hr(0, 65536 - 15);
    store.apply(r, 0, rng);
    CHECK(store.hr(0) == 20);  // -25 < -20: wraps to max
  }
  SUBCASE("toggle a coil and a register") {
    auto r = rules("[{ action: toggle, area: coils, address: 3 }, { action: toggle, address: 0, min: 0, max: 100 }]");
    store.apply(r[0], 0, rng);
    CHECK(store.coil(3));
    store.apply(r[0], 1, rng);
    CHECK(!store.coil(3));
    store.apply(r[1], 0, rng);
    CHECK(store.hr(0) == 100);
  }
  SUBCASE("random stays in range") {
    auto r = rules("[{ action: random, area: input_registers, address: 0, min: 10, max: 12 }]")[0];
    for (int i = 0; i < 50; ++i) {
      store.apply(r, i, rng);
      CHECK(store.ir(0) >= 10);
      CHECK(store.ir(0) <= 12);
    }
  }
  SUBCASE("sequence goes round") {
    auto r = rules("[{ action: sequence, address: 0, values: [5, 6, 7] }]")[0];
    std::vector<int> seen;
    for (int i = 0; i < 4; ++i) {
      store.apply(r, i, rng);
      seen.push_back(static_cast<int>(store.hr(0)));
    }
    CHECK(seen == std::vector<int>{5, 6, 7, 5});
  }
}

TEST_CASE("simulate rules are checked") {
  CHECK_THROWS_WITH_AS(rules("[{ action: grow, address: 0 }]"), doctest::Contains("unknown action"), ConfigError);
  CHECK_THROWS_WITH_AS(rules("[{ action: increment, area: holding_registers, step: 0.5 }]"), doctest::Contains("whole numbers"), ConfigError);
  CHECK_THROWS_WITH_AS(rules("[{ action: increment, area: nowhere }]"), doctest::Contains("unknown area"), ConfigError);
  CHECK_THROWS_WITH_AS(rules("[{ action: increment, max: 70000 }]"), doctest::Contains("UINT"), ConfigError);
  CHECK_THROWS_WITH_AS(rules("[{ action: increment, address: 0, min: 5, max: 1 }]"), doctest::Contains("min must not"), ConfigError);
  CHECK_THROWS_WITH_AS(rules("[{ action: sequence, address: 0 }]"), doctest::Contains("needs values"), ConfigError);
  CHECK_THROWS_WITH_AS(rules("[{ action: toggle, address: 65535, count: 2 }]"), doctest::Contains("past its end"), ConfigError);
  CHECK_THROWS_WITH_AS(rules("[{ action: toggle, address: 0, every_ms: 1 }]"), doctest::Contains("every_ms"), ConfigError);
}

TEST_CASE("data_to_yaml writes non-zero runs and reads back") {
  Store store;
  store.set_hr(0, 1);
  store.set_hr(1, 2);
  store.set_hr(10, 65535);
  store.set_coil(7, true);
  std::string text = data_to_yaml(store.m);
  CHECK(text == "coils:\n  7: [1]\nholding_registers:\n  0: [1, 2]\n  10: [65535]\n");
  Store back;
  CHECK(apply_data(back.m, parse_data_text(text)) == "");
  CHECK(back.hr(1) == 2);
  CHECK(back.hr(10) == 65535);
  CHECK(back.coil(7));
  CHECK(data_to_yaml(back.m) == text);
}

TEST_CASE("a scenario's built-in server runs its simulate rules") {
  auto result = run_scenario(parse_scenario(R"(
name: counter
target: { type: builtin }
timeout_ms: 300
server:
  simulate:
    - { action: increment, address: 0, every_ms: 50 }
steps:
  - wait_ms: 280
  - request: { function: read_holding_registers, address: 0, count: 1 }
)"));
  REQUIRE(result.passed);
  REQUIRE(result.steps.size() == 2);
  REQUIRE(result.steps[1].result);
  auto v = result.steps[1].result->values.at(0).get<int>();
  CHECK(v >= 3);
  CHECK(v <= 7);
}

TEST_CASE("a scenario cannot keep values") {
  CHECK_THROWS_WITH_AS(parse_scenario("target: { type: builtin }\nserver: { persist: v.yaml }\nsteps: []"),
                       doctest::Contains("persist is for server files"), ConfigError);
}

TEST_CASE("the server host keeps values in its persist file") {
  auto dir = std::filesystem::temp_directory_path() / ("sekimori-persist-" + std::to_string(std::random_device{}()));
  std::filesystem::create_directories(dir);
  LogBuffer log;
  ServerHost host(log);
  auto cfg = parse_server_text("listen: { type: tcp, host: 127.0.0.1, port: 0 }\ndata: { holding_registers: { 0: [5] } }\npersist: state/values.yaml");

  REQUIRE(host.start(cfg, dir) == "");
  CHECK(host.write_memory("holding_registers", 3, {42, 0}) == "");
  CHECK(host.write_memory("holding_registers", 0, {0}) == "");  // a zero over an initial value
  CHECK(host.write_memory("coils", 2, {1}) == "");
  CHECK(host.write_memory("holding_registers", 5, {70000}) != "");  // does not fit UINT
  std::vector<nlohmann::json> v;
  CHECK(host.read_memory("holding_registers", 0, 5, v) == "");
  CHECK(v == std::vector<nlohmann::json>{0, 0, 0, 42, 0});
  CHECK(host.read_memory("nope", 0, 1, v) != "");
  host.stop();
  CHECK(std::filesystem::exists(dir / "state" / "values.yaml"));

  REQUIRE(host.start(cfg, dir) == "");
  CHECK(host.read_memory("holding_registers", 0, 4, v) == "");
  CHECK(v == std::vector<nlohmann::json>{0, 0, 0, 42});
  CHECK(host.read_memory("coils", 2, 1, v) == "");
  CHECK(v == std::vector<nlohmann::json>{1});
  host.stop();
  CHECK(host.read_memory("coils", 0, 1, v) != "");

  // A broken file stops the start instead of silently losing the values.
  std::ofstream(dir / "state" / "values.yaml") << "holding_registers: [";
  CHECK(host.start(cfg, dir) != "");
  std::filesystem::remove_all(dir);
}

TEST_CASE("a scenario's server section can be started as a server") {
  auto cfg = server_from_text(R"(
name: s
target: { type: builtin }
server:
  data: { holding_registers: { 0: [1, 2, 3] } }
  simulate: [ { action: random, address: 0, count: 10, every_ms: 10 } ]
steps: []
)");
  CHECK(cfg.listen.type == "tcp");
  CHECK(cfg.listen.host == "127.0.0.1");
  CHECK(cfg.listen.port == 502);
  CHECK(cfg.simulate.size() == 1);

  auto tcp = server_from_text("target: { type: tcp, host: 127.0.0.1, port: 1502 }\nserver: { unit: 3 }\nsteps: []");
  CHECK(tcp.listen.port == 1502);
  REQUIRE(dynamic_cast<const modbus::ServerConfig*>(tcp.options.get()));
  CHECK(dynamic_cast<const modbus::ServerConfig*>(tcp.options.get())->unit == 3);

  CHECK_THROWS_WITH_AS(server_from_text("target: { type: tcp, port: 502 }\nsteps: []"), doctest::Contains("no server"), ConfigError);
  CHECK(server_from_text("listen: { type: tcp, port: 1502 }").listen.port == 1502);  // a server file as before
}

TEST_CASE("fault rules with an area and addresses") {
  auto cfg = parse_server_text("faults: [ { action: no_response, area: coils, address: 5..9 }, { action: delay, address: 3 } ]");
  REQUIRE(cfg.faults.size() == 2);
  CHECK(*cfg.faults[0].area == "coils");
  CHECK(*cfg.faults[0].first == 5u);
  CHECK(*cfg.faults[0].last == 9u);
  CHECK(*cfg.faults[1].first == 3u);
  CHECK_FALSE(cfg.faults[1].last);
  CHECK_THROWS_WITH_AS(parse_server_text("faults: [ { action: delay, area: registers } ]"), doctest::Contains("unknown area"), ConfigError);
  CHECK_THROWS_WITH_AS(parse_server_text("faults: [ { action: delay, address: 9..5 } ]"), doctest::Contains("before the first"), ConfigError);
  CHECK_THROWS_WITH_AS(parse_server_text("faults: [ { action: delay, address: 1..x } ]"), doctest::Contains("first..last"), ConfigError);
  CHECK_THROWS_WITH_AS(parse_scenario("target: { type: builtin }\nsteps:\n  - faults: [ { action: delay, area: nope } ]\n    wait_ms: 1"),
                       doctest::Contains("unknown area"), ConfigError);
}
