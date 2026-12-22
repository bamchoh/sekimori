#include "protocol.hpp"

#include <map>

#include "../byte_order.hpp"
#include "../i18n.hpp"
#include "../protocol/request_client.hpp"
#include "../protocol/server_base.hpp"
#include "../yaml_util.hpp"
#include "cip.hpp"
#include "io.hpp"

namespace sekimori::enip {

using namespace yaml_util;

namespace {

const Bytes kConnectionManager = {0x20, 0x06, 0x24, 0x01};
const std::string kIoRole = "io";  // the UDP listener for I/O data
const std::string kDiscoveryRole = "discovery";  // the UDP listener for List Identity broadcasts
constexpr std::size_t kUnconnectedReply = 504;

// Scenario keys: `slot` (send through the backplane to this slot, in an Unconnected Send; or, when
// connected, in the Forward Open's path) and `connected` (Forward Open, then connected messages).
struct ClientConfig : protocol::Options {
  std::optional<std::uint8_t> slot;
  bool connected = false;
};

// Server keys: `types` (structures), `tags` ({ Name: TYPE, Name: "TYPE[n]" }), `identity`, and for
// I/O `assemblies` and `io` (io.hpp).
struct ServerConfig : protocol::Options {
  std::shared_ptr<Controller> controller = std::make_shared<Controller>();
  std::shared_ptr<IoConfig> io = std::make_shared<IoConfig>();
};

struct Step : protocol::Request {
  enum class Kind { Message, ListIdentity } kind = Kind::Message;
  MrRequest message;
  bool reads_tag = false;  // the reply is a type code and values
};

// ---------------------------------------------------------------------------------------------
// Server

struct Connection {
  std::uint32_t t_o = 0;  // the id the server sends with
  std::uint16_t serial = 0;
  std::size_t max_reply = kUnconnectedReply;  // reply data that fits in the T->O size
};

// Encapsulation packets say their length (24-byte header + length field).
protocol::FrameCutter make_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    if (b.size() < encap_header) return protocol::Measured::need_more();
    return protocol::Measured::frame(encap_header + get_le16(b, 2));
  });
}

struct SessionState {
  protocol::FrameCutter cutter = make_cutter();
  std::uint32_t handle = 0;
  std::map<std::uint32_t, Connection> connections;  // by the O->T id the client sends with
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    std::shared_ptr<const IoConfig> io_config;
    if (const auto* o = options<ServerConfig>()) {
      controller_ = o->controller;
      io_config = o->io;
    }
    if (!controller_) controller_ = std::make_shared<Controller>();
    if (controller_->udts.empty()) controller_->add_udt("", {});
    if (io_config && io_config->enabled()) {
      io_log_ = io_config->log_packets;
      Adapter::Hooks hooks;
      hooks.log = [this](LogKind kind, const std::string& peer, const std::string& text) { log(kind, peer, text); };
      hooks.fault = [this](const FaultRequest& request, const std::string& peer) {
        auto rule = settings().faults ? settings().faults->select(request) : std::nullopt;
        if (rule) log(LogKind::Fault, peer, fault_action_name(rule->action));
        return rule;
      };
      hooks.open_peer = [this](const std::string& host, std::uint16_t port, std::string& error) {
        if (!settings().open_peer) {
          error = tr("no I/O port");
          return transport::ChannelPtr();
        }
        return settings().open_peer(kIoRole, host, port, error);
      };
      adapter_ = std::make_shared<Adapter>(io, io_config, controller_, memory(), std::move(hooks));
    }
  }

  void stop() override {
    if (adapter_) adapter_->stop();
    ServerBase::stop();
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    if (s->role == kIoRole) {
      if (adapter_) adapter_->receive(data, s->peer);
      return;
    }
    if (s->role == kDiscoveryRole) {
      on_discovery(s, data);
      return;
    }
    for (auto& packet : frames(s, s->cutter, data)) on_packet(s, parse_encap(packet));
  }

  bool log_traffic(const SessionT& s) const override { return s.role != kIoRole || io_log_; }

 private:
  void reply_encap(const SessionPtr& s, const Encap& e, const std::optional<FaultRule>& rule = std::nullopt) {
    Bytes out = build_encap(e);
    protocol::ResponseFaults faults;
    faults.bad_checksum = [](Bytes& b) {
      std::uint16_t len = static_cast<std::uint16_t>(get_le16(b, 2) - 1);  // one byte short
      b[2] = static_cast<std::uint8_t>(len);
      b[3] = static_cast<std::uint8_t>(len >> 8);
    };
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  // A datagram on the encapsulation port: only what needs no session (List Identity, List Services,
  // List Interfaces), as RSLinx and other tools broadcast it to find controllers.
  void on_discovery(const SessionPtr& s, const Bytes& data) {
    if (data.size() < encap_header || data.size() != encap_header + get_le16(data, 2)) return;
    Encap req = parse_encap(data);
    if (req.command == encap::list_identity || req.command == encap::list_services || req.command == encap::list_interfaces) {
      on_packet(s, req);
    }
  }

  // The address of this computer that peers at `host` use, or 0.
  std::uint32_t local_address(const std::string& host) {
    std::error_code ec;
    auto address = asio::ip::make_address_v4(host, ec);
    if (ec) return 0;
    asio::ip::udp::socket probe(io());
    probe.connect({address, 9}, ec);  // sends nothing: it only picks the route
    if (ec) return 0;
    auto local = probe.local_endpoint(ec);
    return ec || !local.address().is_v4() ? 0 : local.address().to_v4().to_uint();
  }

  void on_packet(const SessionPtr& s, const Encap& req) {
    const auto& peer = s->peer;
    Encap r;
    r.command = req.command;
    r.session = req.session;
    r.context = req.context;
    switch (req.command) {
      case encap::nop:
        return;
      case encap::list_identity:
        r.data = identity_item(controller_->identity, 44818, local_address(host_of(peer)));
        reply_encap(s, r);
        return;
      case encap::list_services: {
        Bytes d;
        put_le16(d, 1);       // version
        put_le16(d, 0x0120);  // CIP over TCP, class 0/1 over UDP
        std::string name = "Communications";
        name.resize(16, '\0');
        d.insert(d.end(), name.begin(), name.end());
        r.data = build_cpf({{0x0100, d}});
        reply_encap(s, r);
        return;
      }
      case encap::list_interfaces:
        r.data = build_cpf({});
        reply_encap(s, r);
        return;
      case encap::register_session:
        if (req.data.size() != 4) {
          r.status = encap::invalid_length;
        } else if (get_le16(req.data, 0) != 1) {
          r.status = encap::unsupported_version;
          r.data = req.data;
        } else {
          s->handle = r.session = next_handle_++;
          r.data = req.data;
          log(LogKind::Info, peer, tr("session {0} registered", s->handle));
        }
        reply_encap(s, r);
        return;
      case encap::unregister_session:
        log(LogKind::Info, peer, tr("session {0} unregistered", req.session));
        s->channel->close();
        return;
      case encap::send_rr_data:
      case encap::send_unit_data:
        break;
      default:
        log(LogKind::Error, peer, tr("encapsulation command 0x{0} is not supported", hex4(req.command)));
        r.status = encap::invalid_command;
        reply_encap(s, r);
        return;
    }
    if (s->handle == 0 || req.session != s->handle) {
      log(LogKind::Error, peer, tr("session handle {0} is not registered", req.session));
      r.status = encap::invalid_session;
      reply_encap(s, r);
      return;
    }
    auto items = req.data.size() >= 6 ? parse_cpf(req.data, 6) : std::nullopt;
    bool connected = req.command == encap::send_unit_data;
    std::uint16_t want_addr = connected ? 0x00A1 : 0x0000, want_data = connected ? 0x00B1 : 0x00B2;
    if (!items || items->size() < 2 || (*items)[0].type != want_addr || (*items)[1].type != want_data ||
        (connected && ((*items)[0].data.size() != 4 || (*items)[1].data.size() < 2))) {
      log(LogKind::Error, peer, tr("the common packet format items are not the expected ones"));
      r.status = encap::incorrect_data;
      reply_encap(s, r);
      return;
    }
    Bytes message = (*items)[1].data;
    std::vector<CpfItem> extra_items(items->begin() + 2, items->end()), extra_reply;
    std::uint32_t sequence = 0;
    Connection conn;
    if (connected) {
      std::uint32_t id = get_le32((*items)[0].data, 0);
      auto it = s->connections.find(id);
      if (it == s->connections.end()) {
        log(LogKind::Error, peer, tr("connection id {0} is not open; no response", id));
        return;
      }
      conn = it->second;
      sequence = get_le16(message, 0);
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
        out = forward_open(s, *mr, extra_items, extra_reply);
      } else if (to_cm && mr->service == service::forward_close) {
        out = forward_close(s, *mr);
      } else if (path && path->class_id == 0x04u && path->tag.empty()) {
        out = adapter_ ? adapter_->assembly_service(*mr, *path) : MrReply{static_cast<std::uint8_t>(mr->service | 0x80), status::path_unknown, {}, {}};
      } else {
        out = process(memory(), *controller_, *mr, connected ? conn.max_reply : kUnconnectedReply);
      }
      rule = select_fault(s, fault_request(memory(), *controller_, *mr));
    }
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t code) {
      out.general = static_cast<std::uint8_t>(code);
      out.extended.clear();
      out.data.clear();
    };
    faults.wrong_transaction_id = [&] {
      if (connected) sequence = (sequence + 1) & 0xFFFF;
      else r.context += 1;
    };
    faults.wrong_unit = [&] { r.session += 1; };
    faults.wrong_function = [&] { out.service = static_cast<std::uint8_t>(((out.service + 1) & 0x7F) | 0x80); };
    faults.edit(rule);
    Bytes body = build_mr_reply(out);
    std::vector<CpfItem> reply_items;
    if (connected) {
      Bytes id, data;
      put_le32(id, conn.t_o);
      put_le16(data, sequence);
      data.insert(data.end(), body.begin(), body.end());
      reply_items = {{0x00A1, id}, {0x00B1, data}};
    } else {
      reply_items = {{0x0000, {}}, {0x00B2, body}};
      reply_items.insert(reply_items.end(), extra_reply.begin(), extra_reply.end());
    }
    r.data = {0, 0, 0, 0, 0, 0};  // interface handle, timeout
    Bytes cpf = build_cpf(reply_items);
    r.data.insert(r.data.end(), cpf.begin(), cpf.end());
    reply_encap(s, r, rule);
  }

  MrReply forward_open(const SessionPtr& s, const MrRequest& req, const std::vector<CpfItem>& items,
                       std::vector<CpfItem>& reply_items) {
    MrReply r;
    r.service = static_cast<std::uint8_t>(req.service | 0x80);
    bool large = req.service == service::large_forward_open;
    const Bytes& d = req.data;
    auto fo = parse_forward_open(d, large);
    if (!fo) {
      r.general = status::not_enough_data;
      return r;
    }
    if (fo->transport_class() == 1) {
      // An I/O connection (implicit messaging).
      if (!adapter_) {
        log(LogKind::Error, s->peer, tr("Forward Open refused: {0}", tr("the server file declares no assemblies")));
        r.general = status::connection_failure;
        r.extended = {0x0117};
        return r;
      }
      return adapter_->open(req, *fo, host_of(s->peer), s->peer, items, reply_items);
    }
    std::uint32_t o_t = next_connection_++;
    std::uint32_t t_o = fo->t_o_id;
    std::uint16_t serial = fo->serial;
    // The T->O size counts the sequence count (2) and the reply header (4).
    std::size_t max_reply = fo->t_o.size > 6 ? fo->t_o.size - 6 : kUnconnectedReply;
    s->connections[o_t] = Connection{t_o, serial, max_reply};
    put_le32(r.data, o_t);
    put_le32(r.data, t_o);
    r.data.insert(r.data.end(), d.begin() + 10, d.begin() + 18);  // serial, vendor, originator serial
    put_le32(r.data, fo->o_t_rpi);  // O->T API = RPI
    put_le32(r.data, fo->t_o_rpi);  // T->O API
    r.data.push_back(0);
    r.data.push_back(0);
    log(LogKind::Info, s->peer, tr("connection opened: O->T {0}, T->O {1}", o_t, t_o));
    return r;
  }

  MrReply forward_close(const SessionPtr& s, const MrRequest& req) {
    MrReply r;
    r.service = static_cast<std::uint8_t>(req.service | 0x80);
    const Bytes& d = req.data;
    if (d.size() < 10) {
      r.general = status::not_enough_data;
      return r;
    }
    std::uint16_t serial = static_cast<std::uint16_t>(get_le16(d, 2));
    if (adapter_ && adapter_->close(serial, static_cast<std::uint16_t>(get_le16(d, 4)), get_le32(d, 6), s->peer)) {
      r.data.assign(d.begin() + 2, d.begin() + 10);
      r.data.push_back(0);
      r.data.push_back(0);
      return r;
    }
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

  // "tcp 192.168.0.5:50123" -> "192.168.0.5"
  static std::string host_of(const std::string& peer) {
    std::string h = peer;
    if (auto sp = h.find(' '); sp != std::string::npos) h = h.substr(sp + 1);
    if (auto colon = h.rfind(':'); colon != std::string::npos) h = h.substr(0, colon);
    return h;
  }

  std::shared_ptr<Controller> controller_;
  std::shared_ptr<Adapter> adapter_;
  bool io_log_ = false;
  std::uint32_t next_handle_ = 0x10000001;
  std::uint32_t next_connection_ = 0x20000001;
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
      put_le32(id, o_t_);
      sequence_ = static_cast<std::uint16_t>(sequence_ + 1);
      put_le16(data, sequence_);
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
    put_le16(u.data, static_cast<std::uint32_t>(message.size()));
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
    put_le32(d, 0);                     // O->T id: the server picks it
    put_le32(d, t_o_ = 0x5E000001 + (serial_ << 1));
    put_le16(d, ++serial_);             // connection serial
    put_le16(d, 0x1337);                // vendor
    put_le32(d, 0x5E4B1A00);            // originator serial
    d.insert(d.end(), {0x03, 0, 0, 0});    // timeout multiplier, reserved
    put_le32(d, 2000000);               // O->T RPI (µs)
    put_le16(d, 0x43F4);                // point to point, 500 bytes
    put_le32(d, 2000000);               // T->O RPI
    put_le16(d, 0x43F4);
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
      o_t_ = get_le32(reply->data, 0);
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
      std::uint32_t seq = get_le16((*items)[1].data, 0);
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
      std::uint16_t code = d.size() >= 2 ? static_cast<std::uint16_t>(get_le16(d, 0)) : 0;
      if (code == kStructType && d.size() >= 4) {
        // A structure: STRING values as text, any other structure as its bytes.
        std::uint16_t handle = static_cast<std::uint16_t>(get_le16(d, 2));
        if (handle == kStringHandle && (d.size() - 4) % 88 == 0) {
          for (std::size_t at = 4; at < d.size(); at += 88) {
            std::size_t len = std::min<std::size_t>(get_le32(d, at), 82);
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
  std::vector<std::string> server_keys() const override { return {"tags", "types", "identity", "assemblies", "io"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("slot", tr("Slot"), 0, 255, tr("none")),
      protocol::switch_field("connected", tr("Connected messages"), false)};
  }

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
    parse_io(node, *o);
    return o;
  }

  // `io: { port, input_only, listen_only, run_idle, multicast, log_packets }` and
  // `assemblies: { 100: [Status, Speed], 150: Out, 101: 32 }`.
  static void parse_io(const YAML::Node& node, ServerConfig& o) {
    IoConfig& io = *o.io;
    auto flag = [](const YAML::Node& n, const char* what) {
      std::string v = text(n, what);
      if (v != "true" && v != "false") fail(n, "{0} must be true or false", what);
      return v == "true";
    };
    if (const auto& n = node["io"]) {
      if (!n.IsMap()) fail(n, "io must be a map: port, input_only, listen_only, run_idle, multicast, log_packets");
      check_keys(n, {"port", "input_only", "listen_only", "run_idle", "multicast", "log_packets"});
      if (n["port"]) io.port = static_cast<std::uint16_t>(integer_in(n["port"], "port", 1, 65535));
      if (n["input_only"]) io.input_only = static_cast<std::uint32_t>(integer_in(n["input_only"], "input_only", 1, 65535));
      if (n["listen_only"]) io.listen_only = static_cast<std::uint32_t>(integer_in(n["listen_only"], "listen_only", 1, 65535));
      if (n["run_idle"]) io.run_idle = flag(n["run_idle"], "run_idle");
      if (n["log_packets"]) io.log_packets = flag(n["log_packets"], "log_packets");
      if (n["multicast"]) {
        std::string t = text(n["multicast"], "multicast");
        unsigned a, b, c, d;
        char extra;
        if (std::sscanf(t.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4 || a < 224 || a > 239 || b > 255 || c > 255 || d > 224) {
          fail(n["multicast"], "multicast must be the first of 32 IPv4 multicast addresses (239.192.1.0)");
        }
        io.multicast = a << 24 | b << 16 | c << 8 | d;
      }
    }
    const auto& as = node["assemblies"];
    if (!as) return;
    if (!as.IsMap()) fail(as, "assemblies must be a map of instances and tags ({ 100: [Status, Speed], 150: Out, 101: 32 })");
    for (const auto& kv : as) {
      auto instance = static_cast<std::uint32_t>(integer_in(kv.first, "assembly instance", 1, 65535));
      if (instance == io.input_only || instance == io.listen_only) {
        fail(kv.first, "assembly {0} is the input only or listen only connection point", instance);
      }
      if (io.assemblies.count(instance)) fail(kv.first, "assembly {0} is declared twice", instance);
      Assembly a;
      const auto& v = kv.second;
      if (v.IsSequence()) {
        for (const auto& m : v) a.members.push_back(text(m, "tag"));
        if (a.members.empty()) fail(v, "assembly {0} has no tags", instance);
      } else if (v.IsScalar() && !v.Scalar().empty() && v.Scalar().find_first_not_of("0123456789") == std::string::npos) {
        auto size = integer_in(v, "assembly size", 1, 65000);
        std::string name = "Assembly" + std::to_string(instance);
        std::string error = o.controller->add_tag(name, "SINT[" + std::to_string(size) + "]");
        if (!error.empty()) fail_text(v, error);
        a.members.push_back(name);
      } else {
        a.members.push_back(text(v, "tag"));
      }
      io.assemblies[instance] = std::move(a);
    }
    std::string error = resolve_assemblies(io, *o.controller);
    if (!error.empty()) fail_text(as, error);
  }

  std::vector<protocol::ChannelSpec> extra_listeners(const protocol::Options& o) const override {
    const auto* c = dynamic_cast<const ServerConfig*>(&o);
    std::vector<protocol::ChannelSpec> out{{kDiscoveryRole, "udp", 0, true}};
    if (c && c->io->enabled()) out.push_back({kIoRole, "udp", c->io->port});
    return out;
  }

  // Names for people, shown beside the YAML names.
  std::string function_title(const std::string& n) const override {
    if (n == "read_tag") return tr("Read Tag");
    if (n == "write_tag") return tr("Write Tag");
    if (n == "read_tag_fragmented") return tr("Read Tag Fragmented");
    if (n == "write_tag_fragmented") return tr("Write Tag Fragmented");
    if (n == "multiple_service") return tr("Multiple Service Packet");
    if (n == "get_attributes_all") return tr("Get Attributes All");
    if (n == "get_attribute_single") return tr("Get Attribute Single");
    if (n == "set_attribute_single") return tr("Set Attribute Single");
    if (n == "get_instance_attribute_list") return tr("Get Instance Attribute List");
    if (n == "forward_open") return tr("Forward Open");
    if (n == "large_forward_open") return tr("Large Forward Open");
    if (n == "forward_close") return tr("Forward Close");
    if (n == "get_attribute_list") return tr("Get Attribute List");
    if (n == "io") return tr("I/O data (implicit)");
    return {};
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
      put_le16(m.data, n["count"] ? static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, 65535)) : 1);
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
      put_le16(m.data, static_cast<std::uint32_t>(size));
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
      put_le16(m.data, kStructType);
      put_le16(m.data, kStringHandle);
      put_le16(m.data, static_cast<std::uint32_t>(texts.size()));
      for (const auto& t : texts) {
        if (t.size() > 82) fail(v, "a STRING holds at most 82 characters");
        put_le32(m.data, static_cast<std::uint32_t>(t.size()));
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
      put_le16(m.data, dword ? kDword : type_code(type));
      put_le16(m.data, static_cast<std::uint32_t>(values.size()));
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
    if (text == "io") return kIoFunction;
    auto s = parse_service(text);
    if (!s) return std::nullopt;
    return *s;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (auto s : known_services()) out.push_back(service_name(s));
    out.push_back("io");
    return out;
  }
  std::string function_name(std::uint32_t code) const override {
    if (code == kIoFunction) return "io";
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
