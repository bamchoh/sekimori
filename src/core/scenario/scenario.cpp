#include "scenario.hpp"

#include <chrono>
#include <sstream>

#include "../modbus/server.hpp"
#include "../transport/loopback.hpp"
#include "../transport/tcp.hpp"
#include "../transport/udp.hpp"
#include "server_host.hpp"
#include "../i18n.hpp"
#include "yaml_util.hpp"

namespace sekimori::scenario {

using namespace yaml_util;

// ---------------------------------------------------------------- parsing

namespace {

std::vector<std::uint16_t> word_list(const YAML::Node& node) {
  std::vector<std::uint16_t> out;
  if (node.IsSequence()) {
    for (const auto& v : node) out.push_back(word_value(v));
  } else {
    out.push_back(word_value(node));
  }
  return out;
}

modbus::Request parse_request(const YAML::Node& n) {
  if (!n.IsMap()) fail(n, "request must be a map (function, address, count / value / values) or { raw: \"hex\" }");
  check_keys(n, {"function", "address", "count", "value", "values", "raw"});
  modbus::Request r;
  if (n["raw"]) {
    auto bytes = parse_hex(text(n["raw"], "raw"));
    if (!bytes || bytes->empty()) fail(n["raw"], "raw must be hex bytes of the PDU (\"03 00 00 00 01\")");
    r.raw_pdu = *bytes;
    r.function = (*bytes)[0];
    return r;
  }
  if (!n["function"]) fail(n, "request needs function (or raw)");
  auto f = modbus::parse_function(text(n["function"], "function"));
  if (!f) fail(n["function"], "unknown function \"{0}\"", n["function"].Scalar());
  r.function = *f;
  if (n["address"]) r.address = static_cast<std::uint16_t>(integer_in(n["address"], "address", 0, 65535));
  if (n["count"]) r.count = static_cast<std::uint16_t>(integer_in(n["count"], "count", 0, 65535));
  std::vector<std::uint16_t> values;
  if (n["value"]) values = word_list(n["value"]);
  if (n["values"]) values = word_list(n["values"]);
  switch (r.function) {
    case modbus::fc::write_single_coil:
    case modbus::fc::write_multiple_coils:
      for (auto v : values) r.bits.push_back(v != 0);
      break;
    case modbus::fc::write_single_register:
    case modbus::fc::write_multiple_registers:
      r.words = values;
      break;
    default:
      if (!values.empty()) fail(n, "this function takes no values");
  }
  std::string error;
  if (!modbus::encode_request(r, error)) fail_text(n, error);
  return r;
}

Expect parse_expect(const YAML::Node& n) {
  Expect e;
  if (!n || n.IsNull()) return e;
  if (!n.IsMap()) fail(n, "expect must be a map");
  check_keys(n, {"status", "exception", "values", "response", "max_ms", "min_ms"});
  if (n["status"]) {
    auto s = modbus::parse_status(text(n["status"], "status"));
    if (!s) fail(n["status"], "status must be ok, exception, timeout or error");
    e.status = *s;
  }
  if (n["exception"]) {
    e.exc_code = static_cast<std::uint8_t>(integer_in(n["exception"], "exception", 0, 255));
    if (!e.status) e.status = modbus::Status::Exception;
  }
  if (n["values"]) e.values = word_list(n["values"]);
  if (n["response"]) {
    auto bytes = parse_hex(text(n["response"], "response"));
    if (!bytes) fail(n["response"], "response must be hex bytes");
    e.response = *bytes;
  }
  if (n["max_ms"]) e.max_ms = static_cast<double>(integer_in(n["max_ms"], "max_ms", 0, 3600000));
  if (n["min_ms"]) e.min_ms = static_cast<double>(integer_in(n["min_ms"], "min_ms", 0, 3600000));
  return e;
}

Step parse_step(const YAML::Node& n, std::size_t index) {
  if (!n.IsMap()) fail(n, "a step must be a map");
  check_keys(n, {"name", "request", "expect", "faults", "wait_ms", "reconnect", "repeat"});
  Step s;
  s.line = n.Mark().line + 1;
  s.name = n["name"] ? text(n["name"], "name") : tr("step {0}", index + 1);
  if (n["wait_ms"]) s.wait_ms = static_cast<int>(integer_in(n["wait_ms"], "wait_ms", 0, 3600000));
  if (n["reconnect"]) s.reconnect = n["reconnect"].as<bool>(false);
  if (n["request"]) s.request = parse_request(n["request"]);
  if (n["faults"]) s.faults = parse_faults(n["faults"]);
  if (n["expect"]) {
    if (!s.request) fail(n["expect"], "expect needs a request in the same step");
    s.expect = parse_expect(n["expect"]);
  }
  if (n["repeat"]) s.repeat = static_cast<int>(integer_in(n["repeat"], "repeat", 1, 100000));
  if (!s.request && !s.reconnect && s.wait_ms == 0) fail(n, "a step needs request, wait_ms or reconnect");
  return s;
}

}  // namespace

ServerConfig server_from_text(const std::string& yaml) {
  YAML::Node root = load_yaml(yaml);
  if (!root.IsMap() || (!root["steps"] && !root["target"])) return parse_server_text(yaml);
  Scenario sc = parse_scenario(yaml);
  if (!sc.server) throw ConfigError(tr("this scenario has no server: section to start"));
  ServerConfig cfg = *sc.server;
  if (cfg.listen.type == "builtin") cfg.listen = Endpoint{};
  return cfg;
}

Scenario parse_scenario(const std::string& yaml) {
  YAML::Node root = load_yaml(yaml);
  try {
    if (!root.IsMap()) throw ConfigError(tr("a scenario must be a map (name, target, steps, ...)"));
    check_keys(root, {"name", "description", "protocol", "target", "unit", "timeout_ms", "server", "steps"});
    Scenario sc;
    sc.name = root["name"] ? text(root["name"], "name") : "scenario";
    if (root["description"]) sc.description = text(root["description"], "description");
    if (root["protocol"]) {
      auto m = modbus::parse_mode(text(root["protocol"], "protocol"));
      if (!m) fail(root["protocol"], "protocol must be modbus-tcp or modbus-rtu");
      sc.mode = *m;
    }
    if (!root["target"]) fail(root, "target is missing (type: builtin, tcp, udp or serial)");
    sc.target = parse_endpoint(root["target"]);
    if (root["unit"]) sc.unit = static_cast<std::uint8_t>(integer_in(root["unit"], "unit", 0, 255));
    if (root["timeout_ms"]) sc.timeout_ms = static_cast<int>(integer_in(root["timeout_ms"], "timeout_ms", 1, 3600000));
    if (root["server"] || sc.target.type == "builtin") {
      sc.server = parse_server(root["server"], sc.mode);
      if (sc.server->mode != sc.mode) fail(root["server"], "server protocol differs from the scenario protocol");
      if (!sc.server->persist.empty()) fail(root["server"]["persist"], "persist is for server files (sekimori serve), not scenarios");
      if (!root["server"] || !root["server"]["listen"]) {
        sc.server->listen = sc.target;  // a built-in server listens where the client connects
      }
    }
    if (!root["steps"] || !root["steps"].IsSequence()) fail(root, "steps must be a list");
    std::size_t i = 0;
    for (const auto& n : root["steps"]) sc.steps.push_back(parse_step(n, i++));
    for (const auto& s : sc.steps) {
      if (s.faults && !sc.server) fail_line(s.line, tr("faults need the built-in server (add server:)"));
    }
    return sc;
  } catch (const YAML::Exception& e) {
    fail_yaml(e);
  }
}

// ---------------------------------------------------------------- running

namespace {

using Clock = std::chrono::steady_clock;

class Runner {
 public:
  Runner(const Scenario& sc, const RunOptions& options)
      : sc_(sc), options_(options), cancel_(options.cancel), guard_(asio::make_work_guard(io_)), listener_(io_), udp_server_(io_) {}

  ~Runner() {
    if (client_) client_->close();
    if (simulator_) simulator_->stop();
    if (server_) server_->stop();
    listener_.stop();
    udp_server_.stop();
    io_.run_for(std::chrono::milliseconds(50));
  }

  RunResult run() {
    auto started = Clock::now();
    result_.name = sc_.name;
    std::string error = start_server();
    if (error.empty()) error = connect();
    if (!error.empty()) {
      result_.error = error;
    } else {
      for (std::size_t i = 0; i < sc_.steps.size(); ++i) {
        if (cancel_ && *cancel_) {
          result_.error = tr("cancelled");
          break;
        }
        run_step(sc_.steps[i], static_cast<int>(i + 1));
      }
    }
    result_.passed = result_.error.empty() && !result_.steps.empty();
    for (const auto& s : result_.steps) result_.passed = result_.passed && s.passed;
    result_.elapsed_ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    return std::move(result_);
  }

 private:
  void log(const LogEntry& e) {
    result_.log.push_back(e);
    if (options_.log) options_.log(e);
  }
  void info(const std::string& text) {
    LogEntry e;
    e.source = "scenario";
    e.text = text;
    log(e);
  }

  // Runs the io_context until done() or the deadline.
  template <class Pred>
  bool run_until(Pred done, std::chrono::milliseconds limit) {
    auto deadline = Clock::now() + limit;
    while (!done()) {
      if (Clock::now() >= deadline) return false;
      io_.run_one_for(std::chrono::milliseconds(10));
    }
    return true;
  }
  void run_for(int ms) {
    auto deadline = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < deadline) io_.run_one_until(deadline);
  }

  std::string start_server() {
    if (!sc_.server) return "";
    const ServerConfig& cfg = *sc_.server;
    auto store = std::make_shared<modbus::DataStore>();
    apply_initial_data(*store, cfg.data);
    modbus::ServerOptions opt;
    opt.mode = cfg.mode;
    opt.unit = cfg.unit;
    server_ = modbus::Server::create(io_, opt, store);
    server_->faults().set_rules(cfg.faults);
    server_->set_log([this](const LogEntry& e) { log(e); });
    if (!cfg.simulate.empty()) {
      simulator_ = Simulator::create(io_, store, cfg.simulate);
      simulator_->start();
    }

    if (sc_.target.type == "builtin") return "";
    const Endpoint& ep = cfg.listen;
    auto srv = server_;
    if (ep.type == "tcp") return listener_.listen(ep.host, ep.port, [srv](transport::ChannelPtr ch) { srv->attach(ch); });
    if (ep.type == "udp") return udp_server_.listen(ep.host, ep.port, [srv](transport::ChannelPtr ch) { srv->attach(ch); });
    if (ep.type == "serial") {
      std::string error;
      auto ch = transport::serial_open(io_, ep.serial, error);
      if (!ch) return tr("built-in server: {0}", error);
      server_->attach(ch);
      return "";
    }
    return tr("built-in server cannot listen on {0}", ep.type);
  }

  std::string connect() {
    transport::ChannelPtr ch;
    std::string error;
    const Endpoint& t = sc_.target;
    if (t.type == "builtin") {
      auto [server_end, client_end] = transport::make_loopback_pair(io_);
      server_->attach(server_end);
      ch = client_end;
    } else if (t.type == "tcp") {
      bool done = false;
      transport::tcp_connect(io_, t.host, t.port, std::chrono::milliseconds(sc_.timeout_ms + 2000),
                             [&](transport::ChannelPtr c, const std::string& e) {
                               ch = std::move(c);
                               error = e;
                               done = true;
                             });
      run_until([&] { return done; }, std::chrono::milliseconds(sc_.timeout_ms + 5000));
      if (!done) error = tr("connect did not finish");
    } else if (t.type == "udp") {
      ch = transport::udp_open(io_, t.host, t.port, error);
    } else if (t.type == "serial") {
      ch = transport::serial_open(io_, t.serial, error);
    }
    if (!ch) return error.empty() ? tr("cannot connect") : error;
    modbus::ClientOptions opt;
    opt.mode = sc_.mode;
    opt.unit = sc_.unit;
    opt.timeout_ms = sc_.timeout_ms;
    client_ = modbus::Client::create(io_, ch, opt);
    client_->set_log([this](const LogEntry& e) { log(e); });
    info(tr("connected to {0}", ch->peer()));
    return "";
  }

  void run_step(const Step& step, int index) {
    if (step.wait_ms > 0) {
      info(tr("{0}: wait {1} ms", step.name, step.wait_ms));
      run_for(step.wait_ms);
    }
    if (step.reconnect) {
      info(tr("{0}: reconnect", step.name));
      if (client_) client_->close();
      run_for(20);
      std::string error = connect();
      if (!error.empty() || !step.request) {
        StepResult sr;
        sr.name = step.name;
        sr.index = index;
        sr.iteration = 1;
        sr.passed = error.empty();
        if (!error.empty()) sr.reasons.push_back(tr("reconnect failed: {0}", error));
        add_step(std::move(sr));
        if (!error.empty()) return;
      }
    }
    if (!step.request) {
      if (!step.reconnect) {
        StepResult sr;
        sr.name = step.name;
        sr.index = index;
        sr.iteration = 1;
        sr.passed = true;
        add_step(std::move(sr));
      }
      return;
    }
    if (step.faults && server_) server_->faults().set_rules(*step.faults);
    for (int it = 1; it <= step.repeat; ++it) {
      if (cancel_ && *cancel_) break;
      info(step.name + (step.repeat > 1 ? " #" + std::to_string(it) : ""));
      std::optional<modbus::Result> got;
      client_->request(*step.request, [&](modbus::Result r) { got = std::move(r); });
      run_until([&] { return got.has_value(); }, std::chrono::milliseconds(sc_.timeout_ms + 5000));
      StepResult sr;
      sr.name = step.name;
      sr.index = index;
      sr.iteration = it;
      if (!got) {
        sr.reasons.push_back(tr("the client did not finish the request"));
      } else {
        sr.reasons = judge(step, *got);
        sr.result = std::move(got);
      }
      sr.passed = sr.reasons.empty();
      add_step(std::move(sr));
    }
    if (step.faults && server_) server_->faults().set_rules(sc_.server->faults);
  }

  std::vector<std::string> judge(const Step& step, const modbus::Result& r) {
    std::vector<std::string> reasons;
    const Expect& e = step.expect;
    auto want = e.status.value_or(modbus::Status::Ok);
    if (r.status != want) {
      reasons.push_back(r.message.empty()
                            ? tr("status is {0}, expected {1}", modbus::status_name(r.status), modbus::status_name(want))
                            : tr("status is {0}, expected {1} ({2})", modbus::status_name(r.status), modbus::status_name(want), r.message));
    }
    if (e.exc_code && r.status == modbus::Status::Exception && r.exc_code != *e.exc_code) {
      reasons.push_back(tr("exception code {0}, expected {1}", r.exc_code, *e.exc_code));
    }
    if (e.values && r.status == modbus::Status::Ok) {
      std::vector<std::uint16_t> got = r.words;
      if (got.empty()) {
        for (bool b : r.bits) got.push_back(b ? 1 : 0);
      }
      if (got != *e.values) {
        std::string g, w;
        for (auto v : got) g += (g.empty() ? "" : ", ") + std::to_string(v);
        for (auto v : *e.values) w += (w.empty() ? "" : ", ") + std::to_string(v);
        reasons.push_back(tr("values [{0}], expected [{1}]", g, w));
      }
    }
    if (e.response && r.response != *e.response) {
      reasons.push_back(tr("response {0}, expected {1}", to_hex(r.response), to_hex(*e.response)));
    }
    if (e.max_ms && r.elapsed_ms > *e.max_ms) {
      reasons.push_back(tr("took {0} ms, limit {1} ms", r.elapsed_ms, *e.max_ms));
    }
    if (e.min_ms && r.elapsed_ms < *e.min_ms) {
      reasons.push_back(tr("took {0} ms, at least {1} ms expected", r.elapsed_ms, *e.min_ms));
    }
    return reasons;
  }

  void add_step(StepResult sr) {
    if (options_.on_step) options_.on_step(sr);
    result_.steps.emplace_back(std::move(sr));
  }

  const Scenario& sc_;
  const RunOptions& options_;
  const std::atomic<bool>* cancel_;
  asio::io_context io_;
  asio::executor_work_guard<asio::io_context::executor_type> guard_;
  transport::TcpListener listener_;
  transport::UdpServer udp_server_;
  std::shared_ptr<modbus::Server> server_;
  std::shared_ptr<Simulator> simulator_;
  std::shared_ptr<modbus::Client> client_;
  RunResult result_;
};

}  // namespace

RunResult run_scenario(const Scenario& scenario, const RunOptions& options) {
  Runner runner(scenario, options);
  return runner.run();
}

// ---------------------------------------------------------------- output

nlohmann::json to_json(const LogEntry& e) {
  return {{"at", std::chrono::duration_cast<std::chrono::milliseconds>(e.at.time_since_epoch()).count()},
          {"source", e.source},
          {"kind", to_string(e.kind)},
          {"peer", e.peer},
          {"data", to_hex(e.data)},
          {"text", e.text}};
}

nlohmann::json to_json(const StepResult& s) {
  nlohmann::json j{{"name", s.name}, {"index", s.index}, {"iteration", s.iteration}, {"passed", s.passed}, {"reasons", s.reasons}};
  if (s.result) {
    const auto& res = *s.result;
    j["status"] = modbus::status_name(res.status);
    j["message"] = res.message;
    j["elapsed_ms"] = res.elapsed_ms;
    j["request"] = to_hex(res.request);
    j["response"] = to_hex(res.response);
    if (res.status == modbus::Status::Exception) j["exception_code"] = res.exc_code;
    if (!res.words.empty()) j["values"] = res.words;
    if (!res.bits.empty()) {
      std::vector<int> bits;
      for (bool b : res.bits) bits.push_back(b ? 1 : 0);
      j["values"] = bits;
    }
  }
  return j;
}

nlohmann::json to_json(const RunResult& r) {
  nlohmann::json steps = nlohmann::json::array();
  for (const auto& s : r.steps) steps.push_back(to_json(s));
  nlohmann::json log = nlohmann::json::array();
  for (const auto& e : r.log) log.push_back(to_json(e));
  int passed = 0;
  for (const auto& s : r.steps) passed += s.passed ? 1 : 0;
  return {{"name", r.name},
          {"passed", r.passed},
          {"error", r.error},
          {"elapsed_ms", r.elapsed_ms},
          {"summary", {{"steps", r.steps.size()}, {"passed", passed}, {"failed", static_cast<int>(r.steps.size()) - passed}}},
          {"steps", steps},
          {"log", log}};
}

std::string to_text(const RunResult& r) {
  std::ostringstream out;
  out << tr("Scenario: {0}", r.name) << "\n";
  int passed = 0;
  for (const auto& s : r.steps) {
    passed += s.passed ? 1 : 0;
    out << (s.passed ? "  PASS " : "  FAIL ") << s.index << ". " << s.name;
    if (s.iteration > 1) out << " #" << s.iteration;
    if (s.result) {
      out << "  [" << modbus::status_name(s.result->status) << ", " << static_cast<int>(s.result->elapsed_ms) << " ms]";
    }
    out << "\n";
    for (const auto& reason : s.reasons) out << "         " << reason << "\n";
  }
  if (!r.error.empty()) out << "  ERROR " << r.error << "\n";
  out << (r.passed ? tr("PASSED: {0}/{1} steps passed", passed, r.steps.size())
                   : tr("FAILED: {0}/{1} steps passed", passed, r.steps.size()))
      << "\n";
  return out.str();
}

}  // namespace sekimori::scenario
