#include "config.hpp"

#include <yaml-cpp/yaml.h>

#include "../modbus/pdu.hpp"
#include "yaml_util.hpp"

namespace sekimori::scenario {

using namespace yaml_util;

Endpoint parse_endpoint(const YAML::Node& node) {
  if (!node.IsMap()) fail(node, "endpoint must be a map (type, host, port, ...)");
  check_keys(node, {"type", "host", "port", "baud_rate", "data_bits", "parity", "stop_bits"});
  Endpoint ep;
  if (node["type"]) ep.type = text(node["type"], "type");
  if (ep.type != "tcp" && ep.type != "udp" && ep.type != "serial" && ep.type != "builtin") {
    fail(node["type"], "type must be tcp, udp, serial or builtin");
  }
  if (ep.type == "serial") {
    if (!node["port"]) fail(node, "serial needs port (COM3, /dev/ttyUSB0, ...)");
    ep.serial.port = text(node["port"], "port");
    if (node["baud_rate"]) ep.serial.baud_rate = static_cast<unsigned>(integer_in(node["baud_rate"], "baud_rate", 50, 4000000));
    if (node["data_bits"]) ep.serial.data_bits = static_cast<unsigned>(integer_in(node["data_bits"], "data_bits", 7, 8));
    if (node["stop_bits"]) ep.serial.stop_bits = static_cast<unsigned>(integer_in(node["stop_bits"], "stop_bits", 1, 2));
    if (node["parity"]) {
      std::string p = text(node["parity"], "parity");
      if (p == "none") ep.serial.parity = transport::Parity::None;
      else if (p == "odd") ep.serial.parity = transport::Parity::Odd;
      else if (p == "even") ep.serial.parity = transport::Parity::Even;
      else fail(node["parity"], "parity must be none, odd or even");
    }
    return ep;
  }
  if (node["host"]) ep.host = text(node["host"], "host");
  if (node["port"]) ep.port = static_cast<std::uint16_t>(integer_in(node["port"], "port", 0, 65535));
  return ep;
}

std::vector<FaultRule> parse_faults(const YAML::Node& node) {
  std::vector<FaultRule> rules;
  if (!node || node.IsNull()) return rules;
  YAML::Node list = node;
  if (node.IsMap()) {
    list = YAML::Node(YAML::NodeType::Sequence);
    list.push_back(node);
  }
  if (!list.IsSequence()) fail(node, "faults must be a list");
  for (const auto& n : list) {
    if (!n.IsMap()) fail(n, "a fault must be a map with an action");
    check_keys(n, {"action", "function", "unit", "skip", "count", "probability", "delay_ms", "exception_code", "offset",
                   "xor", "length", "data", "split_at", "split_delay_ms"});
    if (!n["action"]) fail(n, "a fault needs an action");
    FaultRule r;
    auto action = parse_fault_action(text(n["action"], "action"));
    if (!action) {
      fail(n["action"], "unknown action \"" + n["action"].Scalar() +
                            "\" (delay, no_response, exception, corrupt, truncate, bad_checksum, wrong_transaction_id, "
                            "wrong_unit, wrong_function, garbage, duplicate, split, disconnect, close_after_reply)");
    }
    r.action = *action;
    if (n["function"]) {
      auto f = modbus::parse_function(text(n["function"], "function"));
      if (!f) fail(n["function"], "unknown function \"" + n["function"].Scalar() + "\"");
      r.function = *f;
    }
    if (n["unit"]) r.unit = static_cast<std::uint8_t>(integer_in(n["unit"], "unit", 0, 255));
    if (n["skip"]) r.skip = static_cast<int>(integer_in(n["skip"], "skip", 0, 1000000));
    if (n["count"]) r.count = static_cast<int>(integer_in(n["count"], "count", -1, 1000000));
    if (n["probability"]) {
      try {
        r.probability = n["probability"].as<double>();
      } catch (const std::exception&) {
        fail(n["probability"], "probability must be a number 0..1");
      }
      if (r.probability < 0 || r.probability > 1) fail(n["probability"], "probability must be 0..1");
    }
    if (n["delay_ms"]) r.delay_ms = static_cast<int>(integer_in(n["delay_ms"], "delay_ms", 0, 3600000));
    if (n["exception_code"]) r.exception_code = static_cast<std::uint8_t>(integer_in(n["exception_code"], "exception_code", 0, 255));
    if (n["offset"]) r.offset = static_cast<int>(integer_in(n["offset"], "offset", -260, 260));
    if (n["xor"]) r.xor_mask = static_cast<std::uint8_t>(integer_in(n["xor"], "xor", 1, 255));
    if (n["length"]) r.length = static_cast<int>(integer_in(n["length"], "length", 0, 260));
    if (n["data"]) {
      auto bytes = parse_hex(text(n["data"], "data"));
      if (!bytes) fail(n["data"], "data must be hex bytes (\"01 02 FF\")");
      r.data = *bytes;
    }
    if (n["split_at"]) r.split_at = static_cast<int>(integer_in(n["split_at"], "split_at", 0, 260));
    if (n["split_delay_ms"]) r.split_delay_ms = static_cast<int>(integer_in(n["split_delay_ms"], "split_delay_ms", 0, 3600000));
    if (r.action == FaultAction::Garbage && r.data.empty()) fail(n, "garbage needs data");
    rules.push_back(std::move(r));
  }
  return rules;
}

ServerConfig parse_server(const YAML::Node& node, modbus::Mode default_mode) {
  ServerConfig sc;
  sc.mode = default_mode;
  if (!node || node.IsNull()) return sc;
  if (!node.IsMap()) fail(node, "server must be a map");
  check_keys(node, {"protocol", "listen", "unit", "data", "faults"});
  if (node["protocol"]) {
    auto m = modbus::parse_mode(text(node["protocol"], "protocol"));
    if (!m) fail(node["protocol"], "protocol must be modbus-tcp or modbus-rtu");
    sc.mode = *m;
  }
  if (node["listen"]) sc.listen = parse_endpoint(node["listen"]);
  if (node["unit"]) sc.unit = static_cast<std::uint8_t>(integer_in(node["unit"], "unit", 0, 255));
  if (const auto& data = node["data"]) {
    if (!data.IsMap()) fail(data, "data must be a map of areas");
    for (const auto& area : data) {
      std::string name = area.first.as<std::string>();
      if (name != "coils" && name != "discrete_inputs" && name != "holding_registers" && name != "input_registers") {
        fail(area.first, "unknown area \"" + name + "\" (coils, discrete_inputs, holding_registers, input_registers)");
      }
      if (!area.second.IsMap()) fail(area.second, name + " must map addresses to values (0: [1, 2, 3])");
      for (const auto& entry : area.second) {
        InitialData d;
        d.area = name;
        d.address = static_cast<std::uint16_t>(integer_in(entry.first, "address", 0, 65535));
        if (entry.second.IsSequence()) {
          for (const auto& v : entry.second) d.values.push_back(word_value(v));
        } else {
          d.values.push_back(word_value(entry.second));
        }
        if (d.address + d.values.size() > 65536) fail(entry.first, "values run past address 65535");
        sc.data.push_back(std::move(d));
      }
    }
  }
  sc.faults = parse_faults(node["faults"]);
  return sc;
}

ServerConfig parse_server_text(const std::string& yaml) {
  auto root = load_yaml(yaml);
  try {
    return parse_server(root, modbus::Mode::Tcp);
  } catch (const YAML::Exception& e) {
    throw ConfigError("line " + std::to_string(e.mark.line + 1) + ": " + e.msg);
  }
}

std::vector<FaultRule> parse_faults_text(const std::string& yaml) {
  auto root = load_yaml(yaml);
  try {
    if (root.IsMap() && root["faults"]) return parse_faults(root["faults"]);
    return parse_faults(root);
  } catch (const YAML::Exception& e) {
    throw ConfigError("line " + std::to_string(e.mark.line + 1) + ": " + e.msg);
  }
}

}  // namespace sekimori::scenario
