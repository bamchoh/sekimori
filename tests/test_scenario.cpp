#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "scenario/scenario.hpp"

using namespace sekimori;
using namespace sekimori::scenario;

static std::string read(const std::string& name) {
  std::ifstream in(std::filesystem::path(SEKIMORI_EXAMPLES_DIR) / name);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

static RunResult run_text(const std::string& yaml) { return run_scenario(parse_scenario(yaml)); }

static std::string failures(const RunResult& r) {
  std::string out = r.error;
  for (const auto& s : r.steps) {
    for (const auto& reason : s.reasons) out += "\n" + s.name + ": " + reason;
  }
  return out;
}

TEST_CASE("the example scenarios pass") {
  for (const char* name : {"modbus-tcp-builtin.yaml", "modbus-rtu-builtin.yaml", "modbus-tcp-network.yaml"}) {
    CAPTURE(name);
    auto r = run_text(read(name));
    INFO(failures(r));
    CHECK(r.passed);
  }
}

TEST_CASE("a wrong expectation fails the step and says why") {
  auto r = run_text(R"(
target: { type: builtin }
server: { data: { holding_registers: { 0: 5 } } }
steps:
  - request: { function: read_holding_registers, address: 0, count: 1 }
    expect: { values: [6] }
  - request: { function: read_holding_registers, address: 0, count: 1 }
    expect: { status: timeout }
)");
  CHECK_FALSE(r.passed);
  REQUIRE(r.steps.size() == 2);
  CHECK_FALSE(r.steps[0].passed);
  CHECK(r.steps[0].reasons.at(0) == "values [5], expected [6]");
  CHECK(r.steps[1].reasons.at(0).find("status is ok, expected timeout") == 0);
}

TEST_CASE("a late RTU response does not answer the next request") {
  auto r = run_text(R"(
protocol: modbus-rtu
target: { type: builtin }
timeout_ms: 100
server: { data: { holding_registers: { 0: [1, 2] } } }
steps:
  - name: late
    faults: [ { action: delay, delay_ms: 250 } ]
    request: { function: read_holding_registers, address: 0, count: 1 }
    expect: { status: timeout }
  - name: next one gets its own response
    request: { function: read_holding_registers, address: 1, count: 1 }
    expect: { values: [2] }
  - wait_ms: 300
  - name: and the one after the late response arrived
    request: { function: read_holding_registers, address: 0, count: 2 }
    expect: { values: [1, 2] }
)");
  INFO(failures(r));
  CHECK(r.passed);
}

TEST_CASE("Modbus TCP over UDP with a real socket") {
  auto r = run_text(R"(
target: { type: udp, host: 127.0.0.1, port: 15021 }
timeout_ms: 300
server: { data: { input_registers: { 7: 77 } } }
steps:
  - request: { function: read_input_registers, address: 7, count: 1 }
    expect: { values: [77] }
  - faults: [ { action: no_response } ]
    request: { function: read_input_registers, address: 7, count: 1 }
    expect: { status: timeout }
  - request: { function: read_input_registers, address: 7, count: 1 }
    expect: { values: [77] }
)");
  INFO(failures(r));
  CHECK(r.passed);
}

TEST_CASE("cannot connect is a run error, not a pass") {
  auto r = run_text(R"(
target: { type: tcp, host: 127.0.0.1, port: 1 }
timeout_ms: 200
steps:
  - request: { function: read_holding_registers, address: 0, count: 1 }
)");
  CHECK_FALSE(r.passed);
  CHECK_FALSE(r.error.empty());
}

TEST_CASE("mistakes in a scenario say which line") {
  auto error_of = [](const std::string& yaml) {
    try {
      parse_scenario(yaml);
    } catch (const ConfigError& e) {
      return std::string(e.what());
    }
    return std::string("no error");
  };
  CHECK(error_of("target: { type: builtin }\nsteps:\n  - request: { function: nope }\n") ==
        "line 3: unknown function \"nope\"");
  CHECK(error_of("target: { type: builtin }\nsteps:\n  - request: { function: 3, adress: 1 }\n").find("line 3: unknown key \"adress\"") == 0);
  CHECK(error_of("target: { type: tcp }\nsteps:\n  - faults: [ { action: no_response } ]\n    request: { function: 3 }\n")
            .find("faults need the built-in server") != std::string::npos);
  CHECK(error_of("target: { type: builtin }\nsteps:\n  - faults: [ { action: explode } ]\n    request: { function: 3 }\n")
            .find("line 3: unknown action \"explode\"") == 0);
  CHECK(error_of("steps: [ ]\n").find("target is missing") != std::string::npos);
  CHECK(error_of("target: [ oops\n").find("line ") == 0);
  CHECK(error_of("target: { type: builtin }\nsteps:\n  - request: { function: 3, address: 010 }\n") == "no error");
}

TEST_CASE("JSON output has the verdicts and the bytes") {
  auto r = run_text(R"(
name: json
target: { type: builtin }
server: { data: { holding_registers: { 0: 9 } } }
steps:
  - request: { function: read_holding_registers, address: 0, count: 1 }
    expect: { values: [9] }
)");
  auto j = to_json(r);
  CHECK(j["passed"] == true);
  CHECK(j["summary"]["passed"] == 1);
  CHECK(j["steps"][0]["status"] == "ok");
  CHECK(j["steps"][0]["values"][0] == 9);
  CHECK(j["steps"][0]["request"] == "00 01 00 00 00 06 01 03 00 00 00 01");
  CHECK(j["log"].size() > 0);
}

TEST_CASE("an endpoint must be one the protocol runs over") {
  auto server_error = [](const std::string& yaml) {
    try {
      server_from_text(yaml);
    } catch (const ConfigError& e) {
      return std::string(e.what());
    }
    return std::string("no error");
  };
  CHECK(server_error("protocol: modbus-tcp\nlisten: { type: serial, port: COM3 }\n")
            .find("Modbus TCP does not run over serial (it runs over tcp, udp)") != std::string::npos);
  CHECK(server_error("protocol: modbus-tcp\nlisten: { type: udp, port: 1502 }\n") == "no error");
  CHECK(server_error("protocol: modbus-rtu\nlisten: { type: serial, port: COM3 }\n") == "no error");
  CHECK(server_error("protocol: modbus-rtu\nlisten: { type: tcp, host: 0.0.0.0 }\n") == "no error");
  CHECK(server_error("protocol: modbus-rtu\nlisten: { type: serial }\n").find("serial needs port") != std::string::npos);

  auto scenario_error = [](const std::string& yaml) {
    try {
      parse_scenario(yaml);
    } catch (const ConfigError& e) {
      return std::string(e.what());
    }
    return std::string("no error");
  };
  CHECK(scenario_error("protocol: modbus-tcp\ntarget: { type: serial, port: COM3 }\nsteps: [ ]\n").find("does not run over serial") !=
        std::string::npos);
  CHECK(scenario_error("protocol: modbus-tcp\ntarget: { type: builtin }\nsteps: [ ]\n") == "no error");
}
