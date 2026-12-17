#pragma once
// The built-in server, for any protocol.
//
// ServerInstance: one server on an io_context: the values (protocol::Memory), the protocol's
// server, the fault rules, the simulate rules, and the listeners (the main endpoint plus the
// protocol's extra ones). The scenario runner and ServerHost both use it.
//
// ServerHost: a ServerInstance on its own thread, for "Start as server": a device under test
// (a client) connects to it, and its faults and values can be changed while it runs.
// Safe to use from several threads (the HTTP API serves each request on its own).
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <asio.hpp>

#include "../log_buffer.hpp"
#include "../protocol/protocol.hpp"
#include "../transport/tcp.hpp"
#include "../transport/udp.hpp"
#include "config.hpp"

namespace sekimori::scenario {

class ServerInstance {
 public:
  // memory: laid out as config.areas(), with the data already in it.
  ServerInstance(asio::io_context& io, const ServerConfig& config, std::shared_ptr<protocol::Memory> memory, LogSink log);
  ~ServerInstance();
  ServerInstance(const ServerInstance&) = delete;
  ServerInstance& operator=(const ServerInstance&) = delete;

  // Listens on config.listen and the protocol's extra listeners. Returns an error, or "".
  std::string listen();
  // Starts the simulate rules.
  void start_simulate();
  // Answers on a channel (the built-in target's loopback end, an extra channel).
  void attach(transport::ChannelPtr channel, const std::string& role);
  // Closes the listeners and channels. Call on the io_context's thread.
  void stop();

  protocol::Memory& memory() { return *memory_; }
  const std::shared_ptr<protocol::Memory>& memory_ptr() const { return memory_; }
  FaultInjector& faults() { return *faults_; }
  const ServerConfig& config() const { return config_; }
  // "tcp 127.0.0.1:502", plus extra listeners: "tcp 0.0.0.0:44818, udp 0.0.0.0:2222".
  std::string listen_text() const;

 private:
  std::string listen_on(const std::string& type, const std::string& host, std::uint16_t port, const std::string& role);

  asio::io_context& io_;
  ServerConfig config_;
  protocol::OptionsPtr options_;
  std::shared_ptr<protocol::Memory> memory_;
  std::shared_ptr<FaultInjector> faults_;
  std::shared_ptr<protocol::Server> server_;
  std::shared_ptr<Simulator> simulator_;
  std::vector<std::unique_ptr<transport::TcpListener>> tcp_;
  std::vector<std::unique_ptr<transport::UdpServer>> udp_;
  std::vector<std::string> listening_;  // for listen_text
};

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
  std::vector<protocol::AreaInfo> areas() const;

  // The values of the running server. Return an error, or "".
  std::string read_memory(const std::string& area, std::uint32_t address, std::uint32_t count,
                          std::vector<nlohmann::json>& values) const;
  std::string write_memory(const std::string& area, std::uint32_t address, const std::vector<nlohmann::json>& values);

 private:
  void stop_locked();
  void save_values();  // writes persist_path_ when the values changed (io thread or stopped)
  void schedule_save();

  mutable std::mutex mutex_;
  LogBuffer& log_;
  std::unique_ptr<asio::io_context> io_;
  std::unique_ptr<ServerInstance> instance_;
  std::unique_ptr<asio::steady_timer> save_timer_;
  std::filesystem::path persist_path_;
  std::string persist_name_;
  std::string saved_;  // what persist_path_ holds
  std::thread thread_;
};

}  // namespace sekimori::scenario
