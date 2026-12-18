#include "api.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "../i18n.hpp"
#include "../scenario/scenario.hpp"

namespace sekimori::http {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

Response json_response(const json& j, int status = 200) {
  Response r;
  r.status = status;
  r.body = j.dump();
  return r;
}

Response error(int status, const std::string& message) { return json_response({{"error", message}}, status); }

std::string path_text(const fs::path& p) {
  auto u8 = p.generic_u8string();
  return std::string(u8.begin(), u8.end());
}

fs::path from_utf8(const std::string& s) {
  return fs::path(std::u8string(s.begin(), s.end()));
}

json fault_json(const FaultRule& r, const protocol::Protocol& proto) {
  json j{{"action", fault_action_name(r.action)}};
  if (r.function) j["function"] = proto.function_name(*r.function);
  if (r.unit) j["unit"] = *r.unit;
  if (r.area) j["area"] = *r.area;
  if (r.first) {
    if (r.last) j["address"] = std::to_string(*r.first) + ".." + std::to_string(*r.last);
    else j["address"] = *r.first;
  }
  if (r.skip) j["skip"] = r.skip;
  if (r.count >= 0) j["count"] = r.count;
  if (r.probability < 1.0) j["probability"] = r.probability;
  if (r.delay_ms) j["delay_ms"] = r.delay_ms;
  switch (r.action) {
    case FaultAction::Exception: j["exception_code"] = r.exc_code; break;
    case FaultAction::Corrupt: j["offset"] = r.offset; j["xor"] = r.xor_mask; break;
    case FaultAction::Truncate: j["length"] = r.length; break;
    case FaultAction::Garbage: j["data"] = to_hex(r.data); break;
    case FaultAction::Split: j["split_at"] = r.split_at; j["split_delay_ms"] = r.split_delay_ms; break;
    default: break;
  }
  return j;
}

}  // namespace

Api::Api(ApiOptions options, LogBuffer& log, scenario::ServerHost& server)
    : options_(std::move(options)), log_(log), server_(server) {
  log_.set_listener([this](std::uint64_t seq, const LogEntry& e) {
    json j = scenario::to_json(e);
    j["seq"] = seq;
    events_.publish(json{{"type", "log"}, {"entry", j}}.dump());
  });
  if (!options_.ui_state.empty()) {
    std::ifstream in(options_.ui_state, std::ios::binary);
    if (in) {
      json saved = json::parse(in, nullptr, false);
      if (saved.is_object()) ui_state_ = std::move(saved);
    }
  }
}

// The UI's settings: an object the page reads at start and writes back whole.
Response Api::ui_state_put(const std::string& body) {
  json j = json::parse(body, nullptr, false);
  if (!j.is_object()) return error(400, tr("the UI state is a JSON object"));
  std::lock_guard lock(ui_mutex_);
  ui_state_ = std::move(j);
  if (!options_.ui_state.empty()) {
    std::error_code ec;
    fs::create_directories(options_.ui_state.parent_path(), ec);
    auto tmp = options_.ui_state;
    tmp += ".tmp";
    {
      std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
      out << ui_state_.dump(2);
      if (!out) return error(500, tr("cannot write {0}", path_text(options_.ui_state)));
    }
    fs::rename(tmp, options_.ui_state, ec);
    if (ec) return error(500, tr("cannot write {0}", path_text(options_.ui_state)));
  }
  return json_response(ui_state_);
}

Api::~Api() {
  log_.set_listener(nullptr);
  events_.close_all();
}

fs::path Api::resolve(const std::string& relative) const {
  fs::path rel = from_utf8(relative).lexically_normal();
  if (rel.empty() || rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) return {};
  for (const auto& part : rel) {
    if (part == "..") return {};
  }
  return options_.workspace / rel;
}

Response Api::handle(const Request& req) {
  // The language of this request; also the default for messages made on other threads
  // (the built-in server's log), so they follow the UI.
  std::optional<i18n::Lang> lang;
  if (auto q = req.query.find("lang"); q != req.query.end()) lang = i18n::parse(q->second);
  if (!lang) {
    if (auto h = req.headers.find("accept-language"); h != req.headers.end()) lang = i18n::parse(h->second);
  }
  if (lang && req.path.rfind("/api/", 0) == 0) i18n::set_default(*lang);
  i18n::Scope scope(lang.value_or(i18n::default_lang()));
  return route(req);
}

Response Api::route(const Request& req) {
  const std::string& p = req.path;
  if (req.method == "GET" && (p == "/" || p == "/index.html")) {
    Response r;
    r.content_type = "text/html; charset=utf-8";
    r.body = std::string(options_.index_html);
    return r;
  }
  if (p == "/api/status" && req.method == "GET") {
    return json_response({{"name", "sekimori"},
                          {"version", options_.version},
                          {"workspace", path_text(options_.workspace)},
                          {"server", server_.running()},
                          {"lang", i18n::code(i18n::current())}});
  }
  if (p == "/api/ui-state") {
    if (req.method == "GET") {
      std::lock_guard lock(ui_mutex_);
      return json_response(ui_state_);
    }
    if (req.method == "PUT") return ui_state_put(req.body);
    return error(405, tr("use {0}", "GET, PUT"));
  }
  if (p == "/api/protocols" && req.method == "GET") {
    json list = json::array();
    for (const auto* proto : protocol::protocols()) list.push_back(proto->describe());
    return json_response(list);
  }
  if (p == "/api/files" && req.method == "GET") return files_list();
  if (p.rfind("/api/files/", 0) == 0) {
    std::string rel = p.substr(std::string("/api/files/").size());
    if (req.method == "GET") return file_get(rel);
    if (req.method == "PUT") return file_put(rel, req.body);
    if (req.method == "DELETE") return file_delete(rel);
    return error(405, tr("use {0}", "GET, PUT, DELETE"));
  }
  if (p == "/api/validate" && req.method == "POST") {
    try {
      if (scenario::is_server_text(req.body)) {
        auto cfg = scenario::parse_server_text(req.body);
        return json_response({{"ok", true}, {"kind", "server"}, {"protocol", cfg.protocol->title()},
                              {"listen", cfg.listen.type == "serial" ? cfg.listen.serial.port
                                                                       : cfg.listen.type + " " + cfg.listen.host + ":" +
                                                                             std::to_string(cfg.listen.port)}});
      }
      auto sc = scenario::parse_scenario(req.body);
      return json_response({{"ok", true}, {"kind", "scenario"}, {"name", sc.name}, {"steps", sc.steps.size()}});
    } catch (const scenario::ConfigError& e) {
      return json_response({{"ok", false}, {"error", e.what()}});
    }
  }
  if (p == "/api/run" && req.method == "POST") return run(req.body);
  if (p == "/api/run/cancel" && req.method == "POST") {
    if (runs_ > 0) cancel_ = true;
    return json_response({{"running", runs_.load()}});
  }
  if (p == "/api/events" && req.method == "GET") return events_socket();
  if (p == "/api/server/restart" && req.method == "POST") {
    if (!server_.running()) return error(409, tr("the server is not running"));
    // The same settings, with the faults as they are now; the values start again from `data`.
    scenario::ServerConfig cfg = server_.config();
    cfg.faults = server_.faults();
    std::string err = server_.start(cfg);
    if (!err.empty()) return error(400, err);
    return server_state();
  }
  if (p == "/api/server") {
    if (req.method == "GET") return server_state();
    if (req.method == "POST") {
      try {
        auto cfg = scenario::server_from_text(req.body);
        std::string err = server_.start(cfg);
        if (!err.empty()) return error(400, err);
        return server_state();
      } catch (const scenario::ConfigError& e) {
        return error(400, e.what());
      }
    }
    if (req.method == "DELETE") {
      server_.stop();
      return server_state();
    }
    return error(405, tr("use {0}", "GET, POST, DELETE"));
  }
  if (p == "/api/server/faults" && req.method == "PUT") {
    if (!server_.running()) return error(409, tr("the server is not running"));
    try {
      server_.set_faults(scenario::parse_faults_text(req.body, *server_.config().protocol, server_.areas()));
      return server_state();
    } catch (const scenario::ConfigError& e) {
      return error(400, e.what());
    }
  }
  if (p == "/api/server/memory") {
    if (req.method == "GET") {
      auto get = [&](const char* key, const std::string& def) {
        auto it = req.query.find(key);
        return it == req.query.end() ? def : it->second;
      };
      long long address = 0, count = 0;
      try {
        address = std::stoll(get("address", "0"));
        count = std::stoll(get("count", "100"));
      } catch (const std::exception&) {
        return error(400, tr("{0} must be a number", "address, count"));
      }
      if (address < 0 || address > 4294967295LL || count < 1 || count > 2000) {
        return error(400, tr("address must be 0 or more and count 1..2000"));
      }
      auto areas = server_.areas();
      std::string area = get("area", areas.empty() ? "" : areas.front().name);
      std::vector<json> values;
      std::string err = server_.read_memory(area, static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(count), values);
      if (!err.empty()) return error(server_.running() ? 400 : 409, err);
      return json_response({{"area", area}, {"address", address}, {"values", values}});
    }
    if (req.method == "PUT") {
      std::string area;
      long long address = 0;
      std::vector<json> values;
      try {
        json j = json::parse(req.body);
        area = j.at("area").get<std::string>();
        address = j.at("address").get<long long>();
        for (const auto& v : j.at("values")) values.push_back(v);
      } catch (const std::exception&) {
        return error(400, tr("the body must be JSON: {\"area\": ..., \"address\": ..., \"values\": [...]}"));
      }
      if (address < 0 || address > 4294967295LL) return error(400, tr("{0} must be {1}..{2}", "address", 0, 4294967295LL));
      std::string err = server_.write_memory(area, static_cast<std::uint32_t>(address), values);
      if (!err.empty()) return error(server_.running() ? 400 : 409, err);
      return json_response({{"written", values.size()}});
    }
    return error(405, tr("use {0}", "GET, PUT"));
  }
  if (p == "/api/log" && req.method == "GET") {
    std::uint64_t since = 0;
    if (auto it = req.query.find("since"); it != req.query.end()) {
      try {
        since = std::stoull(it->second);
      } catch (const std::exception&) {
        return error(400, tr("{0} must be a number", "since"));
      }
    }
    json entries = json::array();
    std::uint64_t last = since;
    for (const auto& [n, e] : log_.since(since)) {
      json j = scenario::to_json(e);
      j["seq"] = n;
      entries.push_back(std::move(j));
      last = n;
    }
    return json_response({{"last", last}, {"entries", entries}});
  }
  return error(404, tr("no such endpoint: {0} {1}", req.method, p));
}

Response Api::run(const std::string& yaml) {
  if (scenario::is_server_text(yaml)) {
    return error(400, tr("this is a server file, not a scenario: use \"Start as server\" to start it"));
  }
  scenario::Scenario sc;
  try {
    sc = scenario::parse_scenario(yaml);
  } catch (const scenario::ConfigError& e) {
    return error(400, e.what());
  }
  if (runs_++ == 0) cancel_ = false;
  static std::atomic<std::uint64_t> next_id{1};
  std::uint64_t id = next_id++;
  events_.publish(json{{"type", "run_started"}, {"run", id}, {"name", sc.name}, {"steps", sc.steps.size()}}.dump());
  scenario::RunOptions opt;
  opt.log = [this](const LogEntry& e) { log_.add(e); };
  opt.on_step = [this, id](const scenario::StepResult& s) {
    events_.publish(json{{"type", "step"}, {"run", id}, {"step", scenario::to_json(s)}}.dump());
  };
  opt.cancel = &cancel_;
  auto result = scenario::run_scenario(sc, opt);
  --runs_;
  json j = scenario::to_json(result);
  j["run"] = id;
  events_.publish(json{{"type", "run_finished"}, {"run", id}, {"passed", result.passed}, {"error", result.error}}.dump());
  return json_response(j);
}

Response Api::events_socket() {
  Response r;
  r.websocket = [this](WebSocket& ws) {
    auto sub = events_.subscribe();
    ws.send_text(json{{"type", "hello"}}.dump());
    while (true) {
      auto e = sub->next(std::chrono::seconds(15));
      if (sub->closed()) break;
      bool ok = e ? ws.send_text(*e) : ws.ping();  // ping finds connections the browser left
      if (!ok) break;
    }
    events_.unsubscribe(sub);
  };
  return r;
}

Response Api::files_list() {
  json files = json::array();
  std::error_code ec;
  if (!fs::exists(options_.workspace, ec)) return json_response({{"files", files}});
  for (auto it = fs::recursive_directory_iterator(options_.workspace, fs::directory_options::skip_permission_denied, ec);
       !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    auto rel = fs::relative(it->path(), options_.workspace, ec);
    if (ec) continue;
    json entry = {{"path", path_text(rel)}, {"size", it->file_size(ec)}};
    // What the file is, for the list's mark: a server file or a scenario (YAML only, small ones).
    auto ext = it->path().extension().string();
    if ((ext == ".yaml" || ext == ".yml") && entry["size"].get<std::uintmax_t>() <= 1024 * 1024) {
      std::ifstream in(it->path(), std::ios::binary);
      std::stringstream text;
      text << in.rdbuf();
      try {
        entry["kind"] = scenario::is_server_text(text.str()) ? "server" : "scenario";
      } catch (...) {
        // not readable YAML: no mark
      }
    }
    files.push_back(std::move(entry));
  }
  std::sort(files.begin(), files.end(), [](const json& a, const json& b) { return a["path"] < b["path"]; });
  return json_response({{"files", files}});
}

Response Api::file_get(const std::string& rel) {
  auto path = resolve(rel);
  if (path.empty()) return error(400, tr("the path must be inside the workspace"));
  std::ifstream in(path, std::ios::binary);
  if (!in) return error(404, tr("no such file: {0}", rel));
  std::ostringstream ss;
  ss << in.rdbuf();
  Response r;
  r.content_type = "text/plain; charset=utf-8";
  r.body = ss.str();
  return r;
}

Response Api::file_put(const std::string& rel, const std::string& body) {
  auto path = resolve(rel);
  if (path.empty()) return error(400, tr("the path must be inside the workspace"));
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  if (ec) return error(400, tr("cannot create folder: {0}", ec.message()));
  // Write a temporary file, then rename, so a failed save does not leave half a file.
  fs::path tmp = path;
  tmp += ".saving";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return error(400, tr("cannot write {0}", rel));
    out << body;
    if (!out.flush()) return error(400, tr("cannot write {0}", rel));
  }
  fs::rename(tmp, path, ec);
  if (ec) {
    fs::remove(tmp, ec);
    return error(400, tr("cannot save {0}", rel));
  }
  return json_response({{"saved", rel}, {"size", body.size()}});
}

Response Api::file_delete(const std::string& rel) {
  auto path = resolve(rel);
  if (path.empty()) return error(400, tr("the path must be inside the workspace"));
  std::error_code ec;
  if (!fs::remove(path, ec)) return error(404, tr("no such file: {0}", rel));
  return json_response({{"deleted", rel}});
}

Response Api::server_state() {
  if (!server_.running()) return json_response({{"running", false}});
  json faults = json::array();
  const auto cfg = server_.config();
  for (const auto& f : server_.faults()) faults.push_back(fault_json(f, *cfg.protocol));
  json areas = json::array();
  for (const auto& a : server_.areas()) {
    json area = {{"name", a.name}, {"type", protocol::value_type_name(a.type)}, {"size", a.size}};
    if (auto t = cfg.protocol->area_title(a.name); !t.empty()) area["title"] = t;
    areas.push_back(std::move(area));
  }
  json j{{"running", true},
         {"protocol", cfg.protocol->name()},
         {"title", cfg.protocol->title()},
         {"address_style", cfg.protocol->address_style() == protocol::AddressStyle::Tags ? "tags" : "registers"},
         {"listen", server_.listen_text()},
         {"faults", faults},
         {"areas", areas},
         {"simulate", cfg.simulate.size()}};
  return json_response(j);
}

}  // namespace sekimori::http
