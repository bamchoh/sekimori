#include "client.hpp"

namespace sekimori::modbus {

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

std::shared_ptr<Client> Client::create(asio::io_context& io, transport::ChannelPtr channel, ClientOptions options) {
  auto c = std::shared_ptr<Client>(new Client(io, std::move(channel), options));
  c->start();
  return c;
}

Client::Client(asio::io_context& io, transport::ChannelPtr channel, ClientOptions options)
    : io_(io),
      channel_(std::move(channel)),
      options_(options),
      framer_(options.mode, Framer::Side::Response),
      timer_(io),
      gap_(io) {}

void Client::log(LogKind kind, Bytes data, std::string text) {
  if (!log_) return;
  LogEntry e;
  e.source = "client";
  e.kind = kind;
  e.peer = channel_->peer();
  e.data = std::move(data);
  e.text = std::move(text);
  log_(e);
}

void Client::start() {
  std::weak_ptr<Client> weak = shared_from_this();
  transport::ChannelEvents ev;
  ev.on_data = [weak](const Bytes& d) {
    if (auto self = weak.lock()) self->on_data(d);
  };
  ev.on_sent = [weak](const Bytes& d) {
    if (auto self = weak.lock()) self->log(LogKind::Tx, d, "");
  };
  ev.on_closed = [weak](const std::string& reason) {
    auto self = weak.lock();
    if (!self) return;
    self->closed_ = true;
    self->closed_reason_ = reason;
    self->log(LogKind::Info, {}, "disconnected: " + reason);
    self->fail_all("connection closed: " + reason);
  };
  channel_->start(std::move(ev));
}

void Client::close() { channel_->close(); }

void Client::request(Request request, std::function<void(Result)> done) {
  asio::post(io_, [self = shared_from_this(), request = std::move(request), done = std::move(done)]() mutable {
    Pending p;
    p.request = std::move(request);
    p.done = std::move(done);
    self->queue_.push_back(std::move(p));
    if (!self->waiting_) self->send_next();
  });
}

void Client::send_next() {
  while (!waiting_ && !queue_.empty()) {
    Pending& p = queue_.front();
    Result r;
    if (closed_) {
      r.message = "not connected: " + closed_reason_;
      finish(std::move(r));
      continue;
    }
    std::string error;
    auto pdu = encode_request(p.request, error);
    if (!pdu) {
      r.message = error;
      finish(std::move(r));
      continue;
    }
    p.transaction_id = next_tid_++;
    if (next_tid_ == 0) next_tid_ = 1;
    p.adu = build_adu(options_.mode, Adu{p.transaction_id, 0, options_.unit, *pdu});
    framer_.reset();  // anything left over belongs to an earlier request
    p.sent_at = std::chrono::steady_clock::now();
    channel_->send(p.adu);
    waiting_ = true;

    if (options_.mode == Mode::Rtu && options_.unit == 0) {
      // Broadcast: no response comes.
      Result ok;
      ok.status = Status::Ok;
      ok.message = "broadcast (no response expected)";
      finish(std::move(ok));
      continue;
    }
    std::weak_ptr<Client> weak = shared_from_this();
    timer_.expires_after(std::chrono::milliseconds(options_.timeout_ms));
    timer_.async_wait([weak, tid = p.transaction_id](std::error_code ec) {
      auto self = weak.lock();
      if (ec || !self || !self->waiting_ || self->queue_.front().transaction_id != tid) return;
      Result r;
      r.status = Status::Timeout;
      r.message = "no response within " + std::to_string(self->options_.timeout_ms) + " ms";
      self->framer_.reset();
      self->finish(std::move(r));
    });
  }
}

void Client::on_data(const Bytes& data) {
  log(LogKind::Rx, data, "");
  if (!waiting_) {
    log(LogKind::Info, {}, "no request is waiting; discarded");
    return;
  }
  Framer::Output out;
  if (channel_->is_datagram()) {
    framer_.feed_datagram(data, out);
  } else {
    framer_.feed(data, out);
  }
  for (auto& e : out.errors) {
    if (!waiting_) break;
    Result r;
    r.message = e;
    finish(std::move(r));
  }
  for (auto& f : out.frames) {
    if (!waiting_) break;
    on_frame(f);
  }
  if (waiting_ && options_.mode == Mode::Rtu && framer_.has_pending()) {
    std::weak_ptr<Client> weak = shared_from_this();
    gap_.expires_after(std::chrono::milliseconds(options_.rtu_gap_ms));
    gap_.async_wait([weak](std::error_code ec) {
      auto self = weak.lock();
      if (ec || !self || !self->waiting_) return;
      Framer::Output idle;
      self->framer_.flush_idle(idle);
      for (auto& e : idle.errors) {
        if (!self->waiting_) break;
        Result r;
        r.message = e;
        self->finish(std::move(r));
      }
      for (auto& f : idle.frames) {
        if (!self->waiting_) break;
        self->on_frame(f);
      }
    });
  }
}

void Client::on_frame(const Bytes& frame) {
  Pending& p = queue_.front();
  Result r;
  r.response = frame;
  std::string error;
  auto adu = parse_adu(options_.mode, frame, error);
  if (!adu) {
    r.message = error;
    finish(std::move(r));
    return;
  }
  if (options_.mode == Mode::Tcp) {
    if (adu->transaction_id != p.transaction_id || adu->protocol_id != 0) {
      log(LogKind::Info, {}, "transaction id " + std::to_string(adu->transaction_id) + " is not the one waited for (" +
                                 std::to_string(p.transaction_id) + "); discarded");
      return;
    }
  }
  if (adu->unit != options_.unit) {
    r.message = "response unit id " + std::to_string(adu->unit) + ", expected " + std::to_string(options_.unit);
    finish(std::move(r));
    return;
  }
  auto data = decode_response(p.request, adu->pdu, error);
  if (!data) {
    r.message = error;
    finish(std::move(r));
    return;
  }
  if (data->is_exception) {
    r.status = Status::Exception;
    r.exception_code = data->exception_code;
    r.message = exception_name(data->exception_code);
  } else {
    r.status = Status::Ok;
    r.words = std::move(data->words);
    r.bits = std::move(data->bits);
  }
  finish(std::move(r));
}

void Client::finish(Result r) {
  Pending p = std::move(queue_.front());
  queue_.pop_front();
  if (waiting_) {
    r.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p.sent_at).count();
    r.request = p.adu;
  }
  waiting_ = false;
  timer_.cancel();
  gap_.cancel();
  if (r.status == Status::Error) framer_.reset();
  if (r.status != Status::Ok) log(r.status == Status::Error ? LogKind::Error : LogKind::Info, {}, std::string(status_name(r.status)) + ": " + r.message);
  if (p.done) p.done(std::move(r));
  // Next request goes out after the current handler has returned.
  asio::post(io_, [weak = std::weak_ptr<Client>(shared_from_this())] {
    if (auto self = weak.lock()) self->send_next();
  });
}

void Client::fail_all(const std::string& reason) {
  timer_.cancel();
  gap_.cancel();
  while (!queue_.empty()) {
    Result r;
    r.message = reason;
    finish(std::move(r));
  }
}

}  // namespace sekimori::modbus
