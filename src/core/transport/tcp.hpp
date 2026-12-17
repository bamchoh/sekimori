#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

#include <asio.hpp>

#include "channel.hpp"

namespace sekimori::transport {

// Connects to host:port. Calls done exactly once, on the io_context's thread:
// with a channel, or with nullptr and the reason (refused, timed out, ...).
void tcp_connect(asio::io_context& io, const std::string& host, std::uint16_t port,
                 std::chrono::milliseconds timeout,
                 std::function<void(ChannelPtr, const std::string& error)> done);

// Accepts TCP connections and hands each one over as a channel.
class TcpListener {
 public:
  explicit TcpListener(asio::io_context& io);
  ~TcpListener();

  // Starts listening. Port 0 picks a free port (see port()). Returns an error, or "".
  std::string listen(const std::string& host, std::uint16_t port, std::function<void(ChannelPtr)> on_accept);
  void stop();
  std::uint16_t port() const { return port_; }

 private:
  void accept_next();

  asio::io_context& io_;
  asio::ip::tcp::acceptor acceptor_;
  std::function<void(ChannelPtr)> on_accept_;
  std::uint16_t port_ = 0;
};

}  // namespace sekimori::transport
