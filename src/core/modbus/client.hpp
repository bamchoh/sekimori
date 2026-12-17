#pragma once
// A Modbus client (master). One request at a time; further requests wait in a queue.
//
// How it behaves when things go wrong (each case ends the request with a status):
//   ok         a response that fits the request
//   exception  the server answered with an exception response
//   timeout    no fitting response within timeout_ms. The connection stays open.
//              A response that arrives later is discarded (TCP: its transaction id
//              is old; RTU: no request is waiting).
//   error      a response that does not fit (CRC, length, unit id, function code,
//              write echo), the connection closed, or the request could not be sent.
//              The receive buffer is discarded.
// Responses with another transaction id (TCP) are discarded while waiting, not errors.
#include <chrono>
#include <deque>
#include <functional>
#include <memory>

#include <asio.hpp>

#include "../log.hpp"
#include "../transport/channel.hpp"
#include "frame.hpp"
#include "pdu.hpp"

namespace sekimori::modbus {

enum class Status { Ok, Exception, Timeout, Error };
const char* status_name(Status s);
std::optional<Status> parse_status(const std::string& text);

struct Result {
  Status status = Status::Error;
  std::string message;
  std::uint8_t exception_code = 0;
  std::vector<std::uint16_t> words;
  std::vector<bool> bits;
  Bytes request;        // the ADU sent
  Bytes response;       // the ADU received (empty if none)
  double elapsed_ms = 0;
};

struct ClientOptions {
  Mode mode = Mode::Tcp;
  std::uint8_t unit = 1;
  int timeout_ms = 1000;
  int rtu_gap_ms = 20;
};

class Client : public std::enable_shared_from_this<Client> {
 public:
  static std::shared_ptr<Client> create(asio::io_context& io, transport::ChannelPtr channel, ClientOptions options);

  // done runs on the io_context's thread.
  void request(Request request, std::function<void(Result)> done);
  void close();
  bool is_open() const { return channel_->is_open(); }
  void set_log(LogSink sink) { log_ = std::move(sink); }
  ClientOptions& options() { return options_; }

 private:
  struct Pending {
    Request request;
    std::function<void(Result)> done;
    Bytes adu;
    std::uint16_t transaction_id = 0;
    std::chrono::steady_clock::time_point sent_at;
  };
  Client(asio::io_context& io, transport::ChannelPtr channel, ClientOptions options);
  void start();
  void send_next();
  void on_data(const Bytes& data);
  void on_frame(const Bytes& frame);
  void finish(Result result);
  void fail_all(const std::string& reason);
  void log(LogKind kind, Bytes data, std::string text);

  asio::io_context& io_;
  transport::ChannelPtr channel_;
  ClientOptions options_;
  Framer framer_;
  asio::steady_timer timer_;
  asio::steady_timer gap_;
  std::deque<Pending> queue_;
  bool waiting_ = false;  // queue_.front() was sent and awaits its response
  bool closed_ = false;
  std::string closed_reason_;
  std::uint16_t next_tid_ = 1;
  LogSink log_;
};

}  // namespace sekimori::modbus
