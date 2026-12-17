#include "../i18n.hpp"
#include "server.hpp"

namespace sekimori::modbus {

struct Server::Session {
  explicit Session(asio::io_context& io, transport::ChannelPtr ch, Mode mode)
      : channel(std::move(ch)), framer(mode, Framer::Side::Request), gap(io) {}
  transport::ChannelPtr channel;
  Framer framer;
  asio::steady_timer gap;
};

std::shared_ptr<Server> Server::create(asio::io_context& io, ServerOptions options, std::shared_ptr<protocol::Memory> store,
                                       std::shared_ptr<FaultInjector> faults) {
  return std::shared_ptr<Server>(new Server(io, options, std::move(store), std::move(faults)));
}

Server::Server(asio::io_context& io, ServerOptions options, std::shared_ptr<protocol::Memory> store,
               std::shared_ptr<FaultInjector> faults)
    : io_(io),
      options_(options),
      store_(store ? std::move(store) : std::make_shared<protocol::Memory>(memory_areas())),
      faults_(faults ? std::move(faults) : std::make_shared<FaultInjector>()) {}

void Server::log(LogKind kind, const std::string& peer, Bytes data, std::string text) {
  if (!log_) return;
  LogEntry e;
  e.source = "server";
  e.kind = kind;
  e.peer = peer;
  e.data = std::move(data);
  e.text = std::move(text);
  log_(e);
}

void Server::attach(transport::ChannelPtr channel, const std::string&) {
  auto s = std::make_shared<Session>(io_, channel, options_.mode);
  asio::post(io_, [self = shared_from_this(), s] { self->sessions_.insert(s); });
  std::weak_ptr<Server> weak = shared_from_this();
  std::weak_ptr<Session> ws = s;
  std::string peer = channel->peer();
  log(LogKind::Info, peer, {}, tr("connected"));
  transport::ChannelEvents ev;
  ev.on_data = [weak, ws](const Bytes& data) {
    auto self = weak.lock();
    auto s = ws.lock();
    if (!self || !s) return;
    self->log(LogKind::Rx, s->channel->peer(), data, "");
    Framer::Output out;
    if (s->channel->is_datagram()) {
      s->framer.feed_datagram(data, out);
    } else {
      s->framer.feed(data, out);
    }
    for (auto& e : out.errors) self->log(LogKind::Error, s->channel->peer(), {}, e);
    for (auto& f : out.frames) self->on_frame(s, f);
    if (self->options_.mode == Mode::Rtu && s->framer.has_pending()) {
      s->gap.expires_after(std::chrono::milliseconds(self->options_.rtu_gap_ms));
      s->gap.async_wait([weak, ws](std::error_code ec) {
        auto self = weak.lock();
        auto s = ws.lock();
        if (ec || !self || !s) return;
        Framer::Output idle;
        s->framer.flush_idle(idle);
        for (auto& e : idle.errors) self->log(LogKind::Error, s->channel->peer(), {}, e);
        for (auto& f : idle.frames) self->on_frame(s, f);
      });
    }
  };
  ev.on_sent = [weak, peer](const Bytes& data) {
    if (auto self = weak.lock()) self->log(LogKind::Tx, peer, data, "");
  };
  ev.on_closed = [weak, ws, peer](const std::string& reason) {
    auto self = weak.lock();
    if (!self) return;
    self->log(LogKind::Info, peer, {}, tr("disconnected: {0}", reason));
    if (auto s = ws.lock()) {
      s->gap.cancel();
      self->sessions_.erase(s);
    }
  };
  channel->start(std::move(ev));
}

void Server::stop() {
  auto sessions = sessions_;
  for (auto& s : sessions) s->channel->abort();
}

void Server::on_frame(const std::shared_ptr<Session>& s, const Bytes& frame) {
  std::string error;
  auto adu = parse_adu(options_.mode, frame, error);
  if (!adu) {
    log(LogKind::Error, s->channel->peer(), {}, tr("{0}, no response", error));
    return;
  }
  if (options_.mode == Mode::Tcp && adu->protocol_id != 0) {
    log(LogKind::Error, s->channel->peer(), {}, tr("protocol id is not 0, no response"));
    return;
  }
  if (adu->pdu.empty()) {
    log(LogKind::Error, s->channel->peer(), {}, tr("empty PDU, no response"));
    return;
  }
  bool broadcast = options_.mode != Mode::Tcp && adu->unit == 0;
  if (!broadcast && options_.unit && *options_.unit != adu->unit) {
    log(LogKind::Info, s->channel->peer(), {}, tr("unit {0} is not ours, no response", adu->unit));
    return;
  }
  Bytes response = process_request(*store_, adu->pdu);
  if (broadcast) return;  // Modbus over serial line: broadcasts are not answered
  respond(s, *adu, std::move(response));
}

void Server::respond(const std::shared_ptr<Session>& s, const Adu& request, Bytes pdu) {
  auto rule = faults_->select(fault_request(request.pdu, request.unit));
  Adu response{request.transaction_id, 0, request.unit, std::move(pdu)};
  auto ch = s->channel;
  if (rule) {
    log(LogKind::Fault, ch->peer(), {}, fault_action_name(rule->action));
    // Modbus's own actions change the response; the byte-level ones are common (send_faulted).
    switch (rule->action) {
      case FaultAction::Exception:
        response.pdu = {static_cast<std::uint8_t>(request.pdu[0] | 0x80), static_cast<std::uint8_t>(rule->exc_code)};
        break;
      case FaultAction::WrongTransactionId:
        response.transaction_id = static_cast<std::uint16_t>(response.transaction_id + 1);
        break;
      case FaultAction::WrongUnit:
        response.unit = static_cast<std::uint8_t>(response.unit + 1);
        break;
      case FaultAction::WrongFunction:
        response.pdu[0] = static_cast<std::uint8_t>(((response.pdu[0] & 0x7F) % 0x7F) + 1) | (response.pdu[0] & 0x80);
        break;
      default:
        break;
    }
  }
  Bytes bytes = build_adu(options_.mode, response);
  if (rule && rule->action == FaultAction::BadChecksum) {
    if (options_.mode == Mode::Rtu) {
      bytes.back() ^= 0xFF;
    } else if (options_.mode == Mode::Ascii) {
      // The LRC's last hex digit, changed to another digit.
      std::uint8_t& c = bytes[bytes.size() - 3];
      c = c == '0' ? '1' : '0';
    } else {
      bytes[5] = static_cast<std::uint8_t>(bytes[5] + 1);  // MBAP length one too long
    }
  }
  protocol::send_faulted(io_, ch, std::move(bytes), rule);
}

}  // namespace sekimori::modbus
