#pragma once
// A protocol's server on a loopback channel, for unit tests: send bytes, get the answer.
// No ports, no threads: the io_context runs in the test's thread while exchange() waits.
//
//   testing::ServerKit kit("slmp", "frame: 3e");          // keys of the server section
//   kit.memory_set("D", 10, 1234);
//   Bytes answer = kit.exchange(*parse_hex("50 00 ..."));
//   kit.faults("[ { action: exception, exception_code: 0xC051 } ]");
//   CHECK(kit.exchange(request).empty() == false);
//
// The protocol must be registered (protocol::find). A test's own protocol: protocol::add_protocol.
#include <chrono>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <asio.hpp>
#include <yaml-cpp/yaml.h>

#include "protocol/protocol.hpp"
#include "scenario/config.hpp"
#include "transport/loopback.hpp"

namespace sekimori::testing {

class ServerKit {
 public:
  // server_yaml: the protocol's keys of a server section ("unit: 1", "tags: { A: INT }").
  // datagram: the channel delivers each send as one datagram (like UDP); otherwise a stream.
  explicit ServerKit(const std::string& protocol_name, const std::string& server_yaml = "{}", bool datagram = false)
      : protocol_(protocol::find(protocol_name)) {
    if (!protocol_) throw std::runtime_error("unknown protocol " + protocol_name);
    options_ = protocol_->parse_server_options(YAML::Load(server_yaml));
    protocol::ServerSettings settings;
    settings.options = options_;
    settings.memory = memory_ = std::make_shared<protocol::Memory>(protocol_->areas(*options_));
    settings.faults = faults_ = std::make_shared<FaultInjector>();
    // A channel the server opens to send first (EtherNet/IP I/O): a datagram loopback whose
    // other end the test reads (peer_datagrams) and writes (peer_send), by "host:port".
    settings.open_peer = [this](const std::string& role, const std::string& host, std::uint16_t port, std::string&) {
      std::string key = host + ":" + std::to_string(port);
      auto it = peers_.find(key);
      if (it != peers_.end()) return it->second.server_end;
      auto [mine, server_end] = transport::make_loopback_pair(io_, true);
      auto& p = peers_[key];
      p.mine = mine;
      p.server_end = server_end;
      server_->attach(server_end, role);
      transport::ChannelEvents ev;
      ev.on_data = [this, key](const Bytes& data) { peers_[key].datagrams.push_back(data); };
      mine->start(std::move(ev));
      return transport::ChannelPtr(server_end);
    };
    server_ = protocol_->create_server(io_, std::move(settings));
    server_->set_log([this](const LogEntry& e) { log_.push_back(e); });
    auto [client, server_end] = transport::make_loopback_pair(io_, datagram);
    client_ = client;
    server_->attach(server_end, "main");
    transport::ChannelEvents ev;
    ev.on_data = [this](const Bytes& data) {
      received_.insert(received_.end(), data.begin(), data.end());
      last_rx_ = std::chrono::steady_clock::now();
    };
    ev.on_closed = [this](const std::string&) { closed_ = true; };
    client_->start(std::move(ev));
    pump(1);
  }

  ~ServerKit() {
    server_->stop();
    client_->abort();
    for (auto& [k, p] : peers_) p.mine->abort();
    pump(1);
  }

  // Sends request and returns every byte that came back: it waits up to wait_ms for the first,
  // then until nothing more arrives for quiet_ms (a split or duplicated answer comes whole).
  // Empty when nothing came back (no_response, a frame the server ignores).
  Bytes exchange(const Bytes& request, int wait_ms = 300, int quiet_ms = 30) {
    received_.clear();
    client_->send(request);
    return collect(wait_ms, quiet_ms);
  }
  // What arrived without a request (or after the last exchange).
  Bytes collect(int wait_ms = 100, int quiet_ms = 30) {
    using clock = std::chrono::steady_clock;
    auto deadline = clock::now() + std::chrono::milliseconds(wait_ms);
    std::size_t seen = received_.size();
    while (clock::now() < deadline && received_.size() == seen && !closed_) pump(2);
    while (!received_.empty() && !closed_ && clock::now() - last_rx_ < std::chrono::milliseconds(quiet_ms)) {
      pump(2);
    }
    Bytes out;
    out.swap(received_);
    return out;
  }

  // Fault rules as a server file writes them: "[ { action: no_response, function: read } ]".
  void faults(const std::string& yaml) {
    faults_->set_rules(scenario::parse_faults_text(yaml, *protocol_, memory_->areas()));
  }

  protocol::Memory& memory() { return *memory_; }
  // A value by area (or tag) name, as a JSON number.
  nlohmann::json memory_get(const std::string& area, std::size_t index) {
    std::lock_guard lock(memory_->mutex());
    return memory_->get_json(area_index(area), index);
  }
  void memory_set(const std::string& area, std::size_t index, const nlohmann::json& value) {
    std::lock_guard lock(memory_->mutex());
    std::string error = memory_->set_json(area_index(area), index, value);
    if (!error.empty()) throw std::runtime_error(error);
  }

  // The datagrams the server sent to a peer it opened ("239.192.1.0:2222"), taken out.
  std::vector<Bytes> peer_datagrams(const std::string& address) {
    auto it = peers_.find(address);
    if (it == peers_.end()) return {};
    std::vector<Bytes> out;
    out.swap(it->second.datagrams);
    return out;
  }
  // Sends a datagram to the server from that peer.
  void peer_send(const std::string& address, const Bytes& datagram) {
    auto it = peers_.find(address);
    if (it == peers_.end()) throw std::runtime_error("no peer " + address);
    it->second.mine->send(datagram);
    pump(1);
  }
  std::vector<std::string> peers() const {
    std::vector<std::string> out;
    for (const auto& [k, v] : peers_) out.push_back(k);
    return out;
  }
  // Lets the server run for a while (its timers fire).
  void run_for(int ms) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline) pump(2);
  }

  bool closed() const { return closed_; }
  const std::vector<LogEntry>& log() const { return log_; }
  // True when a log entry of this kind contains text.
  bool logged(LogKind kind, const std::string& text) const {
    for (const auto& e : log_) {
      if (e.kind == kind && e.text.find(text) != std::string::npos) return true;
    }
    return false;
  }
  const protocol::Protocol& protocol() const { return *protocol_; }

 private:
  // Runs the io_context for a while (restart: it stops whenever it runs out of work).
  void pump(int ms) {
    io_.restart();
    io_.run_for(std::chrono::milliseconds(ms));
  }

  std::size_t area_index(const std::string& area) const {
    int i = memory_->find(area);
    if (i < 0) throw std::runtime_error("no area " + area);
    return static_cast<std::size_t>(i);
  }

  asio::io_context io_;
  const protocol::Protocol* protocol_;
  protocol::OptionsPtr options_;
  std::shared_ptr<protocol::Memory> memory_;
  std::shared_ptr<FaultInjector> faults_;
  std::shared_ptr<protocol::Server> server_;
  transport::ChannelPtr client_;
  Bytes received_;
  std::chrono::steady_clock::time_point last_rx_;
  bool closed_ = false;
  std::vector<LogEntry> log_;
  struct Peer {
    transport::ChannelPtr mine, server_end;
    std::vector<Bytes> datagrams;
  };
  std::map<std::string, Peer> peers_;
};

}  // namespace sekimori::testing
