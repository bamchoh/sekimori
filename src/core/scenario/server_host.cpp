#include "server_host.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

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

namespace {

std::vector<bool>* bit_area(modbus::DataStore& s, const std::string& area) {
  if (area == "coils") return &s.coils;
  if (area == "discrete_inputs") return &s.discrete_inputs;
  return nullptr;
}
std::vector<std::uint16_t>* word_area(modbus::DataStore& s, const std::string& area) {
  if (area == "holding_registers") return &s.holding_registers;
  if (area == "input_registers") return &s.input_registers;
  return nullptr;
}

}  // namespace

bool ServerHost::running() const {
  std::lock_guard lock(mutex_);
  return thread_.joinable();
}

ServerConfig ServerHost::config() const {
  std::lock_guard lock(mutex_);
  return config_;
}

std::string ServerHost::start(const ServerConfig& config, const std::filesystem::path& base_dir) {
  std::lock_guard lock(mutex_);
  stop_locked();
  config_ = config;
  io_ = std::make_unique<asio::io_context>();
  auto store = std::make_shared<modbus::DataStore>();
  apply_initial_data(*store, config.data);
  persist_path_.clear();
  saved_.clear();
  std::string restored;
  if (!config.persist.empty()) {
    std::filesystem::path p(std::u8string(config.persist.begin(), config.persist.end()));
    persist_path_ = p.is_absolute() ? p : base_dir / p;
    std::ifstream in(persist_path_, std::ios::binary);
    if (in) {
      std::ostringstream ss;
      ss << in.rdbuf();
      try {
        auto data = parse_data_text(ss.str());
        // The kept values replace the initial ones entirely (a client may have written zeros).
        {
          std::lock_guard l(store->mutex());
          std::fill(store->coils.begin(), store->coils.end(), false);
          std::fill(store->discrete_inputs.begin(), store->discrete_inputs.end(), false);
          std::fill(store->holding_registers.begin(), store->holding_registers.end(), 0);
          std::fill(store->input_registers.begin(), store->input_registers.end(), 0);
        }
        apply_initial_data(*store, data);
        saved_ = ss.str();
        restored = tr("values restored from {0}", config.persist);
      } catch (const ConfigError& e) {
        return tr("cannot read the kept values in {0}: {1}", config.persist, e.what());
      }
    }
  }
  store_ = store;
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
    store_.reset();
    io_.reset();
    return error;
  }
  LogEntry e;
  e.source = "server";
  e.text = tr("{0} server listening on {1}", modbus::mode_name(config.mode), listen_text_locked());
  log_.add(e);
  if (!restored.empty()) {
    e.text = restored;
    log_.add(e);
  }
  if (!config.simulate.empty()) {
    simulator_ = Simulator::create(*io_, store, config.simulate);
    simulator_->start();
    e.text = tr("{0} simulate rules running", config.simulate.size());
    log_.add(e);
  }
  if (!persist_path_.empty()) {
    save_timer_ = std::make_unique<asio::steady_timer>(*io_);
    schedule_save();
  }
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
    if (simulator_) simulator_->stop();
    if (save_timer_) save_timer_->cancel();
    server_->stop();
  });
  // Let the closes run, then stop the loop.
  asio::post(*io_, [io = io_.get()] { asio::post(*io, [io] { io->stop(); }); });
  thread_.join();
  save_values();
  simulator_.reset();
  save_timer_.reset();
  tcp_.reset();
  udp_.reset();
  server_.reset();
  store_.reset();
  io_.reset();
}

void ServerHost::schedule_save() {
  save_timer_->expires_after(std::chrono::seconds(1));
  save_timer_->async_wait([this](const std::error_code& ec) {
    if (ec) return;
    save_values();
    schedule_save();
  });
}

void ServerHost::save_values() {
  if (persist_path_.empty() || !store_) return;
  std::string text = data_to_yaml(*store_);
  if (text == saved_) return;
  std::error_code ec;
  if (persist_path_.has_parent_path()) std::filesystem::create_directories(persist_path_.parent_path(), ec);
  auto tmp = persist_path_;
  tmp += ".saving";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << text;
    if (!out.flush()) {
      LogEntry e;
      e.source = "server";
      e.kind = LogKind::Error;
      e.text = tr("cannot write {0}", config_.persist);
      log_.add(e);
      saved_ = text;  // do not repeat the error every second
      return;
    }
  }
  std::filesystem::rename(tmp, persist_path_, ec);
  saved_ = text;
}

std::string ServerHost::read_memory(const std::string& area, std::uint16_t address, std::uint32_t count,
                                    std::vector<std::uint16_t>& values) const {
  std::lock_guard lock(mutex_);
  if (!store_) return tr("the server is not running");
  if (count == 0 || address + count > 65536) return tr("address and count must stay within 0..65535");
  std::lock_guard l(store_->mutex());
  values.clear();
  if (auto* bits = bit_area(*store_, area)) {
    for (std::uint32_t i = 0; i < count; ++i) values.push_back((*bits)[address + i] ? 1 : 0);
  } else if (auto* words = word_area(*store_, area)) {
    values.assign(words->begin() + address, words->begin() + address + count);
  } else {
    return tr("unknown area \"{0}\" (coils, discrete_inputs, holding_registers, input_registers)", area);
  }
  return "";
}

std::string ServerHost::write_memory(const std::string& area, std::uint16_t address, const std::vector<std::uint16_t>& values) {
  std::lock_guard lock(mutex_);
  if (!store_) return tr("the server is not running");
  if (values.empty() || address + values.size() > 65536) return tr("address and count must stay within 0..65535");
  {
    std::lock_guard l(store_->mutex());
    if (auto* bits = bit_area(*store_, area)) {
      for (std::size_t i = 0; i < values.size(); ++i) (*bits)[address + i] = values[i] != 0;
    } else if (auto* words = word_area(*store_, area)) {
      std::copy(values.begin(), values.end(), words->begin() + address);
    } else {
      return tr("unknown area \"{0}\" (coils, discrete_inputs, holding_registers, input_registers)", area);
    }
  }
  std::string text;
  for (auto v : values) text += (text.empty() ? "" : ", ") + std::to_string(v);
  LogEntry e;
  e.source = "server";
  e.text = tr("written from the UI: {0} {1} = [{2}]", area, address, text);
  log_.add(e);
  return "";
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
