#pragma once
// Runs the built-in server on its own thread, for `sekimori serve`: a device under
// test (a client) connects to it, and its faults can be changed while it runs.
// Safe to use from several threads (the HTTP API serves each request on its own).
#include <filesystem>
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

  // Returns an error, or "". A relative `persist` file is found under base_dir.
  std::string start(const ServerConfig& config, const std::filesystem::path& base_dir = {});
  void stop();
  bool running() const;

  ServerConfig config() const;
  std::string listen_text() const;
  std::vector<FaultRule> faults() const;
  void set_faults(std::vector<FaultRule> faults);

  // The memory of the running server. Return an error, or "".
  std::string read_memory(const std::string& area, std::uint16_t address, std::uint32_t count,
                          std::vector<std::uint16_t>& values) const;
  std::string write_memory(const std::string& area, std::uint16_t address, const std::vector<std::uint16_t>& values);

 private:
  void stop_locked();
  void save_values();     // writes persist_path_ when the values changed (io thread or stopped)
  void schedule_save();
  std::string listen_text_locked() const;

  mutable std::mutex mutex_;
  LogBuffer& log_;
  ServerConfig config_;
  std::unique_ptr<asio::io_context> io_;
  std::unique_ptr<transport::TcpListener> tcp_;
  std::unique_ptr<transport::UdpServer> udp_;
  std::shared_ptr<modbus::Server> server_;
  std::shared_ptr<modbus::DataStore> store_;
  std::shared_ptr<Simulator> simulator_;
  std::unique_ptr<asio::steady_timer> save_timer_;
  std::filesystem::path persist_path_;
  std::string saved_;  // what persist_path_ holds
  std::thread thread_;
  std::uint16_t port_ = 0;
};

void apply_initial_data(modbus::DataStore& store, const std::vector<InitialData>& data);

}  // namespace sekimori::scenario
