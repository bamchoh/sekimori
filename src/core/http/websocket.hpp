#pragma once
// The server side of a WebSocket (RFC 6455), only as much as the UI needs:
// the handshake, and sending text frames and pings. Frames from the browser are not read.
#include <string>
#include <string_view>

#include <asio.hpp>

namespace sekimori::http {

// The Sec-WebSocket-Accept value for a Sec-WebSocket-Key.
std::string websocket_accept(std::string_view key);
std::string sha1(std::string_view data);  // 20 raw bytes
std::string base64(std::string_view data);

class WebSocket {
 public:
  explicit WebSocket(asio::ip::tcp::socket& socket) : socket_(socket) {}
  // False when the connection is gone.
  bool send_text(std::string_view text);
  bool ping();

 private:
  bool send_frame(std::uint8_t opcode, std::string_view payload);
  asio::ip::tcp::socket& socket_;
};

}  // namespace sekimori::http
