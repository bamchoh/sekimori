#pragma once
// What both programs run behind the UI: the built-in server, the API and the
// HTTP server that the window (or, for UI development, a browser) loads the page from.
// It listens on 127.0.0.1 only.
#include <filesystem>
#include <memory>
#include <string>

#include "http/api.hpp"
#include "http/http_server.hpp"
#include "log_buffer.hpp"
#include "scenario/server_host.hpp"

namespace sekimori::app {

struct BackendOptions {
  std::filesystem::path workspace;
  std::uint16_t port = 0;           // 0: any free port
  std::filesystem::path server_file;  // start the built-in server with it ("" = no)
  std::filesystem::path ui_state;     // the UI's settings file ("" = kept while running only)
};

class Backend {
 public:
  Backend() : host_server_(log_) {}
  ~Backend() { stop(); }

  // Returns an error, or "".
  std::string start(const BackendOptions& options);
  void stop();

  std::string url() const { return "http://127.0.0.1:" + std::to_string(http_.port()) + "/"; }
  std::string server_text() const { return host_server_.running() ? host_server_.listen_text() : ""; }

 private:
  LogBuffer log_;
  scenario::ServerHost host_server_;
  std::unique_ptr<http::Api> api_;
  http::Server http_;
};

std::string utf8(const std::filesystem::path& p);
bool read_file(const std::filesystem::path& path, std::string& out);

}  // namespace sekimori::app
