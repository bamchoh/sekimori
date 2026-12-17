#pragma once
// Scenarios: a list of requests, each with the response it should get, read from YAML.
// Running one gives a verdict (pass / fail) per step and for the whole.
// The keys below are common to every protocol except `unit` (Modbus's own) and what goes in a
// step's `request:` (each protocol reads it: protocol::Protocol::parse_request).
//
//   name: read and timeout
//   protocol: modbus-tcp
//   target: { type: builtin }     # or tcp / udp / serial: a real device
//   unit: 1
//   timeout_ms: 300
//   server:                       # the built-in server (optional for real devices)
//     data: { holding_registers: { 0: [1, 2, 3] } }
//   steps:
//     - name: normal read
//       request: { function: read_holding_registers, address: 0, count: 3 }
//       expect: { status: ok, values: [1, 2, 3], max_ms: 100 }
//     - name: server does not answer
//       faults: [ { action: no_response } ]
//       request: { function: read_holding_registers, address: 0, count: 1 }
//       expect: { status: timeout }
#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "../log.hpp"
#include "../protocol/protocol.hpp"
#include "config.hpp"

namespace sekimori::scenario {

struct Expect {
  std::optional<protocol::Status> status;  // default: ok
  std::optional<std::uint32_t> exc_code;
  std::optional<std::vector<nlohmann::json>> values;  // numbers (bits as 0/1)
  std::optional<Bytes> response;                      // the whole response as sent on the line
  std::optional<double> max_ms;
  std::optional<double> min_ms;
};

struct Step {
  std::string name;
  int line = 0;  // where it is in the file
  int wait_ms = 0;
  bool reconnect = false;
  protocol::RequestPtr request;  // null: no request in this step
  std::optional<std::vector<FaultRule>> faults;  // for this step only
  Expect expect;
  int repeat = 1;
};

struct Scenario {
  std::string name;
  std::string description;
  const protocol::Protocol* protocol = &protocol::default_protocol();
  protocol::OptionsPtr client_options;  // the protocol's own keys (Modbus: unit)
  Endpoint target;
  int timeout_ms = 1000;
  std::optional<ServerConfig> server;
  std::vector<Step> steps;
};

// Throws ConfigError.
Scenario parse_scenario(const std::string& yaml);

// The server to start for "Start as server" / `serve --server`: a server file, or the
// `server:` section of a scenario. A scenario's server listens where its target points,
// or on 127.0.0.1:502 when the target is the built-in server (no port).
// True when the text is a server file (a map with neither steps nor target), not a scenario.
// Text that is not YAML counts as a scenario, so its error is a scenario's.
bool is_server_text(const std::string& yaml);
ServerConfig server_from_text(const std::string& yaml);

struct StepResult {
  std::string name;
  int index = 0;      // 1-based step number
  int iteration = 0;  // 1-based, for repeat
  bool passed = false;
  std::vector<std::string> reasons;  // why it failed
  std::optional<protocol::Result> result;
};

struct RunResult {
  std::string name;
  bool passed = false;
  std::string error;  // set when the run could not start or stopped early
  std::vector<StepResult> steps;
  std::vector<LogEntry> log;
  double elapsed_ms = 0;
};

struct RunOptions {
  LogSink log;                                      // each log entry as it happens
  std::function<void(const StepResult&)> on_step;  // each step result as it is judged
  const std::atomic<bool>* cancel = nullptr;        // stops the run between requests
};

// Runs a scenario to the end (or until cancelled).
RunResult run_scenario(const Scenario& scenario, const RunOptions& options = {});

nlohmann::json to_json(const RunResult& r);
nlohmann::json to_json(const StepResult& s);
nlohmann::json to_json(const LogEntry& e);
std::string to_text(const RunResult& r);

}  // namespace sekimori::scenario
