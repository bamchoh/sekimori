#pragma once
// Settings read from YAML files: where to connect or listen, the built-in server, fault rules.
// Protocol-neutral: a protocol reads its own keys (protocol::Protocol).
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "../fault.hpp"
#include "../protocol/protocol.hpp"
#include "../transport/serial.hpp"
#include "../yaml_util.hpp"
#include "link.hpp"
#include "simulate.hpp"

namespace sekimori::scenario {

using sekimori::ConfigError;

struct Endpoint {
  std::string type = "tcp";  // tcp | udp | serial | builtin
  std::string host = "127.0.0.1";
  std::uint16_t port = 502;
  transport::SerialSettings serial;
};

// `data:` — area: { address: [values] }. Checked against the areas when the config is read.
struct InitialData {
  std::string area;
  std::uint32_t address = 0;
  std::vector<nlohmann::json> values;
};

struct ServerConfig {
  const protocol::Protocol* protocol = &protocol::default_protocol();
  protocol::OptionsPtr options;  // the protocol's own keys (Modbus: unit)
  Endpoint listen;
  std::vector<InitialData> data;
  std::vector<FaultRule> faults;
  std::vector<SimRule> simulate;
  std::vector<LinkRule> links;

  // The areas the server holds (from the protocol and its options).
  std::vector<protocol::AreaInfo> areas() const;
};

// The protocol named by `protocol:` (default modbus-tcp). Throws ConfigError.
const protocol::Protocol& parse_protocol(const YAML::Node& node);
// A target or listen map. The type must be one of the protocol's transports (or builtin);
// without a type it is tcp when the protocol runs over TCP, else the protocol's first transport.
Endpoint parse_endpoint(const YAML::Node& node, const protocol::Protocol& protocol);
std::vector<FaultRule> parse_faults(const YAML::Node& node, const protocol::Protocol& protocol);
// Fails when a rule names an area (or tag) the server does not have.
void check_fault_areas(const YAML::Node& node, const std::vector<FaultRule>& rules,
                       const std::vector<protocol::AreaInfo>& areas);
ServerConfig parse_server(const YAML::Node& node, const protocol::Protocol& default_protocol);
std::vector<InitialData> parse_data(const YAML::Node& node);
std::vector<SimRule> parse_simulate(const YAML::Node& node);
std::vector<LinkRule> parse_links(const YAML::Node& node, const protocol::Protocol& protocol);

// Puts `data` into memory. Returns an error ("" when all fit).
std::string apply_data(protocol::Memory& memory, const std::vector<InitialData>& data);

// A whole server file (for "Start as server").
ServerConfig parse_server_text(const std::string& yaml);
// A fault list on its own (for the HTTP API), for a server of this protocol.
std::vector<FaultRule> parse_faults_text(const std::string& yaml, const protocol::Protocol& protocol,
                                         const std::vector<protocol::AreaInfo>& areas);

}  // namespace sekimori::scenario
