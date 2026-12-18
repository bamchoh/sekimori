#include "protocol.hpp"

#include "../i18n.hpp"
#include "../byte_order.hpp"
#include "../protocol/request_client.hpp"
#include "../protocol/server_base.hpp"
#include "../yaml_util.hpp"
#include "fins.hpp"
#include "request.hpp"

namespace sekimori::fins {

using namespace yaml_util;

namespace {

// Scenario keys `node` (the destination node, DA1) and `source_node` (SA1). 0 on FINS/TCP: the
// nodes the node address exchange gives.
struct ClientConfig : protocol::Options {
  std::uint8_t node = 0;
  std::uint8_t source_node = 0;
};

// Server key `node`: our node. Frames to another node (not 0) are not answered.
struct ServerConfig : protocol::Options {
  std::optional<std::uint8_t> node;
};

using Step = Request;

// ---------------------------------------------------------------------------------------------
// YAML helpers

Address address_of(const YAML::Node& n, const std::string& what) {
  auto a = parse_address(text(n, what));
  if (!a) fail(n, "\"{0}\" is not a FINS address (DM100, CIO10.03, W5, HR0, AR0, TIM3, CNT2, E0_100)", n.Scalar());
  return *a;
}

Bytes place_bytes(const YAML::Node& n, const Address& a) {
  auto b = encode_address(a);
  if (!b) fail(n, "{0} has no bit access", format_address(a));
  return *b;
}

std::vector<std::int64_t> value_list(const YAML::Node& node, bool bits) {
  std::vector<std::int64_t> out;
  auto one = [&](const YAML::Node& v) {
    auto j = number_value(v);
    long long lo = bits ? 0 : -32768, hi = bits ? 1 : 65535;
    if (!j.is_number_integer() || j.get<long long>() < lo || j.get<long long>() > hi) fail(v, "{0} must be {1}..{2}", "value", lo, hi);
    out.push_back(j.get<long long>());
  };
  if (node.IsSequence()) {
    for (const auto& v : node) one(v);
  } else {
    one(node);
  }
  return out;
}

// ---------------------------------------------------------------------------------------------
// Server

struct SessionState {
  tcp::Framer framer;
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) node_ = o->node;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    const auto& ch = s->channel;
    if (ch->is_datagram()) {
      on_frame(s, data);
      return;
    }
    std::vector<tcp::Packet> packets;
    std::string error;
    bool ok = s->framer.feed(data, packets, error);
    for (auto& p : packets) on_packet(s, p);
    if (!ok) {
      this->error(s, tr("{0}, closing", error));
      ch->send(tcp::wrap(tcp::error, {}, 1));
      ch->close();
    }
  }

 private:
  void on_packet(const SessionPtr& s, const tcp::Packet& p) {
    const auto& ch = s->channel;
    switch (p.command) {
      case tcp::node_request: {
        if (p.payload.size() != 4) {
          ch->send(tcp::wrap(tcp::error, {}, 2));
          return;
        }
        std::uint32_t client = get_be32(p.payload, 0);
        if (client == 0) client = next_client_node_ <= 0xFE ? next_client_node_++ : 0xFE;
        std::uint32_t server = node_.value_or(1);
        Bytes payload;
        put_be32(payload, client);
        put_be32(payload, server);
        info(s, tr("FINS/TCP: client node {0}, server node {1}", client, server));
        ch->send(tcp::wrap(tcp::node_response, payload));
        return;
      }
      case tcp::frame:
        on_frame(s, p.payload);
        return;
      default:
        error(s, tr("FINS/TCP command {0} is not supported", p.command));
        ch->send(tcp::wrap(tcp::error, {}, 3));
        return;
    }
  }

  void on_frame(const SessionPtr& s, const Bytes& bytes) {
    const auto& ch = s->channel;
    std::string error;
    auto f = parse_frame(bytes, error);
    if (!f) {
      this->error(s, tr("{0}, no response", error));
      return;
    }
    if (f->header.icf & icf_response) {
      info(s, tr("a response, not a command; no response"));
      return;
    }
    if (node_ && f->header.da1 != 0 && f->header.da1 != *node_) {
      info(s, tr("node {0} is not ours, no response", f->header.da1));
      return;
    }
    Bytes data;
    std::uint16_t code = process(memory(), f->command, f->rest, data);
    if (f->header.icf & icf_no_response) return;

    Frame r;
    r.header = reply_header(f->header);
    if (f->header.da1 == 0 && node_) r.header.sa1 = *node_;
    r.command = f->command;
    auto rule = select_fault(s, fault_request(f->command, f->rest, f->header.da1));
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      code = static_cast<std::uint16_t>(c);
      data.clear();
    };
    faults.wrong_transaction_id = [&] { r.header.sid = static_cast<std::uint8_t>(r.header.sid + 1); };
    faults.wrong_unit = [&] { r.header.sa1 = static_cast<std::uint8_t>(r.header.sa1 + 1); };
    faults.wrong_function = [&] { r.command = static_cast<std::uint16_t>((r.command & 0xFF00) | ((r.command + 1) & 0xFF)); };
    faults.bad_checksum = [&](Bytes& out) {
      if (ch->is_datagram()) {
        out[0] = 0x80;  // FINS/UDP has no length: the response is not marked as one
      } else {
        out[7] = static_cast<std::uint8_t>(out[7] - 1);  // FINS/TCP length one too short
      }
    };
    faults.edit(rule);
    r.rest.clear();
    put_be16(r.rest, code);
    r.rest.insert(r.rest.end(), data.begin(), data.end());
    Bytes out = build_frame(r);
    if (!ch->is_datagram()) out = tcp::wrap(tcp::frame, out);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  std::optional<std::uint8_t> node_;
  std::uint32_t next_client_node_ = 0xEF;  // nodes given to FINS/TCP clients that ask for one
};

// ---------------------------------------------------------------------------------------------
// Client

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg), da1_(cfg.node), sa1_(cfg.source_node) {}

 protected:
  bool tcp() const { return !channel_->is_datagram(); }
  bool ready() const override { return !tcp() || node_known_; }

  void begin_handshake() override {
    Bytes payload(4, 0);
    payload[3] = cfg_.source_node;
    send_bytes(tcp::wrap(tcp::node_request, payload));
  }

  void reset() override { framer_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a FINS request");
      return std::nullopt;
    }
    Frame f;
    f.header.da1 = da1_;
    f.header.sa1 = sa1_;
    f.header.sid = sid_ = static_cast<std::uint8_t>(next_sid_++);
    f.command = step->command;
    f.rest = step->params;
    Bytes out = build_frame(f);
    return tcp() ? tcp::wrap(tcp::frame, out) : out;
  }

  void on_data(const Bytes& data) override {
    if (!tcp()) {
      on_frame(data);
      return;
    }
    std::vector<tcp::Packet> packets;
    std::string error;
    bool ok = framer_.feed(data, packets, error);
    for (auto& p : packets) on_packet(p);
    if (!ok) {
      protocol::Result r;
      r.message = error;
      if (waiting()) complete(std::move(r));
      else log(LogKind::Error, {}, error);
    }
  }

 private:
  void on_packet(const tcp::Packet& p) {
    if (p.command == tcp::node_response) {
      if (p.payload.size() < 8) {
        fail(tr("the node address answer is {0} bytes, expected 8", p.payload.size()));
        return;
      }
      node_known_ = true;
      if (cfg_.source_node == 0) sa1_ = p.payload[3];
      if (cfg_.node == 0) da1_ = p.payload[7];
      log(LogKind::Info, {}, tr("FINS/TCP: client node {0}, server node {1}", p.payload[3], p.payload[7]));
      handshake_done();
      return;
    }
    if (p.command == tcp::error) {
      fail(tr("FINS/TCP error code {0}", p.error));
      return;
    }
    if (p.command != tcp::frame) {
      fail(tr("FINS/TCP command {0} is not supported", p.command));
      return;
    }
    on_frame(p.payload);
  }

  void fail(const std::string& message) {
    protocol::Result r;
    r.message = message;
    if (waiting()) complete(std::move(r));
    else log(LogKind::Error, {}, message);
  }

  void on_frame(const Bytes& bytes) {
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto* step = dynamic_cast<const Step*>(current().request.get());
    protocol::Result r;
    r.response = bytes;
    std::string error;
    auto f = parse_frame(bytes, error);
    if (!f) {
      r.message = error;
      complete(std::move(r));
      return;
    }
    if (!(f->header.icf & icf_response)) {
      r.message = tr("the frame is not a response (ICF {0})", static_cast<unsigned>(f->header.icf));
      complete(std::move(r));
      return;
    }
    if (f->header.sid != sid_) {
      log(LogKind::Info, {}, tr("SID {0} is not the one waited for ({1}); discarded", f->header.sid, sid_));
      return;
    }
    if (f->command != step->command) {
      r.message = tr("response command {0}, expected {1}", command_name(f->command), command_name(step->command));
      complete(std::move(r));
      return;
    }
    if (da1_ != 0 && f->header.sa1 != da1_) {
      r.message = tr("response from node {0}, expected {1}", f->header.sa1, da1_);
      complete(std::move(r));
      return;
    }
    if (f->rest.size() < 2) {
      r.message = tr("the response has no end code");
      complete(std::move(r));
      return;
    }
    std::uint16_t code = get_be16(f->rest, 0);
    if (main_end_code(code) != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = main_end_code(code);
      r.message = end_code_text(code);
      complete(std::move(r));
      return;
    }
    Bytes data(f->rest.begin() + 2, f->rest.end());
    if (!read_values(*step, data, r.values, error)) {
      r.message = error;
      complete(std::move(r));
      return;
    }
    r.status = protocol::Status::Ok;
    complete(std::move(r));
  }

  ClientConfig cfg_;
  tcp::Framer framer_;
  bool node_known_ = false;
  std::uint8_t da1_ = 0;
  std::uint8_t sa1_ = 0;
  std::uint8_t sid_ = 0;
  unsigned next_sid_ = 1;
};

class FinsProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "fins"; }
  std::string title() const override { return "FINS"; }
  std::uint16_t default_port() const override { return 9600; }
  std::vector<std::string> transports() const override { return {"udp", "tcp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"node", "source_node"}; }
  std::vector<std::string> server_keys() const override { return {"node"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("node", tr("Node"), 0, 254, "0"),
      protocol::number_field("source_node", tr("Source node"), 0, 254, "0")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("node", tr("Node"), 1, 254, tr("any"))};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["node"]) o->node = static_cast<std::uint8_t>(integer_in(root["node"], "node", 0, 254));
    if (root["source_node"]) o->source_node = static_cast<std::uint8_t>(integer_in(root["source_node"], "source_node", 0, 254));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap() && node["node"]) o->node = static_cast<std::uint8_t>(integer_in(node["node"], "node", 1, 254));
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "CIO") return tr("Channel I/O");
    if (n == "WR") return tr("Work area");
    if (n == "HR") return tr("Holding area");
    if (n == "AR") return tr("Auxiliary area");
    if (n == "DM") return tr("Data memory");
    if (n == "TIM") return tr("Timer");
    if (n == "CNT") return tr("Counter");
    if (n == "E0") return tr("Extended data memory bank 0");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "memory_read") return tr("Memory area read");
    if (n == "memory_write") return tr("Memory area write");
    if (n == "memory_fill") return tr("Memory area fill");
    if (n == "multiple_read") return tr("Multiple memory area read");
    if (n == "cpu_unit_data") return tr("CPU unit data read");
    if (n == "cpu_unit_status") return tr("CPU unit status read");
    if (n == "clock_read") return tr("Clock read");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    return fins::parse_request(n);
  }

  std::optional<std::uint32_t> parse_function(const std::string& text) const override {
    auto c = parse_command(text);
    if (!c) return std::nullopt;
    return *c;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (auto c : known_commands()) out.push_back(command_name(c));
    return out;
  }
  std::string function_name(std::uint32_t code) const override {
    return code <= 0xFFFF ? command_name(static_cast<std::uint16_t>(code)) : std::to_string(code);
  }
  bool supports(FaultAction) const override { return true; }

  std::shared_ptr<protocol::Server> create_server(asio::io_context& io, protocol::ServerSettings s) const override {
    return std::make_shared<Server>(io, std::move(s));
  }

  std::shared_ptr<protocol::Client> create_client(asio::io_context& io, transport::ChannelPtr main,
                                                  protocol::ClientSettings s) const override {
    ClientConfig cfg;
    if (const auto* o = dynamic_cast<const ClientConfig*>(s.options.get())) cfg = *o;
    auto c = std::make_shared<Client>(io, std::move(main), s.timeout_ms, cfg);
    c->start();
    return c;
  }
};

}  // namespace

bool read_values(const Request& step, const Bytes& d, nlohmann::json& values, std::string& error) {
  switch (step.command) {
    case cmd::memory_read: {
      std::size_t need = step.bits ? step.count : static_cast<std::size_t>(step.count) * 2;
      if (d.size() != need) {
        error = tr("the response has {0} data bytes, expected {1}", d.size(), need);
        return false;
      }
      for (std::size_t i = 0; i < step.count; ++i) {
        values.push_back(step.bits ? (d[i] & 1) : get_be16(d, 2 * i));
      }
      return true;
    }
    case cmd::multiple_read: {
      if (step.items.empty()) return true;  // raw
      std::size_t at = 0;
      for (const auto& item : step.items) {
        std::size_t n = item.is_bit ? 1 : 2;
        if (at + 1 + n > d.size()) {
          error = tr("the response has {0} data bytes, too few for {1} items", d.size(), step.items.size());
          return false;
        }
        at += 1;
        values.push_back(item.is_bit ? (d[at] & 1) : get_be16(d, at));
        at += n;
      }
      if (at != d.size()) {
        error = tr("the response has {0} data bytes, expected {1}", d.size(), at);
        return false;
      }
      return true;
    }
    case cmd::clock_read:
      for (std::size_t i = 0; i < d.size() && i < 6; ++i) values.push_back((d[i] >> 4) * 10 + (d[i] & 0x0F));
      if (d.size() >= 7) values.push_back(d[6]);
      return true;
    default:
      return true;
  }
}

std::shared_ptr<Request> parse_request(const YAML::Node& n) {
  if (!n.IsMap()) fail(n, "request must be a map: read, write, fill, read_multiple, command or raw");
  check_keys(n, {"read", "write", "fill", "read_multiple", "command", "count", "value", "values", "raw"});
  auto step = std::make_shared<Request>();
  if (n["raw"]) {
    auto bytes = parse_hex(text(n["raw"], "raw"));
    if (!bytes || bytes->size() < 2) fail(n["raw"], "raw must be hex bytes: the command code and its parameters (\"01 01 82 00 64 00 01\")");
    step->command = get_be16(*bytes, 0);
    step->params.assign(bytes->begin() + 2, bytes->end());
    return step;
  }
  auto count_of = [&](std::uint16_t dflt) {
    return n["count"] ? static_cast<std::uint16_t>(integer_in(n["count"], "count", 1, max_read)) : dflt;
  };
  if (n["read"]) {
    Address a = address_of(n["read"], "read");
    step->command = cmd::memory_read;
    step->params = place_bytes(n["read"], a);
    step->count = count_of(1);
    step->bits = a.is_bit;
    put_be16(step->params, step->count);
  } else if (n["write"]) {
    Address a = address_of(n["write"], "write");
    if (!n["value"] && !n["values"]) fail(n, "write needs value or values");
    auto values = value_list(n["values"] ? n["values"] : n["value"], a.is_bit);
    if (values.size() > 996) fail(n, "{0} must be {1}..{2}", "values", 1, 996);
    step->command = cmd::memory_write;
    step->params = place_bytes(n["write"], a);
    put_be16(step->params, static_cast<std::int64_t>(values.size()));
    for (auto v : values) {
      if (a.is_bit) step->params.push_back(static_cast<std::uint8_t>(v));
      else put_be16(step->params, v);
    }
  } else if (n["fill"]) {
    Address a = address_of(n["fill"], "fill");
    if (a.is_bit) fail(n["fill"], "fill takes a word address");
    if (!n["value"]) fail(n, "fill needs value");
    auto values = value_list(n["value"], false);
    step->command = cmd::memory_fill;
    step->params = place_bytes(n["fill"], a);
    put_be16(step->params, count_of(1));
    put_be16(step->params, values.at(0));
  } else if (n["read_multiple"]) {
    const auto& list = n["read_multiple"];
    if (!list.IsSequence() || list.size() == 0) fail(list, "read_multiple must be a list of addresses ([DM100, CIO0.03])");
    step->command = cmd::multiple_read;
    for (const auto& item : list) {
      Address a = address_of(item, "read_multiple");
      step->items.push_back(a);
      auto b = place_bytes(item, a);
      step->params.insert(step->params.end(), b.begin(), b.end());
    }
  } else if (n["command"]) {
    auto c = parse_command(text(n["command"], "command"));
    if (!c) fail(n["command"], "unknown command \"{0}\"", n["command"].Scalar());
    step->command = *c;
    if (*c == cmd::memory_read || *c == cmd::memory_write || *c == cmd::memory_fill || *c == cmd::multiple_read) {
      fail(n["command"], "use read, write, fill or read_multiple for {0}", command_name(*c));
    }
  } else {
    fail(n, "request needs read, write, fill, read_multiple, command or raw");
  }
  return step;
}

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<FinsProtocol>(); }

}  // namespace sekimori::fins
