#pragma once
// The common part of a client that sends one request at a time and waits for its response:
// a queue, the timeout timer, the time taken, the log, and failing every waiting request when the
// channel closes. A protocol's client derives from it and does the bytes: it builds a request
// (encode), reads what arrives (on_data) and ends the request with complete().
//
// A protocol that needs a handshake before the first request (FINS/TCP's node address,
// EtherNet/IP's RegisterSession) returns false from ready(): begin_handshake() is then called once,
// the request's timeout runs over the handshake too, and handshake_done() sends the request.
#include <chrono>
#include <deque>
#include <functional>
#include <memory>

#include <asio.hpp>

#include "frame_cutter.hpp"
#include "protocol.hpp"

namespace sekimori::protocol {

class RequestClient : public Client, public std::enable_shared_from_this<RequestClient> {
 public:
  RequestClient(asio::io_context& io, transport::ChannelPtr channel, int timeout_ms);
  // Call once, right after make_shared.
  void start();

  void request(const RequestPtr& request, std::function<void(Result)> done) override;
  void close() override { channel_->close(); }
  void set_log(LogSink sink) override { log_ = std::move(sink); }

 protected:
  struct Pending {
    RequestPtr request;
    std::function<void(Result)> done;
    Bytes sent;
    std::chrono::steady_clock::time_point sent_at;
  };

  // The bytes for the front request; nullopt and an error ends it with Error, unsent.
  virtual std::optional<Bytes> encode(Pending& p, std::string& error) = 0;
  // Bytes arrived. Call complete() when they end the waiting request; discard otherwise.
  virtual void on_data(const Bytes& data) = 0;
  // A request ended by timeout or error: forget partial frames (and a handshake in progress).
  virtual void reset() {}
  virtual bool ready() const { return true; }
  virtual void begin_handshake() {}

  // Ends the waiting request (or the handshake's) with r; fills in request bytes and time.
  void complete(Result r);
  void handshake_done();
  bool waiting() const { return waiting_; }
  Pending& current() { return queue_.front(); }
  void send_bytes(Bytes bytes) { channel_->send(std::move(bytes)); }
  void log(LogKind kind, Bytes data, std::string text);

  // For on_data: the whole frames in data, given to on_frame one by one (a datagram is one frame,
  // checked against the cutter's measure; a stream is cut). Bytes the cutter refuses end the
  // waiting request with Error (the bytes in its response), or are logged when none waits.
  //
  //   void on_data(const Bytes& data) override {
  //     frames(cutter_, data, [&](const Bytes& f) { on_frame(f); });
  //   }
  void frames(FrameCutter& cutter, const Bytes& data, const std::function<void(const Bytes&)>& on_frame);

  asio::io_context& io_;
  transport::ChannelPtr channel_;
  int timeout_ms_;

 private:
  void send_next();
  void transmit();
  void fail_all(const std::string& reason);

  asio::steady_timer timer_;
  std::deque<Pending> queue_;
  bool waiting_ = false;      // queue_.front() was sent (or its handshake begun) and awaits an answer
  bool handshaking_ = false;
  bool closed_ = false;
  std::string closed_reason_;
  std::uint64_t serial_ = 0;  // the request the timer is for
  LogSink log_;
};

}  // namespace sekimori::protocol
