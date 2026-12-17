#pragma once
// A channel moves bytes between two ends. It knows nothing about protocols:
// a TCP connection, a UDP peer, a serial port and an in-memory loopback all look the same.
//
// Threading: a channel belongs to one asio io_context. Its handlers run on that
// io_context's thread. send() and close() may be called from any thread (they post).
#include <functional>
#include <memory>
#include <string>

#include "../bytes.hpp"

namespace sekimori::transport {

struct ChannelEvents {
  std::function<void(const Bytes&)> on_data;          // bytes arrived
  std::function<void(const Bytes&)> on_sent;          // bytes were handed to the OS (for logs)
  std::function<void(const std::string&)> on_closed;  // the channel closed; why
};

class Channel {
 public:
  virtual ~Channel() = default;

  // Begin delivering events. Call once.
  virtual void start(ChannelEvents events) = 0;
  // Queue bytes to send. Sends happen in order. Ignored after close.
  virtual void send(Bytes data) = 0;
  // Close after the queued bytes are sent.
  virtual void close() = 0;
  // Close now, dropping queued bytes.
  virtual void abort() = 0;

  virtual bool is_open() const = 0;
  // A datagram channel delivers each received datagram as one on_data call.
  virtual bool is_datagram() const { return false; }
  // Who is at the other end ("tcp 127.0.0.1:502", "serial COM3", ...).
  virtual std::string peer() const = 0;
};

using ChannelPtr = std::shared_ptr<Channel>;

}  // namespace sekimori::transport
