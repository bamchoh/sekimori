#pragma once
// Runs the built-in server on its own thread, for `sekimori serve`: a device under
// test (a client) connects to it, and its faults can be changed while it runs.
// Safe to use from several threads (the HTTP API serves each request on its own).
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <asio.hpp>

#include "../log_buffer.hpp"
#include "../modbus/server.hpp"
#include "../transport/tcp.hpp"
#include "../transport/udp.hpp"
#include "config.hpp"

namespace sekimori::scenario {

class ServerHost {
 public:
  explicit ServerHost(LogBuffer& log) : log_(log) {}
  ~ServerHost() { stop(); }
  ServerHost(const ServerHost&) = delete;
  ServerHost& operator=(const ServerHost&) = delete;

  // Returns an error, or "".
  std::string start(const ServerConfig& config);
  void stop();
  bool running() const;

  ServerConfig config() const;
  std::string listen_text() const;
  std::vector<FaultRule> faults() const;
  void set_faults(std::vector<FaultRule> faults);

 private:
  void stop_locked();
  std::string listen_text_locked() const;

  mutable std::mutex mutex_;
  LogBuffer& log_;
  ServerConfig config_;
  std::unique_ptr<asio::io_context> io_;
  std::unique_ptr<transport::TcpListener> tcp_;
  std::unique_ptr<transport::UdpServer> udp_;
  std::shared_ptr<modbus::Server> server_;
  std::thread thread_;
  std::uint16_t port_ = 0;
};

void apply_initial_data(modbus::DataStore& store, const std::vector<InitialData>& data);

}  // namespace sekimori::scenario
