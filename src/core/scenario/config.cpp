#include "config.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

#include <yaml-cpp/yaml.h>

namespace sekimori::scenario {

using namespace yaml_util;

std::vector<protocol::AreaInfo> ServerConfig::areas() const {
  if (!options) return protocol->areas(*protocol->parse_server_options(YAML::Node()));
  return protocol->areas(*options);
}

const protocol::Protocol& parse_protocol(const YAML::Node& node) {
  if (!node) return protocol::default_protocol();
  const auto* p = protocol::find(text(node, "protocol"));
  if (!p) fail(node, "unknown protocol \"{0}\" ({1})", node.Scalar(), protocol::protocol_names());
  return *p;
}

namespace {
std::string join(const std::vector<std::string>& items) {
  std::string out;
  for (const auto& i : items) out += (out.empty() ? "" : ", ") + i;
  return out;
}
bool runs_over(const protocol::Protocol& protocol, const std::string& type) {
  auto t = protocol.transports();
  return std::find(t.begin(), t.end(), type) != t.end();
}
}  // namespace

Endpoint parse_endpoint(const YAML::Node& node, const protocol::Protocol& protocol) {
  if (!node.IsMap()) fail(node, "endpoint must be a map (type, host, port, ...)");
  check_keys(node, {"type", "host", "port", "baud_rate", "data_bits", "parity", "stop_bits"});
  Endpoint ep;
  ep.port = protocol.default_port();
  if (node["type"]) {
    ep.type = text(node["type"], "type");
  } else if (!runs_over(protocol, "tcp") && !protocol.transports().empty()) {
    ep.type = protocol.transports().front();
  }
  if (ep.type != "tcp" && ep.type != "udp" && ep.type != "serial" && ep.type != "builtin") {
    fail(node["type"], "type must be tcp, udp, serial or builtin");
  }
  if (ep.type != "builtin" && !runs_over(protocol, ep.type)) {
    fail(node["type"] ? node["type"] : node, "{0} does not run over {1} (it runs over {2})", protocol.title(), ep.type,
         join(protocol.transports()));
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

namespace {
// `address: 100` or `address: 100..110` (both ends included).
void parse_fault_address(const YAML::Node& node, FaultRule& r) {
  if (node.IsScalar()) {
    const std::string& s = node.Scalar();
    auto dots = s.find("..");
    if (dots != std::string::npos) {
      auto number = [&](const std::string& part) -> std::uint32_t {
        try {
          std::size_t used = 0;
          unsigned long long v = std::stoull(part, &used, 0);
          if (used == part.size() && v <= 4294967295ULL && !part.empty() && part[0] != '-') return static_cast<std::uint32_t>(v);
        } catch (const std::exception&) {
        }
        fail(node, "address must be a number or first..last (100..110), got \"{0}\"", s);
      };
      r.first = number(s.substr(0, dots));
      r.last = number(s.substr(dots + 2));
      if (*r.last < *r.first) fail(node, "address {0}: the last address is before the first", s);
      return;
    }
  }
  r.first = static_cast<std::uint32_t>(integer_in(node, "address", 0, 4294967295LL));
}
}  // namespace

void check_fault_areas(const YAML::Node& node, const std::vector<FaultRule>& rules,
                       const std::vector<protocol::AreaInfo>& areas) {
  for (const auto& r : rules) {
    if (!r.area) continue;
    bool found = false;
    std::string names;
    for (const auto& a : areas) {
      found = found || a.name == *r.area;
      names += (names.empty() ? "" : ", ") + a.name;
    }
    if (!found) fail(node, "unknown area \"{0}\" ({1})", *r.area, names);
  }
}

std::vector<FaultRule> parse_faults(const YAML::Node& node, const protocol::Protocol& proto) {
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
    check_keys(n, {"action", "function", "unit", "area", "address", "skip", "count", "probability", "delay_ms", "exception_code", "offset",
                   "xor", "length", "data", "split_at", "split_delay_ms"});
    if (!n["action"]) fail(n, "a fault needs an action");
    FaultRule r;
    auto action = parse_fault_action(text(n["action"], "action"));
    if (!action) {
      fail(n["action"],
           "unknown action \"{0}\" (delay, no_response, exception, corrupt, truncate, bad_checksum, "
           "wrong_transaction_id, wrong_unit, wrong_function, garbage, duplicate, split, disconnect, close_after_reply)",
           n["action"].Scalar());
    }
    r.action = *action;
    if (!proto.supports(r.action)) {
      fail(n["action"], "{0} does not support the fault {1}", proto.title(), n["action"].Scalar());
    }
    if (n["function"]) {
      auto f = proto.parse_function(text(n["function"], "function"));
      if (!f) fail(n["function"], "unknown function \"{0}\"", n["function"].Scalar());
      r.function = *f;
    }
    if (n["unit"]) r.unit = static_cast<std::uint32_t>(integer_in(n["unit"], "unit", 0, 4294967295LL));
    if (n["area"]) {
      r.area = text(n["area"], "area");
      if (r.area->empty()) fail(n["area"], "area must be a name");
    }
    if (n["address"]) parse_fault_address(n["address"], r);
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
    if (n["exception_code"]) r.exc_code = static_cast<std::uint32_t>(integer_in(n["exception_code"], "exception_code", 0, 4294967295LL));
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

namespace {

// Data, simulate rules and links must fit the areas the server has.
void check_server(const YAML::Node& node, const ServerConfig& sc) {
  auto areas = sc.areas();
  auto find = [&](const std::string& name) -> const protocol::AreaInfo* {
    for (const auto& a : areas) {
      if (a.name == name) return &a;
    }
    return nullptr;
  };
  auto names = [&] {
    std::string out;
    for (const auto& a : areas) out += (out.empty() ? "" : ", ") + a.name;
    return out;
  };
  check_fault_areas(node["faults"], sc.faults, areas);
  for (const auto& d : sc.data) {
    const auto* a = find(d.area);
    if (!a) fail(node["data"], "unknown area \"{0}\" ({1})", d.area, names());
    if (static_cast<std::uint64_t>(d.address) + d.values.size() > a->size) {
      fail(node["data"], "{0} has {1} values; {2} values from {3} run past its end", a->name, a->size, d.values.size(), d.address);
    }
    protocol::Memory one({{a->name, a->type, 1}});
    for (const auto& v : d.values) {
      std::string err = one.set_json(0, 0, v);
      if (!err.empty()) fail_text(node["data"], err);
    }
  }
  auto check_if = [&](const char* key, const SimRule& r) {
    if (!r.only_if) return;
    const auto* a = find(r.only_if->area);
    if (!a) fail(node[key], "unknown area \"{0}\" ({1})", r.only_if->area, names());
    std::string err = check_condition(*r.only_if, *a);
    if (!err.empty()) fail_text(node[key], err);
  };
  for (const auto& r : sc.simulate) {
    check_if("simulate", r);
    const auto* a = find(r.area);
    if (!a) fail(node["simulate"], "unknown area \"{0}\" ({1})", r.area, names());
    std::string err = check_sim_rule(r, *a);
    if (!err.empty()) fail_text(node["simulate"], err);
  }
  for (const auto& r : sc.links) {
    check_if("links", r.change);
    if (areas.empty()) fail(node["links"], "unknown area \"{0}\" ({1})", r.change.area, names());
    const auto* from = link_has_source(r) ? find(r.from) : &areas.front();
    if (!from) fail(node["links"], "unknown area \"{0}\" ({1})", r.from, names());
    const auto* to = find(r.change.area);
    if (!to) fail(node["links"], "unknown area \"{0}\" ({1})", r.change.area, names());
    std::string err = check_link_rule(r, *from, *to);
    if (!err.empty()) fail_text(node["links"], err);
  }
}

}  // namespace

ServerConfig parse_server(const YAML::Node& node, const protocol::Protocol& default_protocol) {
  ServerConfig sc;
  sc.protocol = &default_protocol;
  if (node && !node.IsNull() && !node.IsMap()) fail(node, "server must be a map");
  if (node && node.IsMap() && node["protocol"]) sc.protocol = &parse_protocol(node["protocol"]);
  if (!node || node.IsNull()) {
    sc.options = sc.protocol->parse_server_options(YAML::Node());
    return sc;
  }
  std::vector<std::string> keys{"protocol", "listen", "data", "faults", "simulate", "links"};
  for (const auto& k : sc.protocol->server_keys()) keys.push_back(k);
  check_keys(node, keys);
  sc.options = sc.protocol->parse_server_options(node);
  sc.listen.port = sc.protocol->default_port();
  if (node["listen"]) {
    sc.listen = parse_endpoint(node["listen"], *sc.protocol);
  } else if (!runs_over(*sc.protocol, sc.listen.type) && runs_over(*sc.protocol, "udp")) {
    sc.listen.type = "udp";  // a UDP-only protocol (BACnet/IP)
  } else if (!runs_over(*sc.protocol, sc.listen.type)) {
    fail(node, "listen is missing ({0} runs over {1})", sc.protocol->title(), join(sc.protocol->transports()));
  }
  sc.data = parse_data(node["data"]);
  sc.faults = parse_faults(node["faults"], *sc.protocol);
  sc.simulate = parse_simulate(node["simulate"]);
  sc.links = parse_links(node["links"], *sc.protocol);
  check_server(node, sc);
  return sc;
}

std::vector<InitialData> parse_data(const YAML::Node& data) {
  std::vector<InitialData> out;
  if (data && !data.IsNull()) {
    if (!data.IsMap()) fail(data, "data must be a map of areas");
    for (const auto& area : data) {
      std::string name = area.first.as<std::string>();
      // A tag with one value may be written as `Counter: 5`.
      if (area.second.IsScalar() || area.second.IsSequence()) {
        InitialData d;
        d.area = name;
        d.values = number_list(area.second);
        out.push_back(std::move(d));
        continue;
      }
      if (!area.second.IsMap()) fail(area.second, "{0} must map addresses to values (0: [1, 2, 3])", name);
      for (const auto& entry : area.second) {
        InitialData d;
        d.area = name;
        d.address = static_cast<std::uint32_t>(integer_in(entry.first, "address", 0, 4294967295LL));
        d.values = number_list(entry.second);
        out.push_back(std::move(d));
      }
    }
  }
  return out;
}

namespace {
Condition parse_condition(const YAML::Node& n) {
  if (!n.IsMap()) fail(n, "if must be a map: {0}", "{ address: 100, not: 100 }");
  check_keys(n, {"area", "address", "bit", "equals", "not", "below", "above"});
  Condition c;
  if (n["area"]) c.area = text(n["area"], "area");
  if (n["address"]) c.address = static_cast<std::uint32_t>(integer_in(n["address"], "address", 0, 4294967295LL));
  if (n["bit"]) c.bit = static_cast<int>(integer_in(n["bit"], "bit", 0, 63));
  const std::pair<const char*, Compare> kinds[] = {
      {"equals", Compare::Equals}, {"not", Compare::Not}, {"below", Compare::Below}, {"above", Compare::Above}};
  int found = 0;
  for (const auto& [key, compare] : kinds) {
    if (!n[key]) continue;
    ++found;
    c.compare = compare;
    c.value = number_value(n[key]);
  }
  if (found != 1) fail(n, "if needs one of equals, not, below, above");
  return c;
}

// What a simulate rule and a link share: which addresses change, and how.
void parse_change(const YAML::Node& n, SimRule& r) {
  if (n["area"]) r.area = text(n["area"], "area");
  if (n["address"]) r.address = static_cast<std::uint32_t>(integer_in(n["address"], "address", 0, 4294967295LL));
  if (n["count"]) r.count = static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, 16777216));
  if (n["step"]) {
    r.step = number_value(n["step"]).get<double>();
    if (!(r.step > 0)) fail(n["step"], "step must be more than 0");
  }
  if (n["min"]) r.min = number_value(n["min"]).get<double>();
  if (n["max"]) r.max = number_value(n["max"]).get<double>();
  if (n["wrap"]) {
    try {
      r.wrap = n["wrap"].as<bool>();
    } catch (const std::exception&) {
      fail(n["wrap"], "wrap must be true or false");
    }
  }
  if (n["if"]) r.only_if = parse_condition(n["if"]);
  if (const auto& v = n["values"]) {
    for (const auto& x : number_list(v)) r.values.push_back(x.get<double>());
  }
}
}  // namespace

std::vector<SimRule> parse_simulate(const YAML::Node& node) {
  std::vector<SimRule> rules;
  if (!node || node.IsNull()) return rules;
  if (!node.IsSequence()) fail(node, "simulate must be a list");
  for (const auto& n : node) {
    if (!n.IsMap()) fail(n, "a simulate rule must be a map with an action");
    check_keys(n, {"action", "area", "address", "count", "every_ms", "step", "min", "max", "wrap", "values", "if"});
    if (!n["action"]) fail(n, "a simulate rule needs an action");
    SimRule r;
    auto action = parse_sim_action(text(n["action"], "action"));
    if (!action) fail(n["action"], "unknown action \"{0}\" (increment, decrement, toggle, random, sequence)", n["action"].Scalar());
    r.action = *action;
    if (n["every_ms"]) r.every_ms = static_cast<int>(integer_in(n["every_ms"], "every_ms", 10, 86400000));
    parse_change(n, r);
    if (r.action == SimAction::Sequence && r.values.empty()) fail(n, "sequence needs values");
    rules.push_back(std::move(r));
  }
  return rules;
}

std::vector<LinkRule> parse_links(const YAML::Node& node, const protocol::Protocol& proto) {
  std::vector<LinkRule> rules;
  if (!node || node.IsNull()) return rules;
  if (!node.IsSequence()) fail(node, "links must be a list");
  for (const auto& n : node) {
    if (!n.IsMap()) fail(n, "a link must be a map with an action");
    check_keys(n, {"when", "from", "from_address", "from_bit", "from_value", "for_ms", "function", "action", "area", "address", "bit", "count", "value", "delay_ms", "step", "min", "max", "wrap", "values", "if"});
    if (!n["action"]) fail(n, "a link needs an action");
    LinkRule r;
    const std::string action = text(n["action"], "action");
    if (action == "set") {
      r.action = LinkAction::Set;
    } else if (action == "copy") {
      r.action = LinkAction::Copy;
    } else if (auto a = parse_sim_action(action)) {
      r.action = LinkAction::Change;
      r.change.action = *a;
    } else {
      fail(n["action"], "unknown action \"{0}\" (set, copy, increment, decrement, toggle, random, sequence)", action);
    }
    if (n["when"]) {
      auto when = parse_link_when(text(n["when"], "when"));
      if (!when) fail(n["when"], "unknown when \"{0}\" ({1})", n["when"].Scalar(), link_when_names());
      r.when = *when;
    }
    if (n["from"]) r.from = text(n["from"], "from");
    if (n["from_address"]) {
      r.from_address = static_cast<std::uint32_t>(integer_in(n["from_address"], "from_address", 0, 4294967295LL));
    }
    if (n["from_bit"]) r.from_bit = static_cast<int>(integer_in(n["from_bit"], "from_bit", 0, 63));
    if (r.from_bit && !link_takes_bit(r.when)) fail(n["from_bit"], "{0} is for {1}", "from_bit", "when: change, on, off, unchanged");
    if (n["from_value"]) {
      if (!link_takes_value(r.when)) fail(n["from_value"], "{0} is for {1}", "from_value", "when: equals, not, above, below");
      r.from_value = number_value(n["from_value"]);
    } else if (link_takes_value(r.when)) {
      fail(n, "when: {0} needs {1}", n["when"].Scalar(), "from_value");
    }
    if (n["for_ms"]) {
      if (!link_takes_for(r.when)) {
        fail(n["for_ms"], "{0} is for {1}", "for_ms", "when: on, off, equals, not, above, below, unchanged");
      }
      r.for_ms = static_cast<int>(integer_in(n["for_ms"], "for_ms", 1, 86400000));
    } else if (r.when == LinkWhen::Unchanged) {
      fail(n, "when: {0} needs {1}", "unchanged", "for_ms");
    }
    if (n["function"]) {
      if (r.when != LinkWhen::Request) fail(n["function"], "{0} is for {1}", "function", "when: request");
      r.function = proto.parse_function(text(n["function"], "function"));
      if (!r.function) fail(n["function"], "unknown function \"{0}\"", n["function"].Scalar());
    }
    r.any_request = r.when == LinkWhen::Request && !n["from"];
    if (!link_has_source(r)) {
      for (const char* key : {"from", "from_address"}) {
        if (n[key]) fail(n[key], "{0} does not go with when: {1}, or needs from", key, n["when"].Scalar());
      }
      if (r.action == LinkAction::Copy) fail(n["action"], "copy needs a value to copy: give from");
    }
    if (n["bit"]) {
      r.bit = static_cast<int>(integer_in(n["bit"], "bit", 0, 63));
      if (r.action == LinkAction::Change && r.change.action != SimAction::Toggle) {
        fail(n["bit"], "{0} is for {1}", "bit", "action: set, copy, toggle");
      }
    }
    if (n["delay_ms"]) r.delay_ms = static_cast<int>(integer_in(n["delay_ms"], "delay_ms", 0, 3600000));
    parse_change(n, r.change);
    if (n["value"]) {
      if (r.action != LinkAction::Set) fail(n["value"], "{0} is for {1}", "value", "action: set");
      r.value = number_value(n["value"]);
    } else if (r.action == LinkAction::Set) {
      fail(n, "set needs a value");
    }
    if (r.action == LinkAction::Change && r.change.action == SimAction::Sequence && r.change.values.empty()) {
      fail(n, "sequence needs values");
    }
    rules.push_back(std::move(r));
  }
  return rules;
}

std::string apply_data(protocol::Memory& memory, const std::vector<InitialData>& data) {
  std::lock_guard lock(memory.mutex());
  for (const auto& d : data) {
    int area = memory.find(d.area);
    if (area < 0) return tr("unknown area \"{0}\"", d.area);
    const auto& info = memory.areas()[static_cast<std::size_t>(area)];
    if (static_cast<std::uint64_t>(d.address) + d.values.size() > info.size) {
      return tr("{0} has {1} values; {2} values from {3} run past its end", info.name, info.size, d.values.size(), d.address);
    }
    for (std::size_t i = 0; i < d.values.size(); ++i) {
      std::string err = memory.set_json(static_cast<std::size_t>(area), d.address + i, d.values[i]);
      if (!err.empty()) return err;
    }
  }
  return "";
}

ServerConfig parse_server_text(const std::string& yaml) {
  auto root = load_yaml(yaml);
  try {
    return parse_server(root, protocol::default_protocol());
  } catch (const YAML::Exception& e) {
    fail_yaml(e);
  }
}

std::vector<FaultRule> parse_faults_text(const std::string& yaml, const protocol::Protocol& proto,
                                         const std::vector<protocol::AreaInfo>& areas) {
  auto root = load_yaml(yaml);
  try {
    YAML::Node list = root.IsMap() && root["faults"] ? root["faults"] : root;
    auto rules = parse_faults(list, proto);
    check_fault_areas(list, rules, areas);
    return rules;
  } catch (const YAML::Exception& e) {
    fail_yaml(e);
  }
}

}  // namespace sekimori::scenario
