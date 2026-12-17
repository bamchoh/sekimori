#pragma once
// Settings read from YAML files: where to connect or listen, the built-in server, fault rules.
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "../fault.hpp"
#include "../modbus/frame.hpp"
#include "../transport/serial.hpp"
#include "simulate.hpp"

namespace YAML {
class Node;
}

namespace sekimori::scenario {

// A mistake in a file. The message says where ("line 12: ...").
class ConfigError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct Endpoint {
  std::string type = "tcp";  // tcp | udp | serial | builtin
  std::string host = "127.0.0.1";
  std::uint16_t port = 502;
  transport::SerialSettings serial;
};

struct InitialData {
  std::string area;  // coils | discrete_inputs | holding_registers | input_registers
  std::uint16_t address = 0;
  std::vector<std::uint16_t> values;
};

struct ServerConfig {
  modbus::Mode mode = modbus::Mode::Tcp;
  Endpoint listen;
  std::optional<std::uint8_t> unit;
  std::vector<InitialData> data;
  std::vector<FaultRule> faults;
  std::vector<SimRule> simulate;
  // Where the values are kept between runs ("" = not kept). Relative to the workspace.
  std::string persist;
};

Endpoint parse_endpoint(const YAML::Node& node);
std::vector<FaultRule> parse_faults(const YAML::Node& node);
ServerConfig parse_server(const YAML::Node& node, modbus::Mode default_mode);
std::vector<InitialData> parse_data(const YAML::Node& node);
std::vector<SimRule> parse_simulate(const YAML::Node& node);

// The values of a store as the YAML of `data:` (non-zero runs only), and back.
std::string data_to_yaml(modbus::DataStore& store);
std::vector<InitialData> parse_data_text(const std::string& yaml);

// A whole server file (for `sekimori serve`).
ServerConfig parse_server_text(const std::string& yaml);
// A fault list on its own (for the HTTP API).
std::vector<FaultRule> parse_faults_text(const std::string& yaml);

}  // namespace sekimori::scenario
