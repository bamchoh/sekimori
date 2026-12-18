#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>

#include <asio.hpp>

#include "channel.hpp"

namespace sekimori::transport {

// A UDP socket that talks to one remote endpoint. Returns nullptr and sets error on failure.
// local_port 0 picks a free port.
ChannelPtr udp_open(asio::io_context& io, const std::string& host, std::uint16_t port, std::string& error,
                    std::uint16_t local_port = 0);

// A bound UDP socket. Each remote endpoint that sends a datagram becomes a channel
// (replies on that channel go back to that endpoint).
class UdpServer {
 public:
  explicit UdpServer(asio::io_context& io);
  ~UdpServer();

  std::string listen(const std::string& host, std::uint16_t port, std::function<void(ChannelPtr)> on_peer);
  void stop();
  // The channel to host:port (an IPv4 address, unicast or multicast), as if it had sent a datagram:
  // on_peer gets a new one. For a protocol that sends first. nullptr and an error if host is bad.
  // On the io_context's thread.
  ChannelPtr peer_to(const std::string& host, std::uint16_t port, std::string& error);
  std::uint16_t port() const { return port_; }

 private:
  class Peer;
  void receive_next();

  asio::io_context& io_;
  asio::ip::udp::socket socket_;
  asio::ip::udp::endpoint from_;
  std::array<std::uint8_t, 65536> buffer_{};
  std::map<asio::ip::udp::endpoint, std::shared_ptr<Peer>> peers_;
  std::function<void(ChannelPtr)> on_peer_;
  std::uint16_t port_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace sekimori::transport
