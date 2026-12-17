#pragma once
// A Modbus server (slave) that can misbehave on purpose (see FaultInjector).
// It answers on every channel attached to it: accepted TCP connections, UDP peers,
// a serial port, or one end of a loopback pair.
#include <memory>
#include <optional>
#include <set>

#include <asio.hpp>

#include "../fault.hpp"
#include "../log.hpp"
#include "../protocol/protocol.hpp"
#include "../transport/channel.hpp"
#include "frame.hpp"
#include "pdu.hpp"

namespace sekimori::modbus {

struct ServerOptions {
  Mode mode = Mode::Tcp;
  std::optional<std::uint8_t> unit;  // answer only this unit id (unset = any)
  int rtu_gap_ms = 20;               // RTU: a gap this long ends a frame of unknown length
};

class Server : public protocol::Server, public std::enable_shared_from_this<Server> {
 public:
  // memory: laid out as memory_areas() (made when null).
  static std::shared_ptr<Server> create(asio::io_context& io, ServerOptions options,
                                        std::shared_ptr<protocol::Memory> memory = nullptr,
                                        std::shared_ptr<FaultInjector> faults = nullptr);

  void attach(transport::ChannelPtr channel, const std::string& role = "main") override;
  // Closes every attached channel.
  void stop() override;

  void set_log(LogSink sink) override { log_ = std::move(sink); }
  protocol::Memory& memory() { return *store_; }
  FaultInjector& faults() { return *faults_; }
  std::size_t channel_count() const { return sessions_.size(); }

 private:
  struct Session;
  Server(asio::io_context& io, ServerOptions options, std::shared_ptr<protocol::Memory> store,
         std::shared_ptr<FaultInjector> faults);
  void on_frame(const std::shared_ptr<Session>& s, const Bytes& frame);
  void respond(const std::shared_ptr<Session>& s, const Adu& request, Bytes response_pdu);
  void log(LogKind kind, const std::string& peer, Bytes data, std::string text);

  asio::io_context& io_;
  ServerOptions options_;
  std::shared_ptr<protocol::Memory> store_;
  std::shared_ptr<FaultInjector> faults_;
  std::set<std::shared_ptr<Session>> sessions_;
  LogSink log_;
};

}  // namespace sekimori::modbus
