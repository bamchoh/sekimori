#include "protocol.hpp"

#include <algorithm>

#include "../enip/protocol.hpp"
#include "../fins/protocol.hpp"
#include "../modbus/protocol.hpp"
#include "../slmp/protocol.hpp"
#include "../keyence_kv/protocol.hpp"
#include "../mewtocol/protocol.hpp"
#include "../fa_m3/protocol.hpp"
#include "../omron_hostlink/protocol.hpp"
#include "../mc_serial/protocol.hpp"
#include "../mc_1e/protocol.hpp"
#include "../compoway_f/protocol.hpp"
#include "../df1/protocol.hpp"
#include "../ads/protocol.hpp"
#include "../xgt/protocol.hpp"
#include "../fatek/protocol.hpp"
#include "../directnet/protocol.hpp"
#include "../memlink/protocol.hpp"
#include "../saia_sbus/protocol.hpp"
#include "../dlt645/protocol.hpp"
#include "../bacnet/protocol.hpp"
#include "../yaml_util.hpp"

namespace sekimori::protocol {

const char* status_name(Status s) {
  switch (s) {
    case Status::Ok: return "ok";
    case Status::Exception: return "exception";
    case Status::Timeout: return "timeout";
    case Status::Error: return "error";
  }
  return "?";
}

std::optional<Status> parse_status(const std::string& text) {
  for (auto s : {Status::Ok, Status::Exception, Status::Timeout, Status::Error}) {
    if (text == status_name(s)) return s;
  }
  return std::nullopt;
}

KeyField number_field(std::string name, std::string label, std::int64_t min, std::int64_t max, std::string hint) {
  KeyField f;
  f.name = std::move(name);
  f.kind = KeyField::Kind::Number;
  f.label = std::move(label);
  f.min = min;
  f.max = max;
  f.hint = std::move(hint);
  return f;
}

KeyField choice_field(std::string name, std::string label, std::vector<std::pair<std::string, std::string>> choices) {
  KeyField f;
  f.name = std::move(name);
  f.kind = KeyField::Kind::Choice;
  f.label = std::move(label);
  f.choices = std::move(choices);
  return f;
}

KeyField switch_field(std::string name, std::string label, bool on) {
  KeyField f;
  f.name = std::move(name);
  f.kind = KeyField::Kind::Switch;
  f.label = std::move(label);
  f.on = on;
  return f;
}

KeyField text_field(std::string name, std::string label, std::string hint) {
  KeyField f;
  f.name = std::move(name);
  f.kind = KeyField::Kind::Text;
  f.label = std::move(label);
  f.hint = std::move(hint);
  return f;
}

namespace {

nlohmann::json fields_json(const std::vector<KeyField>& fields) {
  nlohmann::json out = nlohmann::json::array();
  for (const auto& f : fields) {
    nlohmann::json j = {{"name", f.name}, {"label", f.label}};
    switch (f.kind) {
      case KeyField::Kind::Number:
        j["kind"] = "number";
        j["hint"] = f.hint;
        if (f.min != f.max) {
          j["min"] = f.min;
          j["max"] = f.max;
        }
        break;
      case KeyField::Kind::Choice: {
        j["kind"] = "choice";
        nlohmann::json cs = nlohmann::json::array();
        for (const auto& [value, label] : f.choices) cs.push_back({{"value", value}, {"label", label}});
        j["choices"] = cs;
        break;
      }
      case KeyField::Kind::Switch:
        j["kind"] = "switch";
        j["on"] = f.on;
        break;
      case KeyField::Kind::Text:
        j["kind"] = "text";
        j["hint"] = f.hint;
        break;
    }
    out.push_back(std::move(j));
  }
  return out;
}

}  // namespace

nlohmann::json Protocol::describe() const {
  nlohmann::json areas_json = nlohmann::json::array();
  if (address_style() == AddressStyle::Registers) {
    for (const auto& a : areas(*parse_server_options(YAML::Node()))) {
      nlohmann::json j = {{"name", a.name}, {"type", value_type_name(a.type)}, {"size", a.size}};
      if (auto t = area_title(a.name); !t.empty()) j["title"] = t;
      areas_json.push_back(std::move(j));
    }
  }
  nlohmann::json actions = nlohmann::json::array();
  for (auto a : all_fault_actions()) {
    if (supports(a)) actions.push_back(fault_action_name(a));
  }
  nlohmann::json function_titles = nlohmann::json::object();
  for (const auto& f : function_names()) {
    if (auto t = function_title(f); !t.empty()) function_titles[f] = t;
  }
  return {{"name", name()},
          {"title", title()},
          {"default_port", default_port()},
          {"transports", transports()},
          {"address_style", address_style() == AddressStyle::Tags ? "tags" : "registers"},
          {"functions", function_names()},
          {"function_titles", function_titles},
          {"fault_actions", actions},
          {"client_keys", client_keys()},
          {"server_keys", server_keys()},
          {"client_fields", fields_json(client_fields())},
          {"server_fields", fields_json(server_fields())},
          {"request_form", request_form()},
          {"areas", areas_json}};
}

namespace {

struct Registry {
  std::vector<std::shared_ptr<const Protocol>> owned;
  std::vector<const Protocol*> list;
  void add(std::shared_ptr<const Protocol> p) {
    list.push_back(p.get());
    owned.push_back(std::move(p));
  }
};

Registry& registry() {
  static Registry r = [] {
    Registry reg;
    // Protocols are listed here. A new protocol: one line.
    for (auto& p : modbus::make_protocols()) reg.add(std::move(p));
    reg.add(fins::make_protocol());
    reg.add(slmp::make_protocol());
    reg.add(enip::make_protocol());
    reg.add(keyence_kv::make_protocol());
    reg.add(mewtocol::make_protocol());
    reg.add(fa_m3::make_protocol());
    reg.add(omron_hostlink::make_protocol());
    reg.add(mc_serial::make_protocol());
    reg.add(mc_1e::make_protocol());
    reg.add(compoway_f::make_protocol());
    reg.add(df1::make_protocol());
    reg.add(ads::make_protocol());
    reg.add(xgt::make_protocol());
    reg.add(xgt::make_cnet_protocol());
    reg.add(fatek::make_protocol());
    reg.add(directnet::make_protocol());
    reg.add(memlink::make_protocol());
    reg.add(saia_sbus::make_protocol());
    reg.add(dlt645::make_protocol());
    reg.add(bacnet::make_protocol());
    return reg;
  }();
  return r;
}

}  // namespace

const std::vector<const Protocol*>& protocols() { return registry().list; }

const Protocol* find(const std::string& name) {
  for (const auto* p : protocols()) {
    if (p->name() == name) return p;
  }
  return nullptr;
}

const Protocol& default_protocol() { return *protocols().front(); }

std::string protocol_names() {
  std::string out;
  for (const auto* p : protocols()) out += (out.empty() ? "" : ", ") + p->name();
  return out;
}

void add_protocol(std::shared_ptr<const Protocol> protocol) {
  if (find(protocol->name())) return;
  registry().add(std::move(protocol));
}

namespace {

void later(asio::io_context& io, const transport::ChannelPtr& ch, int delay_ms, std::function<void()> action) {
  if (delay_ms <= 0) {
    action();
    return;
  }
  auto timer = std::make_shared<asio::steady_timer>(io, std::chrono::milliseconds(delay_ms));
  timer->async_wait([timer, ch, action = std::move(action)](std::error_code ec) {
    if (!ec && ch->is_open()) action();
  });
}

}  // namespace

void send_faulted(asio::io_context& io, const transport::ChannelPtr& ch, Bytes bytes, const std::optional<FaultRule>& rule) {
  if (!rule) {
    ch->send(std::move(bytes));
    return;
  }
  const FaultRule r = *rule;
  switch (r.action) {
    case FaultAction::NoResponse:
      return;
    case FaultAction::Disconnect:
      later(io, ch, r.delay_ms, [ch] { ch->abort(); });
      return;
    case FaultAction::Corrupt:
      bytes = corrupt_bytes(std::move(bytes), r.offset, r.xor_mask);
      break;
    case FaultAction::Truncate:
      bytes = truncate_bytes(std::move(bytes), r.length);
      break;
    case FaultAction::Garbage:
      bytes = r.data;
      break;
    default:
      break;
  }
  switch (r.action) {
    case FaultAction::Duplicate:
      later(io, ch, r.delay_ms, [ch, bytes] {
        ch->send(bytes);
        ch->send(bytes);
      });
      return;
    case FaultAction::Split: {
      std::size_t at = std::min(static_cast<std::size_t>(std::max(0, r.split_at)), bytes.size());
      Bytes first(bytes.begin(), bytes.begin() + static_cast<long>(at));
      Bytes rest(bytes.begin() + static_cast<long>(at), bytes.end());
      int split_delay = r.split_delay_ms;
      asio::io_context* iop = &io;
      later(io, ch, r.delay_ms, [iop, ch, first, rest, split_delay] {
        ch->send(first);
        later(*iop, ch, split_delay, [ch, rest] { ch->send(rest); });
      });
      return;
    }
    case FaultAction::CloseAfterReply:
      later(io, ch, r.delay_ms, [ch, bytes] {
        ch->send(bytes);
        ch->close();
      });
      return;
    default:
      later(io, ch, r.delay_ms, [ch, bytes] { ch->send(bytes); });
      return;
  }
}

}  // namespace sekimori::protocol
