#include "server_host.hpp"

#include <fstream>
#include <sstream>

#include "../i18n.hpp"

namespace sekimori::scenario {

// ---------------------------------------------------------------- ServerInstance

ServerInstance::ServerInstance(asio::io_context& io, const ServerConfig& config, std::shared_ptr<protocol::Memory> memory,
                               LogSink log)
    : io_(io), config_(config), memory_(std::move(memory)), faults_(std::make_shared<FaultInjector>()) {
  faults_->set_rules(config.faults);
  options_ = config.options ? config.options : config.protocol->parse_server_options(YAML::Node());
  protocol::ServerSettings s;
  s.options = options_;
  s.memory = memory_;
  s.faults = faults_;
  server_ = config.protocol->create_server(io, s);
  server_->set_log(std::move(log));
}

ServerInstance::~ServerInstance() = default;

std::string ServerInstance::listen_on(const std::string& type, const std::string& host, std::uint16_t port,
                                      const std::string& role) {
  auto srv = server_;
  auto attach = [srv, role](transport::ChannelPtr ch) { srv->attach(ch, role); };
  if (type == "tcp") {
    auto l = std::make_unique<transport::TcpListener>(io_);
    std::string error = l->listen(host, port, attach);
    if (!error.empty()) return error;
    listening_.push_back("tcp " + host + ":" + std::to_string(l->port()));
    tcp_.push_back(std::move(l));
    return "";
  }
  if (type == "udp") {
    auto l = std::make_unique<transport::UdpServer>(io_);
    std::string error = l->listen(host, port, attach);
    if (!error.empty()) return error;
    listening_.push_back("udp " + host + ":" + std::to_string(l->port()));
    udp_.push_back(std::move(l));
    return "";
  }
  return tr("the server cannot listen on \"{0}\" (tcp, udp or serial)", type);
}

std::string ServerInstance::listen() {
  const Endpoint& ep = config_.listen;
  std::string error;
  if (ep.type == "serial") {
    auto ch = transport::serial_open(io_, ep.serial, error);
    if (!ch) return tr("built-in server: {0}", error);
    server_->attach(ch, "main");
    listening_.push_back("serial " + ep.serial.port);
  } else {
    error = listen_on(ep.type, ep.host, ep.port, "main");
    if (!error.empty()) return error;
  }
  for (const auto& extra : config_.protocol->extra_listeners(*options_)) {
    error = listen_on(extra.type, ep.type == "serial" ? "0.0.0.0" : ep.host, extra.port, extra.role);
    if (!error.empty()) return error;
  }
  return "";
}

void ServerInstance::start_simulate() {
  if (config_.simulate.empty()) return;
  simulator_ = Simulator::create(io_, memory_, config_.simulate);
  simulator_->start();
}

void ServerInstance::attach(transport::ChannelPtr channel, const std::string& role) { server_->attach(std::move(channel), role); }

void ServerInstance::stop() {
  for (auto& l : tcp_) l->stop();
  for (auto& l : udp_) l->stop();
  if (simulator_) simulator_->stop();
  server_->stop();
}

std::string ServerInstance::listen_text() const {
  std::string out;
  for (const auto& l : listening_) out += (out.empty() ? "" : ", ") + l;
  return out;
}

// ---------------------------------------------------------------- ServerHost

bool ServerHost::running() const {
  std::lock_guard lock(mutex_);
  return thread_.joinable();
}

ServerConfig ServerHost::config() const {
  std::lock_guard lock(mutex_);
  return instance_ ? instance_->config() : ServerConfig{};
}

std::string ServerHost::start(const ServerConfig& config, const std::filesystem::path& base_dir) {
  std::lock_guard lock(mutex_);
  stop_locked();
  auto memory = std::make_shared<protocol::Memory>(config.areas());
  if (std::string err = apply_data(*memory, config.data); !err.empty()) return err;
  persist_path_.clear();
  persist_name_ = config.persist;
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
          std::lock_guard l(memory->mutex());
          memory->clear();
        }
        if (std::string err = apply_data(*memory, data); !err.empty()) throw ConfigError(err);
        saved_ = ss.str();
        restored = tr("values restored from {0}", config.persist);
      } catch (const ConfigError& e) {
        return tr("cannot read the kept values in {0}: {1}", config.persist, e.what());
      }
    }
  }
  io_ = std::make_unique<asio::io_context>();
  instance_ = std::make_unique<ServerInstance>(*io_, config, memory, [this](const LogEntry& e) { log_.add(e); });
  if (std::string error = instance_->listen(); !error.empty()) {
    instance_.reset();
    io_.reset();
    return error;
  }
  LogEntry e;
  e.source = "server";
  e.text = tr("{0} server listening on {1}", config.protocol->title(), instance_->listen_text());
  log_.add(e);
  if (!restored.empty()) {
    e.text = restored;
    log_.add(e);
  }
  if (!config.simulate.empty()) {
    instance_->start_simulate();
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
    if (save_timer_) save_timer_->cancel();
    instance_->stop();
  });
  // Let the closes run, then stop the loop.
  asio::post(*io_, [io = io_.get()] { asio::post(*io, [io] { io->stop(); }); });
  thread_.join();
  save_values();
  save_timer_.reset();
  instance_.reset();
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
  if (persist_path_.empty() || !instance_) return;
  std::string text = data_to_yaml(instance_->memory());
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
      e.text = tr("cannot write {0}", persist_name_);
      log_.add(e);
      saved_ = text;  // do not repeat the error every second
      return;
    }
  }
  std::filesystem::rename(tmp, persist_path_, ec);
  saved_ = text;
}

std::vector<protocol::AreaInfo> ServerHost::areas() const {
  std::lock_guard lock(mutex_);
  return instance_ ? instance_->memory().areas() : std::vector<protocol::AreaInfo>{};
}

namespace {

std::string area_names(const protocol::Memory& m) {
  std::string out;
  for (const auto& a : m.areas()) out += (out.empty() ? "" : ", ") + a.name;
  return out;
}

}  // namespace

std::string ServerHost::read_memory(const std::string& area, std::uint32_t address, std::uint32_t count,
                                    std::vector<nlohmann::json>& values) const {
  std::lock_guard lock(mutex_);
  if (!instance_) return tr("the server is not running");
  auto& mem = instance_->memory();
  int a = mem.find(area);
  if (a < 0) return tr("unknown area \"{0}\" ({1})", area, area_names(mem));
  const auto& info = mem.areas()[static_cast<std::size_t>(a)];
  if (count == 0 || static_cast<std::uint64_t>(address) + count > info.size) {
    return tr("{0} has {1} values (0..{2})", info.name, info.size, info.size - 1);
  }
  std::lock_guard l(mem.mutex());
  values.clear();
  for (std::uint32_t i = 0; i < count; ++i) values.push_back(mem.get_json(static_cast<std::size_t>(a), address + i));
  return "";
}

std::string ServerHost::write_memory(const std::string& area, std::uint32_t address, const std::vector<nlohmann::json>& values) {
  std::lock_guard lock(mutex_);
  if (!instance_) return tr("the server is not running");
  auto& mem = instance_->memory();
  int a = mem.find(area);
  if (a < 0) return tr("unknown area \"{0}\" ({1})", area, area_names(mem));
  const auto& info = mem.areas()[static_cast<std::size_t>(a)];
  if (values.empty() || static_cast<std::uint64_t>(address) + values.size() > info.size) {
    return tr("{0} has {1} values (0..{2})", info.name, info.size, info.size - 1);
  }
  {
    // Check all first, so a bad value writes nothing.
    protocol::Memory check({{info.name, info.type, 1}});
    for (const auto& v : values) {
      if (std::string err = check.set_json(0, 0, v); !err.empty()) return err;
    }
    std::lock_guard l(mem.mutex());
    for (std::size_t i = 0; i < values.size(); ++i) mem.set_json(static_cast<std::size_t>(a), address + i, values[i]);
  }
  std::string text;
  for (const auto& v : values) text += (text.empty() ? "" : ", ") + v.dump();
  LogEntry e;
  e.source = "server";
  e.text = tr("written from the UI: {0} {1} = [{2}]", area, address, text);
  log_.add(e);
  return "";
}

std::string ServerHost::listen_text() const {
  std::lock_guard lock(mutex_);
  return instance_ ? instance_->listen_text() : "";
}

std::vector<FaultRule> ServerHost::faults() const {
  std::lock_guard lock(mutex_);
  return instance_ ? instance_->faults().rules() : std::vector<FaultRule>{};
}

void ServerHost::set_faults(std::vector<FaultRule> faults) {
  std::lock_guard lock(mutex_);
  if (!instance_) return;
  LogEntry e;
  e.source = "server";
  e.text = tr("fault rules replaced ({0})", faults.size());
  instance_->faults().set_rules(std::move(faults));
  log_.add(e);
}

}  // namespace sekimori::scenario
