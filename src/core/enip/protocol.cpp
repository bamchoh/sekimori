#include "protocol.hpp"

#include <map>
#include <set>

#include "../i18n.hpp"
#include "../protocol/request_client.hpp"
#include "../yaml_util.hpp"
#include "cip.hpp"

namespace sekimori::enip {

using namespace yaml_util;

namespace {

void put16(Bytes& b, std::uint32_t v) {
  b.push_back(static_cast<std::uint8_t>(v));
  b.push_back(static_cast<std::uint8_t>(v >> 8));
}
void put32(Bytes& b, std::uint32_t v) {
  put16(b, v & 0xFFFF);
  put16(b, v >> 16);
}
std::uint32_t le16(const Bytes& b, std::size_t at) { return static_cast<std::uint32_t>(b[at] | b[at + 1] << 8); }
std::uint32_t le32(const Bytes& b, std::size_t at) { return le16(b, at) | le16(b, at + 2) << 16; }

const Bytes kConnectionManager = {0x20, 0x06, 0x24, 0x01};
constexpr std::size_t kUnconnectedReply = 504;
constexpr std::size_t kConnectedReply = 4000;

// Scenario keys: `slot` (send through the backplane to this slot, in an Unconnected Send; or, when
// connected, in the Forward Open's path) and `connected` (Forward Open, then connected messages).
struct ClientConfig : protocol::Options {
  std::optional<std::uint8_t> slot;
  bool connected = false;
};

// Server keys: `types` (structures), `tags` ({ Name: TYPE, Name: "TYPE[n]" }) and `identity`.
struct ServerConfig : protocol::Options {
  std::shared_ptr<Controller> controller = std::make_shared<Controller>();
};

struct Step : protocol::Request {
  enum class Kind { Message, ListIdentity } kind = Kind::Message;
  MrRequest message;
  bool reads_tag = false;  // the reply is a type code and values
};

// ---------------------------------------------------------------------------------------------
// Server

class Server : public protocol::Server, public std::enable_shared_from_this<Server> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : io_(io), s_(std::move(s)) {
    if (const auto* o = dynamic_cast<const ServerConfig*>(s_.options.get())) controller_ = o->controller;
    if (!controller_) controller_ = std::make_shared<Controller>();
    if (controller_->udts.empty()) controller_->add_udt("", {});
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
  struct Connection {
    std::uint32_t t_o = 0;  // the id the server sends with
    std::uint16_t serial = 0;
  };
  struct Session {
    transport::ChannelPtr channel;
    Bytes buffer;
    std::uint32_t handle = 0;
    std::map<std::uint32_t, Connection> connections;  // by the O->T id the client sends with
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
    log(LogKind::Rx, s->channel->peer(), data, "");
    if (s->channel->is_datagram()) {
      if (data.size() >= encap_header && encap_length(data) == data.size()) on_packet(s, parse_encap(data));
      return;
    }
    s->buffer.insert(s->buffer.end(), data.begin(), data.end());
    while (std::size_t n = encap_length(s->buffer)) {
      Bytes packet(s->buffer.begin(), s->buffer.begin() + static_cast<long>(n));
      s->buffer.erase(s->buffer.begin(), s->buffer.begin() + static_cast<long>(n));
      on_packet(s, parse_encap(packet));
    }
  }

  void reply(const std::shared_ptr<Session>& s, Encap e, const std::optional<FaultRule>& rule = std::nullopt) {
    Bytes out = build_encap(e);
    if (rule && rule->action == FaultAction::BadChecksum) {
      std::uint32_t len = le16(out, 2) - 1;  // one byte short
      out[2] = static_cast<std::uint8_t>(len);
      out[3] = static_cast<std::uint8_t>(len >> 8);
    }
    protocol::send_faulted(io_, s->channel, std::move(out), rule);
  }

  void on_packet(const std::shared_ptr<Session>& s, const Encap& req) {
    const auto peer = s->channel->peer();
    Encap r;
    r.command = req.command;
    r.session = req.session;
    r.context = req.context;
    switch (req.command) {
      case encap::nop:
        return;
      case encap::list_identity:
        r.data = identity_item(controller_->identity, 44818);
        reply(s, r);
        return;
      case encap::list_services: {
        Bytes d;
        put16(d, 1);       // version
        put16(d, 0x0120);  // CIP over TCP, class 0/1 over UDP
        std::string name = "Communications";
        name.resize(16, '\0');
        d.insert(d.end(), name.begin(), name.end());
        r.data = build_cpf({{0x0100, d}});
        reply(s, r);
        return;
      }
      case encap::list_interfaces:
        r.data = build_cpf({});
        reply(s, r);
        return;
      case encap::register_session:
        if (req.data.size() != 4) {
          r.status = encap::invalid_length;
        } else if (le16(req.data, 0) != 1) {
          r.status = encap::unsupported_version;
          r.data = req.data;
        } else {
          s->handle = r.session = next_handle_++;
          r.data = req.data;
          log(LogKind::Info, peer, {}, tr("session {0} registered", s->handle));
        }
        reply(s, r);
        return;
      case encap::unregister_session:
        log(LogKind::Info, peer, {}, tr("session {0} unregistered", req.session));
        s->channel->close();
        return;
      case encap::send_rr_data:
      case encap::send_unit_data:
        break;
      default:
        log(LogKind::Error, peer, {}, tr("encapsulation command 0x{0} is not supported", hex4(req.command)));
        r.status = encap::invalid_command;
        reply(s, r);
        return;
    }
    if (s->handle == 0 || req.session != s->handle) {
      log(LogKind::Error, peer, {}, tr("session handle {0} is not registered", req.session));
      r.status = encap::invalid_session;
      reply(s, r);
      return;
    }
    auto items = req.data.size() >= 6 ? parse_cpf(req.data, 6) : std::nullopt;
    bool connected = req.command == encap::send_unit_data;
    std::uint16_t want_addr = connected ? 0x00A1 : 0x0000, want_data = connected ? 0x00B1 : 0x00B2;
    if (!items || items->size() < 2 || (*items)[0].type != want_addr || (*items)[1].type != want_data ||
        (connected && ((*items)[0].data.size() != 4 || (*items)[1].data.size() < 2))) {
      log(LogKind::Error, peer, {}, tr("the common packet format items are not the expected ones"));
      r.status = encap::incorrect_data;
      reply(s, r);
      return;
    }
    Bytes message = (*items)[1].data;
    std::uint32_t sequence = 0;
    Connection conn;
    if (connected) {
      std::uint32_t id = le32((*items)[0].data, 0);
      auto it = s->connections.find(id);
      if (it == s->connections.end()) {
        log(LogKind::Error, peer, {}, tr("connection id {0} is not open; no response", id));
        return;
      }
      conn = it->second;
      sequence = le16(message, 0);
      message.erase(message.begin(), message.begin() + 2);
    }
    auto mr = parse_mr_request(message);
    MrReply out;
    std::optional<FaultRule> rule;
    if (!mr) {
      out.service = 0x80;
      out.general = status::path_segment;
    } else {
      auto path = parse_path(mr->path);
      bool to_cm = path && path->class_id == 0x06u && path->tag.empty();
      if (to_cm && (mr->service == service::forward_open || mr->service == service::large_forward_open)) {
        out = forward_open(s, *mr);
      } else if (to_cm && mr->service == service::forward_close) {
        out = forward_close(s, *mr);
      } else {
        out = process(*s_.memory, *controller_, *mr, connected ? kConnectedReply : kUnconnectedReply);
      }
      rule = s_.faults->select(fault_request(*s_.memory, *controller_, *mr));
    }
    if (rule) {
      log(LogKind::Fault, peer, {}, fault_action_name(rule->action));
      switch (rule->action) {
        case FaultAction::Exception:
          out.general = static_cast<std::uint8_t>(rule->exc_code);
          out.extended.clear();
          out.data.clear();
          break;
        case FaultAction::WrongTransactionId:
          if (connected) sequence = (sequence + 1) & 0xFFFF;
          else r.context += 1;
          break;
        case FaultAction::WrongUnit:
          r.session += 1;
          break;
        case FaultAction::WrongFunction:
          out.service = static_cast<std::uint8_t>(((out.service + 1) & 0x7F) | 0x80);
          break;
        default:
          break;
      }
    }
    Bytes body = build_mr_reply(out);
    std::vector<CpfItem> reply_items;
    if (connected) {
      Bytes id, data;
      put32(id, conn.t_o);
      put16(data, sequence);
      data.insert(data.end(), body.begin(), body.end());
      reply_items = {{0x00A1, id}, {0x00B1, data}};
    } else {
      reply_items = {{0x0000, {}}, {0x00B2, body}};
    }
    r.data = {0, 0, 0, 0, 0, 0};  // interface handle, timeout
    Bytes cpf = build_cpf(reply_items);
    r.data.insert(r.data.end(), cpf.begin(), cpf.end());
    reply(s, r, rule);
  }

  MrReply forward_open(const std::shared_ptr<Session>& s, const MrRequest& req) {
    MrReply r;
    r.service = static_cast<std::uint8_t>(req.service | 0x80);
    bool large = req.service == service::large_forward_open;
    const Bytes& d = req.data;
    std::size_t rpi2 = large ? 32 : 30;  // T->O RPI
    if (d.size() < rpi2 + 4) {
      r.general = status::not_enough_data;
      return r;
    }
    std::uint32_t o_t = next_connection_++;
    std::uint32_t t_o = le32(d, 6);
    std::uint16_t serial = static_cast<std::uint16_t>(le16(d, 10));
    s->connections[o_t] = Connection{t_o, serial};
    put32(r.data, o_t);
    put32(r.data, t_o);
    r.data.insert(r.data.end(), d.begin() + 10, d.begin() + 18);  // serial, vendor, originator serial
    put32(r.data, le32(d, 22));    // O->T API = RPI
    put32(r.data, le32(d, rpi2));  // T->O API
    r.data.push_back(0);
    r.data.push_back(0);
    log(LogKind::Info, s->channel->peer(), {}, tr("connection opened: O->T {0}, T->O {1}", o_t, t_o));
    return r;
  }

  MrReply forward_close(const std::shared_ptr<Session>& s, const MrRequest& req) {
    MrReply r;
    r.service = static_cast<std::uint8_t>(req.service | 0x80);
    const Bytes& d = req.data;
    if (d.size() < 10) {
      r.general = status::not_enough_data;
      return r;
    }
    std::uint16_t serial = static_cast<std::uint16_t>(le16(d, 2));
    for (auto it = s->connections.begin(); it != s->connections.end();) {
      it = it->second.serial == serial ? s->connections.erase(it) : std::next(it);
    }
    r.data.assign(d.begin() + 2, d.begin() + 10);
    r.data.push_back(0);
    r.data.push_back(0);
    return r;
  }

  static std::string hex4(std::uint32_t v) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "%04X", v);
    return buf;
  }

  asio::io_context& io_;
  protocol::ServerSettings s_;
  std::shared_ptr<Controller> controller_;
  std::uint32_t next_handle_ = 0x10000001;
  std::uint32_t next_connection_ = 0x20000001;
  std::set<std::shared_ptr<Session>> sessions_;
  LogSink log_;
};

// ---------------------------------------------------------------------------------------------
// Client

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg) {}

 protected:
  bool ready() const override { return session_ != 0 && (!cfg_.connected || o_t_ != 0); }

  void begin_handshake() override {
    if (session_ == 0) {
      register_session();
    } else {
      forward_open();
    }
  }

  void reset() override {
    buffer_.clear();
    phase_ = Phase::None;
  }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not an EtherNet/IP request");
      return std::nullopt;
    }
    Encap e;
    e.session = session_;
    e.context = context_ = next_context_++;
    if (step->kind == Step::Kind::ListIdentity) {
      e.command = encap::list_identity;
      e.session = 0;
      return build_encap(e);
    }
    Bytes message = build_mr_request(step->message);
    if (cfg_.connected) {
      e.command = encap::send_unit_data;
      Bytes id, data;
      put32(id, o_t_);
      sequence_ = static_cast<std::uint16_t>(sequence_ + 1);
      put16(data, sequence_);
      data.insert(data.end(), message.begin(), message.end());
      e.data = {0, 0, 0, 0, 0, 0};
      Bytes cpf = build_cpf({{0x00A1, id}, {0x00B1, data}});
      e.data.insert(e.data.end(), cpf.begin(), cpf.end());
      return build_encap(e);
    }
    if (cfg_.slot) message = unconnected_send(message);
    e.command = encap::send_rr_data;
    e.data = {0, 0, 0, 0, 0x0A, 0};
    Bytes cpf = build_cpf({{0x0000, {}}, {0x00B2, message}});
    e.data.insert(e.data.end(), cpf.begin(), cpf.end());
    return build_encap(e);
  }

  void on_data(const Bytes& data) override {
    buffer_.insert(buffer_.end(), data.begin(), data.end());
    while (std::size_t n = encap_length(buffer_)) {
      Bytes packet(buffer_.begin(), buffer_.begin() + static_cast<long>(n));
      buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<long>(n));
      on_packet(packet);
    }
  }

 private:
  enum class Phase { None, Register, ForwardOpen };

  Bytes unconnected_send(const Bytes& message) const {
    MrRequest u;
    u.service = service::unconnected_send;
    u.path = kConnectionManager;
    u.data = {0x0A, 0x05};  // priority / tick time, timeout ticks
    put16(u.data, static_cast<std::uint32_t>(message.size()));
    u.data.insert(u.data.end(), message.begin(), message.end());
    if (message.size() % 2) u.data.push_back(0);
    u.data.push_back(1);  // route path: one word
    u.data.push_back(0);
    u.data.push_back(0x01);  // backplane port, slot
    u.data.push_back(*cfg_.slot);
    return build_mr_request(u);
  }

  void register_session() {
    phase_ = Phase::Register;
    Encap e;
    e.command = encap::register_session;
    e.data = {1, 0, 0, 0};
    send_bytes(build_encap(e));
  }

  void forward_open() {
    phase_ = Phase::ForwardOpen;
    MrRequest fo;
    fo.service = service::forward_open;
    fo.path = kConnectionManager;
    Bytes& d = fo.data;
    d = {0x0A, 0x05};
    put32(d, 0);                     // O->T id: the server picks it
    put32(d, t_o_ = 0x5E000001 + (serial_ << 1));
    put16(d, ++serial_);             // connection serial
    put16(d, 0x1337);                // vendor
    put32(d, 0x5E4B1A00);            // originator serial
    d.insert(d.end(), {0x03, 0, 0, 0});    // timeout multiplier, reserved
    put32(d, 2000000);               // O->T RPI (µs)
    put16(d, 0x43F4);                // point to point, 500 bytes
    put32(d, 2000000);               // T->O RPI
    put16(d, 0x43F4);
    d.push_back(0xA3);               // class 3, application object
    Bytes path = {0x01, static_cast<std::uint8_t>(cfg_.slot.value_or(0)), 0x20, 0x02, 0x24, 0x01};
    d.push_back(static_cast<std::uint8_t>(path.size() / 2));
    d.insert(d.end(), path.begin(), path.end());
    Encap e;
    e.command = encap::send_rr_data;
    e.session = session_;
    e.context = fo_context_ = next_context_++;
    e.data = {0, 0, 0, 0, 0x0A, 0};
    Bytes cpf = build_cpf({{0x0000, {}}, {0x00B2, build_mr_request(fo)}});
    e.data.insert(e.data.end(), cpf.begin(), cpf.end());
    send_bytes(build_encap(e));
  }

  void fail(protocol::Result r, const Bytes& packet) {
    r.response = packet;
    if (waiting()) complete(std::move(r));
    else log(LogKind::Error, {}, r.message);
  }
  void fail(const std::string& message, const Bytes& packet) {
    protocol::Result r;
    r.message = message;
    fail(std::move(r), packet);
  }

  void on_packet(const Bytes& packet) {
    Encap e = parse_encap(packet);
    if (phase_ == Phase::Register && e.command == encap::register_session) {
      phase_ = Phase::None;
      if (e.status != 0 || e.session == 0) {
        fail(tr("RegisterSession failed: encapsulation status 0x{0}", hex(e.status)), packet);
        return;
      }
      session_ = e.session;
      log(LogKind::Info, {}, tr("session {0} registered", session_));
      if (cfg_.connected) forward_open();
      else handshake_done();
      return;
    }
    if (phase_ == Phase::ForwardOpen && e.command == encap::send_rr_data && e.context == fo_context_) {
      phase_ = Phase::None;
      auto reply = unconnected_reply(e, packet);
      if (!reply) return;
      if (reply->general != 0 || reply->data.size() < 8) {
        fail(tr("Forward Open failed: {0}", status_text(reply->general, reply->extended)), packet);
        return;
      }
      o_t_ = le32(reply->data, 0);
      log(LogKind::Info, {}, tr("connection opened: O->T {0}, T->O {1}", o_t_, t_o_));
      handshake_done();
      return;
    }
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    if (step.kind == Step::Kind::ListIdentity) {
      if (e.command != encap::list_identity) {
        log(LogKind::Info, {}, tr("encapsulation command 0x{0} is not the one waited for; discarded", hex(e.command)));
        return;
      }
      protocol::Result r;
      r.response = packet;
      auto items = parse_cpf(e.data, 0);
      if (e.status != 0 || !items || items->empty() || (*items)[0].type != 0x0C) {
        r.message = tr("not a List Identity reply");
        complete(std::move(r));
        return;
      }
      r.status = protocol::Status::Ok;
      complete(std::move(r));
      return;
    }
    std::uint16_t want = cfg_.connected ? encap::send_unit_data : encap::send_rr_data;
    if (e.command != want) {
      log(LogKind::Info, {}, tr("encapsulation command 0x{0} is not the one waited for; discarded", hex(e.command)));
      return;
    }
    if (!cfg_.connected && e.context != context_) {
      log(LogKind::Info, {}, tr("sender context {0} is not the one waited for ({1}); discarded", e.context, context_));
      return;
    }
    if (e.session != session_) {
      fail(tr("session handle {0}, expected {1}", e.session, session_), packet);
      return;
    }
    if (e.status != 0) {
      fail(tr("encapsulation status 0x{0}", hex(e.status)), packet);
      return;
    }
    std::optional<MrReply> reply;
    if (cfg_.connected) {
      auto items = e.data.size() >= 6 ? parse_cpf(e.data, 6) : std::nullopt;
      if (!items || items->size() < 2 || (*items)[0].type != 0x00A1 || (*items)[1].type != 0x00B1 || (*items)[1].data.size() < 2) {
        fail(tr("the common packet format items are not the expected ones"), packet);
        return;
      }
      std::uint32_t seq = le16((*items)[1].data, 0);
      if (seq != sequence_) {
        log(LogKind::Info, {}, tr("sequence count {0} is not the one waited for ({1}); discarded", seq, sequence_));
        return;
      }
      reply = parse_mr_reply(Bytes((*items)[1].data.begin() + 2, (*items)[1].data.end()));
      if (!reply) {
        fail(tr("the CIP reply is too short"), packet);
        return;
      }
    } else {
      reply = unconnected_reply(e, packet);
      if (!reply) return;
    }
    protocol::Result r;
    r.response = packet;
    if (reply->service != (step.message.service | 0x80)) {
      r.message = tr("reply service 0x{0}, expected 0x{1}", hex(reply->service), hex(step.message.service | 0x80u));
      complete(std::move(r));
      return;
    }
    if (reply->general != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = reply->general;
      r.message = status_text(reply->general, reply->extended);
      complete(std::move(r));
      return;
    }
    if (step.reads_tag) {
      const Bytes& d = reply->data;
      std::uint16_t code = d.size() >= 2 ? static_cast<std::uint16_t>(le16(d, 0)) : 0;
      if (code == kStructType && d.size() >= 4) {
        // A structure: STRING values as text, any other structure as its bytes.
        std::uint16_t handle = static_cast<std::uint16_t>(le16(d, 2));
        if (handle == kStringHandle && (d.size() - 4) % 88 == 0) {
          for (std::size_t at = 4; at < d.size(); at += 88) {
            std::size_t len = std::min<std::size_t>(le32(d, at), 82);
            r.values.push_back(std::string(d.begin() + static_cast<long>(at + 4), d.begin() + static_cast<long>(at + 4 + len)));
          }
        } else {
          for (std::size_t at = 4; at < d.size(); ++at) r.values.push_back(d[at]);
        }
        r.status = protocol::Status::Ok;
        complete(std::move(r));
        return;
      }
      auto type = code == kDword ? std::optional<protocol::ValueType>(protocol::ValueType::UDInt) : type_of_code(code);
      if (!type) {
        r.message = tr("the reply has no elementary type code");
        complete(std::move(r));
        return;
      }
      std::size_t size = type_size(*type);
      if ((d.size() - 2) % size != 0) {
        r.message = tr("the reply has {0} data bytes, not whole {1} values", d.size() - 2, protocol::value_type_name(*type));
        complete(std::move(r));
        return;
      }
      for (std::size_t at = 2; at < d.size(); at += size) r.values.push_back(value_from(d, at, *type));
    }
    r.status = protocol::Status::Ok;
    complete(std::move(r));
  }

  // The MR reply in a SendRRData reply; on a broken one ends the request and returns nullopt.
  std::optional<MrReply> unconnected_reply(const Encap& e, const Bytes& packet) {
    if (e.session != session_) {
      fail(tr("session handle {0}, expected {1}", e.session, session_), packet);
      return std::nullopt;
    }
    if (e.status != 0) {
      fail(tr("encapsulation status 0x{0}", hex(e.status)), packet);
      return std::nullopt;
    }
    auto items = e.data.size() >= 6 ? parse_cpf(e.data, 6) : std::nullopt;
    if (!items || items->size() < 2 || (*items)[1].type != 0x00B2) {
      fail(tr("the common packet format items are not the expected ones"), packet);
      return std::nullopt;
    }
    auto reply = parse_mr_reply((*items)[1].data);
    if (!reply) {
      fail(tr("the CIP reply is too short"), packet);
      return std::nullopt;
    }
    return reply;
  }

  static std::string hex(std::uint32_t v) {
    char buf[12];
    std::snprintf(buf, sizeof buf, "%02X", v);
    return buf;
  }

  ClientConfig cfg_;
  Bytes buffer_;
  Phase phase_ = Phase::None;
  std::uint32_t session_ = 0;
  std::uint32_t o_t_ = 0;
  std::uint32_t t_o_ = 0;
  std::uint16_t serial_ = 0;
  std::uint16_t sequence_ = 0;
  std::uint64_t context_ = 0;
  std::uint64_t fo_context_ = 0;
  std::uint64_t next_context_ = 1;
};

// ---------------------------------------------------------------------------------------------
// YAML

// "Counts[3]" -> "Counts", 3. Checked against nothing: the client does not know the server's tags.
std::string tag_text(const YAML::Node& n, const std::string& what) {
  std::string t = text(n, what);
  if (t.empty() || t.find_first_of(" \t") != std::string::npos) fail(n, "\"{0}\" is not a tag name (Speed, Counts[3], Program:Main.Count)", t);
  for (std::size_t open = t.find('['); open != std::string::npos; open = t.find('[', open + 1)) {
    std::size_t close = t.find(']', open);
    std::string inside = close == std::string::npos ? "" : t.substr(open + 1, close - open - 1);
    if (inside.empty() || inside.find_first_not_of("0123456789,") != std::string::npos) {
      fail(n, "\"{0}\" is not a tag name (Speed, Counts[3], Program:Main.Count)", t);
    }
  }
  return t;
}

class EnipProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "enip"; }
  std::string title() const override { return "EtherNet/IP"; }
  std::uint16_t default_port() const override { return 44818; }
  std::vector<std::string> transports() const override { return {"tcp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Tags; }

  std::vector<std::string> client_keys() const override { return {"slot", "connected"}; }
  std::vector<std::string> server_keys() const override { return {"tags", "types", "identity"}; }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["slot"]) o->slot = static_cast<std::uint8_t>(integer_in(root["slot"], "slot", 0, 255));
    if (root["connected"]) {
      std::string v = text(root["connected"], "connected");
      if (v != "true" && v != "false") fail(root["connected"], "connected must be true or false");
      o->connected = v == "true";
    }
    return o;
  }

  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    Controller& c = *o->controller;
    c.add_udt("", {});
    if (!node || !node.IsMap()) return o;
    if (const auto& types = node["types"]) {
      if (!types.IsMap()) fail(types, "types must be a map of structures ({ Motor: { Speed: REAL, Run: BOOL } })");
      for (const auto& kv : types) {
        std::string name = kv.first.as<std::string>();
        if (!kv.second.IsMap()) fail(kv.second, "types must be a map of structures ({ Motor: { Speed: REAL, Run: BOOL } })");
        std::vector<Controller::MemberDecl> members;
        for (const auto& m : kv.second) members.push_back({m.first.as<std::string>(), text(m.second, "type")});
        std::string error = c.add_udt(name, members);
        if (!error.empty()) fail_text(kv.first, error);
      }
    }
    if (const auto& tags = node["tags"]) {
      if (!tags.IsMap()) fail(tags, "tags must be a map of names and types ({ Speed: REAL, Counts: \"DINT[10]\" })");
      for (const auto& kv : tags) {
        std::string error = c.add_tag(kv.first.as<std::string>(), text(kv.second, "type"));
        if (!error.empty()) fail_text(kv.second, error);
      }
    }
    if (const auto& id = node["identity"]) {
      if (!id.IsMap()) fail(id, "identity must be a map: vendor, device_type, product_code, revision, serial, product_name, status");
      check_keys(id, {"vendor", "device_type", "product_code", "revision", "serial", "product_name", "status"});
      Identity& d = c.identity;
      if (id["vendor"]) d.vendor = static_cast<std::uint16_t>(integer_in(id["vendor"], "vendor", 0, 0xFFFF));
      if (id["device_type"]) d.device_type = static_cast<std::uint16_t>(integer_in(id["device_type"], "device_type", 0, 0xFFFF));
      if (id["product_code"]) d.product_code = static_cast<std::uint16_t>(integer_in(id["product_code"], "product_code", 0, 0xFFFF));
      if (id["status"]) d.status = static_cast<std::uint16_t>(integer_in(id["status"], "status", 0, 0xFFFF));
      if (id["serial"]) d.serial = static_cast<std::uint32_t>(integer_in(id["serial"], "serial", 0, 0xFFFFFFFF));
      if (id["revision"]) {
        std::string r = text(id["revision"], "revision");
        auto dot = r.find('.');
        try {
          if (dot == std::string::npos) throw std::invalid_argument("");
          int major = std::stoi(r.substr(0, dot)), minor = std::stoi(r.substr(dot + 1));
          if (major < 0 || major > 255 || minor < 0 || minor > 255) throw std::out_of_range("");
          d.major = static_cast<std::uint8_t>(major);
          d.minor = static_cast<std::uint8_t>(minor);
        } catch (...) {
          fail(id["revision"], "revision must be major.minor (32.11)");
        }
      }
      if (id["product_name"]) {
        d.product_name = text(id["product_name"], "product_name");
        if (d.product_name.size() > 32) fail(id["product_name"], "product_name is at most 32 characters");
      }
    }
    return o;
  }

  std::vector<protocol::AreaInfo> areas(const protocol::Options& o) const override {
    const auto* c = dynamic_cast<const ServerConfig*>(&o);
    return c ? c->controller->areas() : std::vector<protocol::AreaInfo>{};
  }

  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: read, write, write_bit, identity, list_identity or raw");
    check_keys(n, {"read", "write", "write_bit", "bit", "count", "type", "value", "values", "identity", "list_identity", "raw"});
    auto step = std::make_shared<Step>();
    MrRequest& m = step->message;
    if (n["raw"]) {
      auto bytes = parse_hex(text(n["raw"], "raw"));
      auto req = bytes ? parse_mr_request(*bytes) : std::nullopt;
      if (!req) fail(n["raw"], "raw must be a CIP request in hex: service, path size, path, data (\"4C 03 91 03 41 42 43 00 01 00\")");
      m = *req;
      step->reads_tag = m.service == service::read_tag || m.service == service::read_tag_fragmented;
      return step;
    }
    if (n["list_identity"]) {
      step->kind = Step::Kind::ListIdentity;
      return step;
    }
    if (n["identity"]) {
      m.service = service::get_attributes_all;
      m.path = logical_path(0x01, 1);
      return step;
    }
    if (n["read"]) {
      m.service = service::read_tag;
      m.path = symbolic_path(tag_text(n["read"], "read"));
      put16(m.data, n["count"] ? static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, 65535)) : 1);
      step->reads_tag = true;
      return step;
    }
    if (n["write_bit"]) {
      // Read Modify Write: one bit of an integer tag (or of a BOOL array's DWORD) set or cleared.
      m.service = service::read_modify_write;
      m.path = symbolic_path(tag_text(n["write_bit"], "write_bit"));
      if (!n["bit"] || !n["value"]) fail(n, "write_bit needs bit and value ({ write_bit: Flags, bit: 3, value: 1 })");
      std::string tname = n["type"] ? text(n["type"], "type") : "DINT";
      std::size_t size;
      if (tname == "DWORD" || tname == "dword") {
        size = 4;
      } else {
        auto t = protocol::parse_value_type(tname);
        if (!t || protocol::is_real(*t) || *t == protocol::ValueType::Bool) fail(n["type"], "write_bit takes an integer type or DWORD");
        size = type_size(*t);
      }
      auto bit = static_cast<std::uint32_t>(integer_in(n["bit"], "bit", 0, static_cast<long long>(size * 8 - 1)));
      bool on = integer_in(n["value"], "value", 0, 1) == 1;
      put16(m.data, static_cast<std::uint32_t>(size));
      for (std::size_t k = 0; k < size; ++k) m.data.push_back(on && bit / 8 == k ? static_cast<std::uint8_t>(1u << (bit % 8)) : 0);
      for (std::size_t k = 0; k < size; ++k) m.data.push_back(!on && bit / 8 == k ? static_cast<std::uint8_t>(~(1u << (bit % 8))) : 0xFF);
      return step;
    }
    if (n["write"] && n["type"] && text(n["type"], "type") == "STRING") {
      // STRING values: the ASCIISTRING82 structure (LEN, DATA[82]) for each text.
      m.service = service::write_tag;
      m.path = symbolic_path(tag_text(n["write"], "write"));
      const auto& v = n["values"] ? n["values"] : n["value"];
      if (!v) fail(n, "write needs value or values");
      std::vector<std::string> texts;
      if (v.IsSequence()) {
        for (const auto& x : v) texts.push_back(text(x, "value"));
      } else {
        texts.push_back(text(v, "value"));
      }
      put16(m.data, kStructType);
      put16(m.data, kStringHandle);
      put16(m.data, static_cast<std::uint32_t>(texts.size()));
      for (const auto& t : texts) {
        if (t.size() > 82) fail(v, "a STRING holds at most 82 characters");
        put32(m.data, static_cast<std::uint32_t>(t.size()));
        Bytes data(84, 0);
        std::copy(t.begin(), t.end(), data.begin());
        m.data.insert(m.data.end(), data.begin(), data.end());
      }
      return step;
    }
    if (n["write"]) {
      m.service = service::write_tag;
      m.path = symbolic_path(tag_text(n["write"], "write"));
      if (!n["value"] && !n["values"]) fail(n, "write needs value or values");
      auto values = number_list(n["values"] ? n["values"] : n["value"]);
      if (values.empty()) fail(n, "write needs value or values");
      protocol::ValueType type = protocol::ValueType::DInt;
      bool dword = n["type"] && (text(n["type"], "type") == "DWORD" || text(n["type"], "type") == "dword");
      if (dword) {
        type = protocol::ValueType::UDInt;
      } else if (n["type"]) {
        auto t = protocol::parse_value_type(text(n["type"], "type"));
        if (!t) fail(n["type"], "unknown type \"{0}\" (BOOL, SINT, INT, DINT, LINT, USINT, UINT, UDINT, ULINT, REAL, LREAL)", n["type"].Scalar());
        type = *t;
      } else {
        for (const auto& v : values) {
          if (!v.is_number_integer()) type = protocol::ValueType::Real;
        }
      }
      put16(m.data, dword ? kDword : type_code(type));
      put16(m.data, static_cast<std::uint32_t>(values.size()));
      protocol::Memory one({{"v", type, static_cast<std::uint32_t>(values.size())}});
      for (std::size_t i = 0; i < values.size(); ++i) {
        std::string error = one.set_json(0, i, values[i]);
        if (!error.empty()) fail_text(n["values"] ? n["values"] : n["value"], error);
        put_value(m.data, one, 0, i);
      }
      return step;
    }
    fail(n, "request needs read, write, write_bit, identity, list_identity or raw");
  }

  std::optional<std::uint32_t> parse_function(const std::string& text) const override {
    auto s = parse_service(text);
    if (!s) return std::nullopt;
    return *s;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (auto s : known_services()) out.push_back(service_name(s));
    return out;
  }
  std::string function_name(std::uint32_t code) const override {
    return code <= 0xFF ? service_name(static_cast<std::uint8_t>(code)) : std::to_string(code);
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<EnipProtocol>(); }

}  // namespace sekimori::enip
