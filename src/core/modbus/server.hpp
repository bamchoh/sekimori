#pragma once
// A Modbus server (slave) that can misbehave on purpose (see FaultInjector).
// It answers on every channel attached to it: accepted TCP connections, UDP peers,
// a serial port, or one end of a loopback pair.
#include <memory>
#include <optional>

#include <asio.hpp>

#include "../fault.hpp"
#include "../protocol/server_base.hpp"
#include "frame.hpp"
#include "pdu.hpp"

namespace sekimori::modbus {

struct ServerOptions {
  Mode mode = Mode::Tcp;
  std::optional<std::uint8_t> unit;  // answer only this unit id (unset = any)
  int rtu_gap_ms = 20;               // RTU: a gap this long ends a frame of unknown length
};

// Per channel: Modbus keeps its own framer (RTU cuts frames by gaps as well as by length).
struct SessionState {
  std::optional<Framer> framer;
  std::shared_ptr<asio::steady_timer> gap;
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  // memory: laid out as memory_areas() (made when null).
  static std::shared_ptr<Server> create(asio::io_context& io, ServerOptions options,
                                        std::shared_ptr<protocol::Memory> memory = nullptr,
                                        std::shared_ptr<FaultInjector> faults = nullptr);
  Server(asio::io_context& io, ServerOptions options, protocol::ServerSettings settings)
      : ServerBase(io, std::move(settings)), options_(options) {}

 protected:
  void on_attached(const SessionPtr& s) override;
  void on_data(const SessionPtr& s, const Bytes& data) override;
  void on_closed(const SessionPtr& s) override;

 private:
  void cut(const SessionPtr& s, const Framer::Output& out);
  void on_frame(const SessionPtr& s, const Bytes& frame);
  void respond(const SessionPtr& s, const Adu& request, Bytes response_pdu);

  ServerOptions options_;
};

}  // namespace sekimori::modbus
