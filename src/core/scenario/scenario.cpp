#include "scenario.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>

#include "../i18n.hpp"
#include "../transport/loopback.hpp"
#include "../transport/tcp.hpp"
#include "../transport/udp.hpp"
#include "../yaml_util.hpp"
#include "server_host.hpp"

namespace sekimori::scenario {

using namespace yaml_util;

// ---------------------------------------------------------------- parsing

namespace {

Expect parse_expect(const YAML::Node& n) {
  Expect e;
  if (!n || n.IsNull()) return e;
  if (!n.IsMap()) fail(n, "expect must be a map");
  check_keys(n, {"status", "exception", "values", "response", "max_ms", "min_ms"});
  if (n["status"]) {
    auto s = protocol::parse_status(text(n["status"], "status"));
    if (!s) fail(n["status"], "status must be ok, exception, timeout or error");
    e.status = *s;
  }
  if (n["exception"]) {
    e.exc_code = static_cast<std::uint32_t>(integer_in(n["exception"], "exception", 0, 4294967295LL));
    if (!e.status) e.status = protocol::Status::Exception;
  }
  if (n["values"]) {
    // A value that is not a number is text (a STRING tag reads back as text); quoted text stays text.
    auto one = [](const YAML::Node& v) -> nlohmann::json {
      if (v.IsScalar() && v.Tag() != "!") {
        try {
          return number_value(v);
        } catch (const std::exception&) {
        }
      }
      if (v.IsScalar()) return v.Scalar();
      return number_value(v);
    };
    std::vector<nlohmann::json> vals;
    if (n["values"].IsSequence()) {
      for (const auto& v : n["values"]) vals.push_back(one(v));
    } else {
      vals.push_back(one(n["values"]));
    }
    e.values = vals;
  }
  if (n["response"]) {
    auto bytes = parse_hex(text(n["response"], "response"));
    if (!bytes) fail(n["response"], "response must be hex bytes");
    e.response = *bytes;
  }
  if (n["max_ms"]) e.max_ms = static_cast<double>(integer_in(n["max_ms"], "max_ms", 0, 3600000));
  if (n["min_ms"]) e.min_ms = static_cast<double>(integer_in(n["min_ms"], "min_ms", 0, 3600000));
  return e;
}

Step parse_step(const YAML::Node& n, std::size_t index, const Scenario& sc) {
  if (!n.IsMap()) fail(n, "a step must be a map");
  check_keys(n, {"name", "request", "expect", "faults", "wait_ms", "reconnect", "repeat"});
  Step s;
  s.line = n.Mark().line + 1;
  s.name = n["name"] ? text(n["name"], "name") : tr("step {0}", index + 1);
  if (n["wait_ms"]) s.wait_ms = static_cast<int>(integer_in(n["wait_ms"], "wait_ms", 0, 3600000));
  if (n["reconnect"]) s.reconnect = n["reconnect"].as<bool>(false);
  if (n["request"]) s.request = sc.protocol->parse_request(n["request"], *sc.client_options);
  if (n["faults"]) {
    s.faults = parse_faults(n["faults"], *sc.protocol);
    if (sc.server) check_fault_areas(n["faults"], *s.faults, sc.server->areas());
  }
  if (n["expect"]) {
    if (!s.request) fail(n["expect"], "expect needs a request in the same step");
    s.expect = parse_expect(n["expect"]);
  }
  if (n["repeat"]) s.repeat = static_cast<int>(integer_in(n["repeat"], "repeat", 1, 100000));
  if (!s.request && !s.reconnect && s.wait_ms == 0) fail(n, "a step needs request, wait_ms or reconnect");
  return s;
}

}  // namespace

bool is_server_text(const std::string& yaml) {
  try {
    YAML::Node root = YAML::Load(yaml);
    return root.IsMap() && !root["steps"] && !root["target"];
  } catch (const YAML::Exception&) {
    return false;
  }
}

ServerConfig server_from_text(const std::string& yaml) {
  YAML::Node root = load_yaml(yaml);
  if (!root.IsMap() || (!root["steps"] && !root["target"])) return parse_server_text(yaml);
  Scenario sc = parse_scenario(yaml);
  if (!sc.server) throw ConfigError(tr("this scenario has no server: section to start"));
  ServerConfig cfg = *sc.server;
  if (cfg.listen.type == "builtin") {
    cfg.listen = Endpoint{};
    cfg.listen.port = cfg.protocol->default_port();
  }
  return cfg;
}

Scenario parse_scenario(const std::string& yaml) {
  YAML::Node root = load_yaml(yaml);
  try {
    if (!root.IsMap()) throw ConfigError(tr("a scenario must be a map (name, target, steps, ...)"));
    Scenario sc;
    sc.protocol = &parse_protocol(root["protocol"]);
    std::vector<std::string> keys{"name", "description", "protocol", "target", "timeout_ms", "server", "steps"};
    for (const auto& k : sc.protocol->client_keys()) keys.push_back(k);
    check_keys(root, keys);
    sc.name = root["name"] ? text(root["name"], "name") : "scenario";
    if (root["description"]) sc.description = text(root["description"], "description");
    sc.client_options = sc.protocol->parse_client_options(root);
    if (!root["target"]) fail(root, "target is missing (type: builtin, tcp, udp or serial)");
    sc.target = parse_endpoint(root["target"], *sc.protocol);
    if (root["timeout_ms"]) sc.timeout_ms = static_cast<int>(integer_in(root["timeout_ms"], "timeout_ms", 1, 3600000));
    if (root["server"] || sc.target.type == "builtin") {
      sc.server = parse_server(root["server"], *sc.protocol);
      if (sc.server->protocol != sc.protocol) fail(root["server"], "server protocol differs from the scenario protocol");
      if (!root["server"] || !root["server"]["listen"]) {
        sc.server->listen = sc.target;  // a built-in server listens where the client connects
      }
    }
    if (!root["steps"] || !root["steps"].IsSequence()) fail(root, "steps must be a list");
    std::size_t i = 0;
    for (const auto& n : root["steps"]) sc.steps.push_back(parse_step(n, i++, sc));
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

// Numbers compare by value (1 == 1.0); a REAL read back is compared at float precision.
bool values_equal(const nlohmann::json& got, const nlohmann::json& want) {
  if (got == want) return true;
  if (!got.is_number() || !want.is_number()) return false;
  double g = got.get<double>(), w = want.get<double>();
  return g == w || std::abs(g - w) <= 1e-6 * std::max(std::abs(g), std::abs(w));
}

class Runner {
 public:
  Runner(const Scenario& sc, const RunOptions& options)
      : sc_(sc), options_(options), cancel_(options.cancel), guard_(asio::make_work_guard(io_)) {}

  ~Runner() {
    if (client_) client_->close();
    client_.reset();
    if (server_) server_->stop();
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
    auto memory = std::make_shared<protocol::Memory>(cfg.areas());
    if (std::string err = apply_data(*memory, cfg.data); !err.empty()) return tr("built-in server: {0}", err);
    server_ = std::make_unique<ServerInstance>(io_, cfg, memory, [this](const LogEntry& e) { log(e); });
    server_->start_simulate();
    if (sc_.target.type == "builtin") return "";
    return server_->listen();
  }

  // An extra channel the protocol asks for: at the target's host, or to the built-in server.
  void open_extra(const protocol::ChannelSpec& spec, std::function<void(transport::ChannelPtr, const std::string&)> done) {
    const Endpoint& t = sc_.target;
    if (t.type == "builtin") {
      auto [server_end, client_end] = transport::make_loopback_pair(io_, spec.type == "udp");
      server_->attach(server_end, spec.role);
      done(client_end, "");
      return;
    }
    if (t.type == "serial") {
      done(nullptr, tr("{0} cannot open a {1} channel on a serial target", sc_.protocol->title(), spec.type));
      return;
    }
    if (spec.type == "udp") {
      std::string error;
      auto ch = transport::udp_open(io_, t.host, spec.port, error);
      done(ch, error);
      return;
    }
    transport::tcp_connect(io_, t.host, spec.port, std::chrono::milliseconds(sc_.timeout_ms + 2000),
                           [done](transport::ChannelPtr c, const std::string& e) { done(std::move(c), e); });
  }

  std::string connect() {
    transport::ChannelPtr ch;
    std::string error;
    const Endpoint& t = sc_.target;
    if (t.type == "builtin") {
      auto [server_end, client_end] = transport::make_loopback_pair(io_);
      server_->attach(server_end, "main");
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
    protocol::ClientSettings settings;
    settings.options = sc_.client_options;
    settings.timeout_ms = sc_.timeout_ms;
    settings.open_channel = [this](const protocol::ChannelSpec& spec,
                                   std::function<void(transport::ChannelPtr, const std::string&)> done) {
      open_extra(spec, std::move(done));
    };
    std::string peer = ch->peer();
    client_ = sc_.protocol->create_client(io_, ch, settings);
    client_->set_log([this](const LogEntry& e) { log(e); });
    info(tr("connected to {0}", peer));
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
      std::optional<protocol::Result> got;
      client_->request(step.request, [&](protocol::Result r) { got = std::move(r); });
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

  std::vector<std::string> judge(const Step& step, const protocol::Result& r) {
    std::vector<std::string> reasons;
    const Expect& e = step.expect;
    auto want = e.status.value_or(protocol::Status::Ok);
    if (r.status != want) {
      reasons.push_back(r.message.empty()
                            ? tr("status is {0}, expected {1}", protocol::status_name(r.status), protocol::status_name(want))
                            : tr("status is {0}, expected {1} ({2})", protocol::status_name(r.status), protocol::status_name(want), r.message));
    }
    if (e.exc_code && r.status == protocol::Status::Exception && r.exc_code != *e.exc_code) {
      reasons.push_back(tr("exception code {0}, expected {1}", r.exc_code, *e.exc_code));
    }
    if (e.values && r.status == protocol::Status::Ok) {
      bool same = r.values.size() == e.values->size();
      for (std::size_t i = 0; same && i < e.values->size(); ++i) same = values_equal(r.values[i], (*e.values)[i]);
      if (!same) {
        std::string g, w;
        for (const auto& v : r.values) g += (g.empty() ? "" : ", ") + v.dump();
        for (const auto& v : *e.values) w += (w.empty() ? "" : ", ") + v.dump();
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
  std::unique_ptr<ServerInstance> server_;
  std::shared_ptr<protocol::Client> client_;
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
    j["status"] = protocol::status_name(res.status);
    j["message"] = res.message;
    j["elapsed_ms"] = res.elapsed_ms;
    j["request"] = to_hex(res.request);
    j["response"] = to_hex(res.response);
    if (res.status == protocol::Status::Exception) j["exception_code"] = res.exc_code;
    if (!res.values.empty()) j["values"] = res.values;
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
      out << "  [" << protocol::status_name(s.result->status) << ", " << static_cast<int>(s.result->elapsed_ms) << " ms]";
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
