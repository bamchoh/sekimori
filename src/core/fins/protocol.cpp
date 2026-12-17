#include "protocol.hpp"

#include <set>

#include "../i18n.hpp"
#include "../protocol/request_client.hpp"
#include "../yaml_util.hpp"
#include "fins.hpp"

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

struct Step : protocol::Request {
  std::uint16_t command = cmd::memory_read;
  Bytes params;
  // What the response holds, to read its values.
  std::vector<Address> items;  // multiple_read
  bool bits = false;           // memory_read of bits
  std::uint16_t count = 0;     // memory_read
};

// ---------------------------------------------------------------------------------------------
// Server

class Server : public protocol::Server, public std::enable_shared_from_this<Server> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : io_(io), s_(std::move(s)) {
    if (const auto* o = dynamic_cast<const ServerConfig*>(s_.options.get())) node_ = o->node;
  }

  void attach(transport::ChannelPtr ch, const std::string&) override {
    auto session = std::make_shared<Session>();
    session->channel = ch;
    sessions_.insert(session);
    std::weak_ptr<Server> weak = shared_from_this();
    std::weak_ptr<Session> ws = session;
    std::string peer = ch->peer();
    log(LogKind::Info, peer, {}, tr("connected"));
    transport::ChannelEvents ev;
    ev.on_data = [weak, ws](const Bytes& data) {
      auto self = weak.lock();
      auto s = ws.lock();
      if (self && s) self->on_data(s, data);
    };
    ev.on_sent = [weak, peer](const Bytes& d) {
      if (auto self = weak.lock()) self->log(LogKind::Tx, peer, d, "");
    };
    ev.on_closed = [weak, ws, peer](const std::string& reason) {
      auto self = weak.lock();
      if (!self) return;
      self->log(LogKind::Info, peer, {}, tr("disconnected: {0}", reason));
      if (auto s = ws.lock()) self->sessions_.erase(s);
    };
    ch->start(std::move(ev));
  }

  void stop() override {
    auto sessions = sessions_;
    for (auto& s : sessions) s->channel->abort();
  }
  void set_log(LogSink sink) override { log_ = std::move(sink); }

 private:
  struct Session {
    transport::ChannelPtr channel;
    tcp::Framer framer;
  };

  void log(LogKind kind, const std::string& peer, Bytes data, std::string text) {
    if (!log_) return;
    LogEntry e;
    e.source = "server";
    e.kind = kind;
    e.peer = peer;
    e.data = std::move(data);
    e.text = std::move(text);
    log_(e);
  }

  void on_data(const std::shared_ptr<Session>& s, const Bytes& data) {
    const auto& ch = s->channel;
    log(LogKind::Rx, ch->peer(), data, "");
    if (ch->is_datagram()) {
      on_frame(s, data);
      return;
    }
    std::vector<tcp::Packet> packets;
    std::string error;
    bool ok = s->framer.feed(data, packets, error);
    for (auto& p : packets) on_packet(s, p);
    if (!ok) {
      log(LogKind::Error, ch->peer(), {}, tr("{0}, closing", error));
      ch->send(tcp::wrap(tcp::error, {}, 1));
      ch->close();
    }
  }

  void on_packet(const std::shared_ptr<Session>& s, const tcp::Packet& p) {
    const auto& ch = s->channel;
    switch (p.command) {
      case tcp::node_request: {
        if (p.payload.size() != 4) {
          ch->send(tcp::wrap(tcp::error, {}, 2));
          return;
        }
        std::uint32_t client = static_cast<std::uint32_t>(p.payload[0]) << 24 | p.payload[1] << 16 | p.payload[2] << 8 | p.payload[3];
        if (client == 0) client = next_client_node_ <= 0xFE ? next_client_node_++ : 0xFE;
        std::uint32_t server = node_.value_or(1);
        Bytes payload;
        for (std::uint32_t v : {client, server}) {
          for (int sh = 24; sh >= 0; sh -= 8) payload.push_back(static_cast<std::uint8_t>(v >> sh));
        }
        log(LogKind::Info, ch->peer(), {}, tr("FINS/TCP: client node {0}, server node {1}", client, server));
        ch->send(tcp::wrap(tcp::node_response, payload));
        return;
      }
      case tcp::frame:
        on_frame(s, p.payload);
        return;
      default:
        log(LogKind::Error, ch->peer(), {}, tr("FINS/TCP command {0} is not supported", p.command));
        ch->send(tcp::wrap(tcp::error, {}, 3));
        return;
    }
  }

  void on_frame(const std::shared_ptr<Session>& s, const Bytes& bytes) {
    const auto& ch = s->channel;
    std::string error;
    auto f = parse_frame(bytes, error);
    if (!f) {
      log(LogKind::Error, ch->peer(), {}, tr("{0}, no response", error));
      return;
    }
    if (f->header.icf & icf_response) {
      log(LogKind::Info, ch->peer(), {}, tr("a response, not a command; no response"));
      return;
    }
    if (node_ && f->header.da1 != 0 && f->header.da1 != *node_) {
      log(LogKind::Info, ch->peer(), {}, tr("node {0} is not ours, no response", f->header.da1));
      return;
    }
    Bytes data;
    std::uint16_t code = process(*s_.memory, f->command, f->rest, data);
    if (f->header.icf & icf_no_response) return;

    Frame r;
    r.header = reply_header(f->header);
    if (f->header.da1 == 0 && node_) r.header.sa1 = *node_;
    r.command = f->command;
    auto rule = s_.faults->select(fault_request(f->command, f->rest, f->header.da1));
    if (rule) {
      log(LogKind::Fault, ch->peer(), {}, fault_action_name(rule->action));
      switch (rule->action) {
        case FaultAction::Exception:
          code = static_cast<std::uint16_t>(rule->exc_code);
          data.clear();
          break;
        case FaultAction::WrongTransactionId:
          r.header.sid = static_cast<std::uint8_t>(r.header.sid + 1);
          break;
        case FaultAction::WrongUnit:
          r.header.sa1 = static_cast<std::uint8_t>(r.header.sa1 + 1);
          break;
        case FaultAction::WrongFunction:
          r.command = static_cast<std::uint16_t>((r.command & 0xFF00) | ((r.command + 1) & 0xFF));
          break;
        case FaultAction::BadChecksum:
          if (ch->is_datagram()) r.header.icf = 0x80;  // FINS/UDP has no length: not marked as a response
          break;
        default:
          break;
      }
    }
    r.rest = {static_cast<std::uint8_t>(code >> 8), static_cast<std::uint8_t>(code)};
    r.rest.insert(r.rest.end(), data.begin(), data.end());
    Bytes out = build_frame(r);
    if (!ch->is_datagram()) {
      out = tcp::wrap(tcp::frame, out);
      if (rule && rule->action == FaultAction::BadChecksum) out[7] = static_cast<std::uint8_t>(out[7] - 1);  // length one too short
    }
    protocol::send_faulted(io_, ch, std::move(out), rule);
  }

  asio::io_context& io_;
  protocol::ServerSettings s_;
  std::optional<std::uint8_t> node_;
  std::uint32_t next_client_node_ = 0xEF;  // nodes given to FINS/TCP clients that ask for one
  std::set<std::shared_ptr<Session>> sessions_;
  LogSink log_;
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
    std::uint16_t code = static_cast<std::uint16_t>(f->rest[0] << 8 | f->rest[1]);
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

  static bool read_values(const Step& step, const Bytes& d, nlohmann::json& values, std::string& error) {
    switch (step.command) {
      case cmd::memory_read: {
        std::size_t need = step.bits ? step.count : static_cast<std::size_t>(step.count) * 2;
        if (d.size() != need) {
          error = tr("the response has {0} data bytes, expected {1}", d.size(), need);
          return false;
        }
        for (std::size_t i = 0; i < step.count; ++i) {
          values.push_back(step.bits ? (d[i] & 1) : (d[2 * i] << 8 | d[2 * i + 1]));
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
          values.push_back(item.is_bit ? (d[at] & 1) : (d[at] << 8 | d[at + 1]));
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

  ClientConfig cfg_;
  tcp::Framer framer_;
  bool node_known_ = false;
  std::uint8_t da1_ = 0;
  std::uint8_t sa1_ = 0;
  std::uint8_t sid_ = 0;
  unsigned next_sid_ = 1;
};

// ---------------------------------------------------------------------------------------------
// YAML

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

void put16(Bytes& b, std::int64_t v) {
  b.push_back(static_cast<std::uint8_t>(v >> 8));
  b.push_back(static_cast<std::uint8_t>(v));
}

class FinsProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "fins"; }
  std::string title() const override { return "FINS"; }
  std::uint16_t default_port() const override { return 9600; }
  std::vector<std::string> transports() const override { return {"udp", "tcp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"node", "source_node"}; }
  std::vector<std::string> server_keys() const override { return {"node"}; }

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

  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: read, write, fill, read_multiple, command or raw");
    check_keys(n, {"read", "write", "fill", "read_multiple", "command", "count", "value", "values", "raw"});
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      auto bytes = parse_hex(text(n["raw"], "raw"));
      if (!bytes || bytes->size() < 2) fail(n["raw"], "raw must be hex bytes: the command code and its parameters (\"01 01 82 00 64 00 01\")");
      step->command = static_cast<std::uint16_t>((*bytes)[0] << 8 | (*bytes)[1]);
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
      put16(step->params, step->count);
    } else if (n["write"]) {
      Address a = address_of(n["write"], "write");
      if (!n["value"] && !n["values"]) fail(n, "write needs value or values");
      auto values = value_list(n["values"] ? n["values"] : n["value"], a.is_bit);
      if (values.size() > 996) fail(n, "{0} must be {1}..{2}", "values", 1, 996);
      step->command = cmd::memory_write;
      step->params = place_bytes(n["write"], a);
      put16(step->params, static_cast<std::int64_t>(values.size()));
      for (auto v : values) {
        if (a.is_bit) step->params.push_back(static_cast<std::uint8_t>(v));
        else put16(step->params, v);
      }
    } else if (n["fill"]) {
      Address a = address_of(n["fill"], "fill");
      if (a.is_bit) fail(n["fill"], "fill takes a word address");
      if (!n["value"]) fail(n, "fill needs value");
      auto values = value_list(n["value"], false);
      step->command = cmd::memory_fill;
      step->params = place_bytes(n["fill"], a);
      put16(step->params, count_of(1));
      put16(step->params, values.at(0));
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<FinsProtocol>(); }

}  // namespace sekimori::fins
