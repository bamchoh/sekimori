#include "request_client.hpp"

#include "../i18n.hpp"

namespace sekimori::protocol {

RequestClient::RequestClient(asio::io_context& io, transport::ChannelPtr channel, int timeout_ms)
    : io_(io), channel_(std::move(channel)), timeout_ms_(timeout_ms), timer_(io) {}

void RequestClient::log(LogKind kind, Bytes data, std::string text) {
  if (!log_) return;
  LogEntry e;
  e.source = "client";
  e.kind = kind;
  e.peer = channel_->peer();
  e.data = std::move(data);
  e.text = std::move(text);
  log_(e);
}

void RequestClient::start() {
  std::weak_ptr<RequestClient> weak = shared_from_this();
  transport::ChannelEvents ev;
  ev.on_data = [weak](const Bytes& d) {
    auto self = weak.lock();
    if (!self) return;
    self->log(LogKind::Rx, d, "");
    self->on_data(d);
  };
  ev.on_sent = [weak](const Bytes& d) {
    if (auto self = weak.lock()) self->log(LogKind::Tx, d, "");
  };
  ev.on_closed = [weak](const std::string& reason) {
    auto self = weak.lock();
    if (!self) return;
    self->closed_ = true;
    self->closed_reason_ = reason;
    self->log(LogKind::Info, {}, tr("disconnected: {0}", reason));
    self->fail_all(tr("connection closed: {0}", reason));
  };
  channel_->start(std::move(ev));
}

void RequestClient::request(const RequestPtr& request, std::function<void(Result)> done) {
  asio::post(io_, [self = shared_from_this(), request, done = std::move(done)]() mutable {
    self->queue_.push_back(Pending{request, std::move(done), {}, {}});
    if (!self->waiting_) self->send_next();
  });
}

void RequestClient::send_next() {
  while (!waiting_ && !queue_.empty()) {
    if (closed_) {
      Result r;
      r.message = tr("not connected: {0}", closed_reason_);
      complete(std::move(r));
      continue;
    }
    Pending& p = queue_.front();
    p.sent_at = std::chrono::steady_clock::now();
    waiting_ = true;
    std::uint64_t serial = ++serial_;
    timer_.expires_after(std::chrono::milliseconds(timeout_ms_));
    timer_.async_wait([weak = std::weak_ptr<RequestClient>(shared_from_this()), serial](std::error_code ec) {
      auto self = weak.lock();
      if (ec || !self || !self->waiting_ || self->serial_ != serial) return;
      Result r;
      r.status = Status::Timeout;
      r.message = self->handshaking_ ? tr("no answer to the handshake within {0} ms", self->timeout_ms_)
                                     : tr("no response within {0} ms", self->timeout_ms_);
      self->complete(std::move(r));
    });
    if (!ready()) {
      if (!handshaking_) {
        handshaking_ = true;
        begin_handshake();
      }
      return;
    }
    transmit();
  }
}

void RequestClient::transmit() {
  Pending& p = queue_.front();
  std::string error;
  auto bytes = encode(p, error);
  if (!bytes) {
    Result r;
    r.message = error;
    waiting_ = false;  // nothing was sent: no time, no request bytes
    timer_.cancel();
    complete(std::move(r));
    return;
  }
  p.sent = *bytes;
  channel_->send(std::move(*bytes));
}

void RequestClient::handshake_done() {
  handshaking_ = false;
  if (waiting_ && !queue_.empty()) transmit();
}

void RequestClient::complete(Result r) {
  if (queue_.empty()) return;
  Pending p = std::move(queue_.front());
  queue_.pop_front();
  if (waiting_) {
    r.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p.sent_at).count();
    r.request = p.sent;
  }
  waiting_ = false;
  ++serial_;
  timer_.cancel();
  if (r.status == Status::Timeout || r.status == Status::Error) {
    handshaking_ = false;
    reset();
  }
  if (r.status != Status::Ok) {
    log(r.status == Status::Error ? LogKind::Error : LogKind::Info, {}, std::string(status_name(r.status)) + ": " + r.message);
  }
  if (p.done) p.done(std::move(r));
  asio::post(io_, [weak = std::weak_ptr<RequestClient>(shared_from_this())] {
    if (auto self = weak.lock()) self->send_next();
  });
}

void RequestClient::fail_all(const std::string& reason) {
  timer_.cancel();
  while (!queue_.empty()) {
    Result r;
    r.message = reason;
    complete(std::move(r));
  }
}


void RequestClient::frames(FrameCutter& cutter, const Bytes& data, const std::function<void(const Bytes&)>& on_frame) {
  std::vector<Bytes> cut;
  std::string error;
  bool ok = true;
  if (channel_->is_datagram()) {
    ok = cutter.check_datagram(data, error);
    if (ok) cut.push_back(data);
  } else {
    ok = cutter.feed(data, cut, error);
  }
  for (const auto& f : cut) on_frame(f);
  if (ok) return;
  if (!waiting()) {
    log(LogKind::Error, {}, error);
    return;
  }
  Result r;
  r.message = error;
  r.response = data;
  complete(std::move(r));
}

}  // namespace sekimori::protocol
