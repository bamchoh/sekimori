#pragma once
// The HTTP API behind the browser UI.
//
//   GET  /                      the UI page
//   GET  /api/status            version, workspace, server state
//   GET  /api/files             files in the workspace folder
//   GET  /api/files/<path>      a file's text
//   PUT  /api/files/<path>      save text to a file (folders are created)
//   DELETE /api/files/<path>    delete a file
//   POST /api/validate          check a scenario (body: YAML)
//   POST /api/run               run a scenario (body: YAML), returns the verdicts
//   GET  /api/server            the built-in server started by `serve --server`
//   POST /api/server            start it (body: server YAML); replaces a running one
//   DELETE /api/server          stop it
//   PUT  /api/server/faults     replace its fault rules (body: YAML list)
//   GET  /api/log?since=N       log entries after N
#include <filesystem>
#include <string>
#include <string_view>

#include "../log_buffer.hpp"
#include "../scenario/server_host.hpp"
#include "http_server.hpp"

namespace sekimori::http {

struct ApiOptions {
  std::filesystem::path workspace;  // where files are read and saved
  std::string_view index_html;      // the UI page
  std::string version;
};

class Api {
 public:
  Api(ApiOptions options, LogBuffer& log, scenario::ServerHost& server);
  Response handle(const Request& request);

  // A path inside the workspace, or empty when it points outside (absolute, "..").
  std::filesystem::path resolve(const std::string& relative) const;

 private:
  Response files_list();
  Response file_get(const std::string& rel);
  Response file_put(const std::string& rel, const std::string& body);
  Response file_delete(const std::string& rel);
  Response server_state();

  ApiOptions options_;
  LogBuffer& log_;
  scenario::ServerHost& server_;
};

}  // namespace sekimori::http
