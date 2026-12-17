#include "server_host.hpp"

#include "../i18n.hpp"

namespace sekimori::scenario {

void apply_initial_data(modbus::DataStore& store, const std::vector<InitialData>& data) {
  std::lock_guard lock(store.mutex());
  for (const auto& d : data) {
    for (std::size_t i = 0; i < d.values.size(); ++i) {
      std::size_t a = d.address + i;
      if (d.area == "coils") store.coils[a] = d.values[i] != 0;
      else if (d.area == "discrete_inputs") store.discrete_inputs[a] = d.values[i] != 0;
      else if (d.area == "holding_registers") store.holding_registers[a] = d.values[i];
      else store.input_registers[a] = d.values[i];
    }
  }
}

bool ServerHost::running() const {
  std::lock_guard lock(mutex_);
  return thread_.joinable();
}

ServerConfig ServerHost::config() const {
  std::lock_guard lock(mutex_);
  return config_;
}

std::string ServerHost::start(const ServerConfig& config) {
  std::lock_guard lock(mutex_);
  stop_locked();
  config_ = config;
  io_ = std::make_unique<asio::io_context>();
  auto store = std::make_shared<modbus::DataStore>();
  apply_initial_data(*store, config.data);
  modbus::ServerOptions opt;
  opt.mode = config.mode;
  opt.unit = config.unit;
  server_ = modbus::Server::create(*io_, opt, store);
  server_->faults().set_rules(config.faults);
  server_->set_log([this](const LogEntry& e) { log_.add(e); });

  auto srv = server_;
  std::string error;
  const Endpoint& ep = config.listen;
  if (ep.type == "tcp") {
    tcp_ = std::make_unique<transport::TcpListener>(*io_);
    error = tcp_->listen(ep.host, ep.port, [srv](transport::ChannelPtr ch) { srv->attach(ch); });
    port_ = tcp_->port();
  } else if (ep.type == "udp") {
    udp_ = std::make_unique<transport::UdpServer>(*io_);
    error = udp_->listen(ep.host, ep.port, [srv](transport::ChannelPtr ch) { srv->attach(ch); });
    port_ = udp_->port();
  } else if (ep.type == "serial") {
    auto ch = transport::serial_open(*io_, ep.serial, error);
    if (ch) server_->attach(ch);
  } else {
    error = tr("the server cannot listen on \"{0}\" (tcp, udp or serial)", ep.type);
  }
  if (!error.empty()) {
    tcp_.reset();
    udp_.reset();
    server_.reset();
    io_.reset();
    return error;
  }
  LogEntry e;
  e.source = "server";
  e.text = tr("{0} server listening on {1}", modbus::mode_name(config.mode), listen_text_locked());
  log_.add(e);
  thread_ = std::thread([io = io_.get()] {
    auto guard = asio::make_work_guard(*io);
    io->run();
  });
  return "";
}

void ServerHost::stop() {
  std::lock_guard lock(mutex_);
  stop_locked();
}

void ServerHost::stop_locked() {
  if (!thread_.joinable()) return;
  asio::post(*io_, [this] {
    if (tcp_) tcp_->stop();
    if (udp_) udp_->stop();
    server_->stop();
  });
  // Let the closes run, then stop the loop.
  asio::post(*io_, [io = io_.get()] { asio::post(*io, [io] { io->stop(); }); });
  thread_.join();
  tcp_.reset();
  udp_.reset();
  server_.reset();
  io_.reset();
}

std::string ServerHost::listen_text() const {
  std::lock_guard lock(mutex_);
  return listen_text_locked();
}

std::string ServerHost::listen_text_locked() const {
  const Endpoint& ep = config_.listen;
  if (ep.type == "serial") return "serial " + ep.serial.port;
  return ep.type + " " + ep.host + ":" + std::to_string(port_ ? port_ : ep.port);
}

std::vector<FaultRule> ServerHost::faults() const {
  std::lock_guard lock(mutex_);
  return server_ ? server_->faults().rules() : std::vector<FaultRule>{};
}

void ServerHost::set_faults(std::vector<FaultRule> faults) {
  std::lock_guard lock(mutex_);
  if (!server_) return;
  LogEntry e;
  e.source = "server";
  e.text = tr("fault rules replaced ({0})", faults.size());
  server_->faults().set_rules(std::move(faults));
  log_.add(e);
}

}  // namespace sekimori::scenario
