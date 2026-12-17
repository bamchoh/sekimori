#include "backend.hpp"

#include <fstream>
#include <sstream>

#include "i18n.hpp"
#include "scenario/scenario.hpp"

namespace sekimori::embedded {
std::string_view index_html();
}

namespace sekimori::app {

std::string utf8(const std::filesystem::path& p) {
  auto u = p.u8string();
  return std::string(u.begin(), u.end());
}

bool read_file(const std::filesystem::path& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

std::string Backend::start(const BackendOptions& options) {
  std::error_code ec;
  std::filesystem::create_directories(options.workspace, ec);
  if (!options.server_file.empty()) {
    std::string text;
    if (!read_file(options.server_file, text)) return tr("cannot read {0}", utf8(options.server_file));
    try {
      auto cfg = scenario::server_from_text(text);
      std::string err = host_server_.start(cfg, options.workspace);
      if (!err.empty()) return err;
    } catch (const scenario::ConfigError& e) {
      return utf8(options.server_file) + ": " + e.what();
    }
  }
  api_ = std::make_unique<http::Api>(http::ApiOptions{options.workspace, embedded::index_html(), SEKIMORI_VERSION}, log_,
                                     host_server_);
  return http_.start("127.0.0.1", options.port, [api = api_.get()](const http::Request& r) { return api->handle(r); });
}

void Backend::stop() {
  if (api_) api_->shutdown();
  http_.stop();
  host_server_.stop();
  api_.reset();
}

}  // namespace sekimori::app
