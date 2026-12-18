#pragma once
// The HTTP API behind the browser UI.
//
//   GET  /                      the UI page
//   GET  /api/status            version, workspace, server state, language
//   GET  /api/files             files in the workspace folder
//   GET  /api/files/<path>      a file's text
//   PUT  /api/files/<path>      save text to a file (folders are created)
//   DELETE /api/files/<path>    delete a file
//   POST /api/validate          check a scenario (body: YAML)
//   POST /api/run               run a scenario (body: YAML), returns the verdicts
//   POST /api/run/cancel        stop the scenarios that are running
//   GET  /api/server            the built-in server started by `serve --server` or POST
//   POST /api/server            start it (body: server YAML); replaces a running one
//   DELETE /api/server          stop it
//   PUT  /api/server/faults     replace its fault rules (body: YAML list)
//   GET  /api/server/memory?area=holding_registers&address=0&count=100   its values
//   PUT  /api/server/memory     write values (body: {"area", "address", "values": [...]})
//   GET  /api/log?since=N       log entries after N
//   GET  /api/events            WebSocket: log entries and run progress as they happen
//
// Messages come in the language of the request's Accept-Language (or ?lang=ja|en).
#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "../log_buffer.hpp"
#include "../scenario/server_host.hpp"
#include "events.hpp"
#include "http_server.hpp"

namespace sekimori::http {

struct ApiOptions {
  std::filesystem::path workspace;  // where files are read and saved
  std::string_view index_html;      // the UI page
  std::string version;
  // Where the UI keeps its settings (language, pane sizes) between starts; "" keeps them only
  // while the program runs. The page's own storage does not last: its address has a new port
  // each start.
  std::filesystem::path ui_state;
};

class Api {
 public:
  Api(ApiOptions options, LogBuffer& log, scenario::ServerHost& server);
  ~Api();
  Response handle(const Request& request);
  // Ends the WebSocket connections (call before stopping the HTTP server).
  void shutdown() { events_.close_all(); }

  // A path inside the workspace, or empty when it points outside (absolute, "..").
  std::filesystem::path resolve(const std::string& relative) const;
  EventHub& events() { return events_; }

 private:
  Response route(const Request& request);
  Response run(const std::string& yaml);
  Response files_list();
  Response file_get(const std::string& rel);
  Response file_put(const std::string& rel, const std::string& body);
  Response file_delete(const std::string& rel);
  Response server_state();
  Response events_socket();
  Response ui_state_put(const std::string& body);

  ApiOptions options_;
  LogBuffer& log_;
  scenario::ServerHost& server_;
  EventHub events_;
  std::atomic<bool> cancel_{false};
  std::atomic<int> runs_{0};
  std::mutex ui_mutex_;
  nlohmann::json ui_state_ = nlohmann::json::object();
};

}  // namespace sekimori::http
