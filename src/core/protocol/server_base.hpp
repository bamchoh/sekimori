#pragma once
// The common part of a protocol's server. Derive from ServerBase<State> and write only what the
// protocol does with bytes; the base keeps the rest:
//
//   - a Session per attached channel (TCP connection, UDP peer, serial port, loopback end), with
//     the protocol's own State in it (a frame cutter, a session handle, ...)
//   - the log: connected / disconnected, every received and sent byte, faults
//   - stop(): closes every channel
//   - faults: select_fault() picks the rule for a request and logs it; ResponseFaults (below)
//     changes the response for the protocol's own actions; reply() applies the byte-level ones
//
//   struct MyState { protocol::FrameCutter cutter{measure}; };
//   class MyServer : public protocol::ServerBase<MyState> {
//    public:
//     using ServerBase::ServerBase;
//    protected:
//     void on_data(const SessionPtr& s, const Bytes& data) override {
//       for (auto& frame : frames(s, s->cutter, data)) {
//         Bytes answer = ...;                                   // from memory()
//         auto rule = select_fault(s, FaultRequest{...});
//         reply(s, std::move(answer), rule);
//       }
//     }
//   };
//
// Everything runs on the io_context's thread (attach, the channel's handlers, stop).
// docs/adding-a-protocol.md has the whole walk-through; tools/protocol_template is a complete one.
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <asio.hpp>

#include "../i18n.hpp"
#include "frame_cutter.hpp"
#include "protocol.hpp"

namespace sekimori::protocol {

struct NoState {};

// One attached channel and the protocol's state for it.
template <class State>
struct Session : State {
  transport::ChannelPtr channel;
  std::string role;  // "main" or an extra listener's role
  std::string peer;  // channel->peer(), kept for the log after the channel closed
};

// How a protocol changes its response for the fault actions that are its own (the byte-level
// ones are common: reply() does them). Set a function for each action the protocol supports,
// and list the same actions in Protocol::supports (supports_fault below).
//
//   protocol::ResponseFaults faults;
//   faults.exception = [&](std::uint32_t code) { response.status = code; response.data.clear(); };
//   faults.wrong_unit = [&] { response.unit += 1; };
//   faults.edit(rule);                         // before building the bytes
//   Bytes out = build(response);
//   faults.finish(rule, out);                  // bad_checksum works on the built bytes
//   reply(s, std::move(out), rule);
struct ResponseFaults {
  std::function<void(std::uint32_t code)> exception;  // answer with this error code instead
  std::function<void()> wrong_transaction_id;         // the id that pairs a response with its request
  std::function<void()> wrong_unit;                   // unit, station, node, session
  std::function<void()> wrong_function;               // the function or service in the response
  std::function<void(Bytes&)> bad_checksum;           // the built response: a wrong checksum or length

  // Before the response is built: exception, wrong_transaction_id, wrong_unit, wrong_function.
  void edit(const std::optional<FaultRule>& rule) const {
    if (!rule) return;
    switch (rule->action) {
      case FaultAction::Exception:
        if (exception) exception(rule->exc_code);
        break;
      case FaultAction::WrongTransactionId:
        if (wrong_transaction_id) wrong_transaction_id();
        break;
      case FaultAction::WrongUnit:
        if (wrong_unit) wrong_unit();
        break;
      case FaultAction::WrongFunction:
        if (wrong_function) wrong_function();
        break;
      default:
        break;
    }
  }
  // After the response is built: bad_checksum.
  void finish(const std::optional<FaultRule>& rule, Bytes& built) const {
    if (rule && rule->action == FaultAction::BadChecksum && bad_checksum) bad_checksum(built);
  }
};

// For Protocol::supports: true for the common actions and those listed.
inline bool supports_fault(FaultAction action, std::initializer_list<FaultAction> own) {
  if (is_common_fault_action(action)) return true;
  for (auto a : own) {
    if (a == action) return true;
  }
  return false;
}

template <class State = NoState>
class ServerBase : public Server, public std::enable_shared_from_this<ServerBase<State>> {
 public:
  using SessionT = Session<State>;
  using SessionPtr = std::shared_ptr<SessionT>;

  ServerBase(asio::io_context& io, ServerSettings settings) : io_(io), settings_(std::move(settings)) {}

  void attach(transport::ChannelPtr channel, const std::string& role) override {
    auto s = std::make_shared<SessionT>();
    s->channel = channel;
    s->role = role;
    s->peer = channel->peer();
    sessions_.insert(s);
    std::weak_ptr<ServerBase> weak = this->shared_from_this();
    std::weak_ptr<SessionT> ws = s;  // the channel owns these handlers: no cycle
    log(LogKind::Info, s->peer, tr("connected"));
    on_attached(s);
    if (role == "main" && settings_.on_connection) settings_.on_connection(true);
    transport::ChannelEvents ev;
    ev.on_data = [weak, ws](const Bytes& data) {
      auto self = weak.lock();
      auto s = ws.lock();
      if (!self || !s) return;
      if (self->log_traffic(*s)) self->log(LogKind::Rx, s->peer, {}, data);
      self->on_data(s, data);
    };
    ev.on_sent = [weak, ws, peer = s->peer](const Bytes& data) {
      auto self = weak.lock();
      if (!self) return;
      auto s = ws.lock();
      if (!s || self->log_traffic(*s)) self->log(LogKind::Tx, peer, {}, data);
    };
    ev.on_closed = [weak, ws, peer = s->peer](const std::string& reason) {
      auto self = weak.lock();
      if (!self) return;
      self->log(LogKind::Info, peer, tr("disconnected: {0}", reason));
      if (auto s = ws.lock()) {
        self->on_closed(s);
        if (s->role == "main" && self->settings_.on_connection) self->settings_.on_connection(false);
        self->sessions_.erase(s);
      }
    };
    channel->start(std::move(ev));
  }

  void stop() override {
    auto sessions = sessions_;
    for (auto& s : sessions) s->channel->abort();
  }

  void set_log(LogSink sink) override { log_ = std::move(sink); }
  std::size_t session_count() const { return sessions_.size(); }

 protected:
  // Bytes arrived on a session's channel (already logged).
  virtual void on_data(const SessionPtr& s, const Bytes& data) = 0;
  // A channel was attached (before any data) / closed (before its session is dropped).
  virtual void on_attached(const SessionPtr&) {}
  virtual void on_closed(const SessionPtr&) {}
  // Whether every byte on this session is logged (false for cyclic data, like EtherNet/IP I/O).
  virtual bool log_traffic(const SessionT&) const { return true; }

  // The whole frames in data: a datagram is one frame (checked against the cutter's measure),
  // a stream is cut. Errors are logged; on a broken stream the buffered bytes are dropped, so
  // say so in the measure's error.
  // A protocol that must answer a broken stream (FINS/TCP sends an error and closes) uses the
  // cutter itself.
  std::vector<Bytes> frames(const SessionPtr& s, FrameCutter& cutter, const Bytes& data) {
    std::vector<Bytes> out;
    std::string error;
    if (s->channel->is_datagram()) {
      if (cutter.check_datagram(data, error)) {
        out.push_back(data);
      } else {
        log(LogKind::Error, s->peer, tr("{0}, no response", error));
      }
      return out;
    }
    if (!cutter.feed(data, out, error)) log(LogKind::Error, s->peer, error);
    return out;
  }

  // The fault rule for a request (or none); a selected rule is logged.
  std::optional<FaultRule> select_fault(const SessionPtr& s, const FaultRequest& request) {
    auto rule = settings_.faults ? settings_.faults->select(request) : std::nullopt;
    if (rule) log(LogKind::Fault, s->peer, fault_action_name(rule->action));
    return rule;
  }

  // Sends a response, with the rule's byte-level action (delay, no response, corrupt, ...).
  void reply(const SessionPtr& s, Bytes bytes, const std::optional<FaultRule>& rule = std::nullopt) {
    send_faulted(io_, s->channel, std::move(bytes), rule);
  }

  void log(LogKind kind, const std::string& peer, std::string text, Bytes data = {}) {
    if (!log_) return;
    LogEntry e;
    e.source = "server";
    e.kind = kind;
    e.peer = peer;
    e.data = std::move(data);
    e.text = std::move(text);
    log_(e);
  }
  void info(const SessionPtr& s, std::string text) { log(LogKind::Info, s->peer, std::move(text)); }
  void error(const SessionPtr& s, std::string text) { log(LogKind::Error, s->peer, std::move(text)); }

  asio::io_context& io() { return io_; }
  const ServerSettings& settings() const { return settings_; }
  Memory& memory() { return *settings_.memory; }
  // The protocol's server options (from parse_server_options), or null.
  template <class O>
  const O* options() const {
    return dynamic_cast<const O*>(settings_.options.get());
  }

 private:
  asio::io_context& io_;
  ServerSettings settings_;
  std::set<SessionPtr> sessions_;
  LogSink log_;
};

}  // namespace sekimori::protocol
