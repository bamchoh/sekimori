// sekimori: a test tool for FA communication protocols.
//
//   sekimori run <scenario.yaml> [--json] [--verbose]
//   sekimori serve [--http HOST:PORT] [--workspace DIR] [--server server.yaml]
#include <atomic>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "http/api.hpp"
#include "http/http_server.hpp"
#include "log_buffer.hpp"
#include "scenario/scenario.hpp"
#include "scenario/server_host.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace sekimori::embedded {
std::string_view index_html();
}

namespace {

constexpr const char* kUsage =
    "sekimori " SEKIMORI_VERSION " - FA communication protocol test tool\n"
    "\n"
    "Usage:\n"
    "  sekimori run <scenario.yaml> [--json] [--verbose]\n"
    "      Run a scenario and print the verdicts. Exit code 0 when every step passes.\n"
    "  sekimori serve [--http HOST:PORT] [--workspace DIR] [--server server.yaml]\n"
    "      Start the browser UI (default http://127.0.0.1:8790/).\n"
    "      --http 0.0.0.0:8790 lets other PCs open it.\n"
    "      --server starts the built-in server (with its faults) right away.\n"
    "  sekimori version\n";

std::atomic<bool> g_stop{false};

bool read_file(const std::filesystem::path& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

int cmd_run(const std::vector<std::string>& args) {
  std::string file;
  bool json = false, verbose = false;
  for (const auto& a : args) {
    if (a == "--json") json = true;
    else if (a == "--verbose" || a == "-v") verbose = true;
    else if (file.empty()) file = a;
    else {
      std::cerr << "unexpected argument: " << a << "\n";
      return 2;
    }
  }
  if (file.empty()) {
    std::cerr << kUsage;
    return 2;
  }
  std::string text;
  if (!read_file(file, text)) {
    std::cerr << "cannot read " << file << "\n";
    return 2;
  }
  sekimori::scenario::Scenario sc;
  try {
    sc = sekimori::scenario::parse_scenario(text);
  } catch (const sekimori::scenario::ConfigError& e) {
    std::cerr << file << ": " << e.what() << "\n";
    return 2;
  }
  sekimori::LogSink sink;
  if (verbose) sink = [](const sekimori::LogEntry& e) { std::cerr << sekimori::format_log(e) << "\n"; };
  auto result = sekimori::scenario::run_scenario(sc, sink);
  if (json) {
    std::cout << sekimori::scenario::to_json(result).dump(2) << "\n";
  } else {
    std::cout << sekimori::scenario::to_text(result);
  }
  return result.passed ? 0 : 1;
}

bool split_host_port(const std::string& text, std::string& host, std::uint16_t& port) {
  auto colon = text.rfind(':');
  if (colon == std::string::npos) return false;
  host = text.substr(0, colon);
  try {
    int p = std::stoi(text.substr(colon + 1));
    if (p < 0 || p > 65535) return false;
    port = static_cast<std::uint16_t>(p);
  } catch (const std::exception&) {
    return false;
  }
  return !host.empty();
}

int cmd_serve(const std::vector<std::string>& args) {
  std::string host = "127.0.0.1";
  std::uint16_t port = 8790;
  std::filesystem::path workspace = std::filesystem::current_path();
  std::string server_file;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const auto& a = args[i];
    auto value = [&]() -> std::string {
      if (i + 1 >= args.size()) {
        std::cerr << a << " needs a value\n";
        std::exit(2);
      }
      return args[++i];
    };
    if (a == "--http") {
      if (!split_host_port(value(), host, port)) {
        std::cerr << "--http must be HOST:PORT\n";
        return 2;
      }
    } else if (a == "--workspace") {
      workspace = value();
    } else if (a == "--server") {
      server_file = value();
    } else {
      std::cerr << "unexpected argument: " << a << "\n";
      return 2;
    }
  }
  workspace = std::filesystem::absolute(workspace);

  sekimori::LogBuffer log;
  sekimori::scenario::ServerHost host_server(log);
  if (!server_file.empty()) {
    std::string text;
    if (!read_file(server_file, text)) {
      std::cerr << "cannot read " << server_file << "\n";
      return 2;
    }
    try {
      auto cfg = sekimori::scenario::parse_server_text(text);
      std::string err = host_server.start(cfg);
      if (!err.empty()) {
        std::cerr << err << "\n";
        return 1;
      }
      std::cout << "built-in server: " << host_server.listen_text() << "\n";
    } catch (const sekimori::scenario::ConfigError& e) {
      std::cerr << server_file << ": " << e.what() << "\n";
      return 2;
    }
  }

  sekimori::http::Api api({workspace, sekimori::embedded::index_html(), SEKIMORI_VERSION}, log, host_server);
  sekimori::http::Server http;
  std::string err = http.start(host, port, [&api](const sekimori::http::Request& r) { return api.handle(r); });
  if (!err.empty()) {
    std::cerr << err << "\n";
    return 1;
  }
  std::string shown = host == "0.0.0.0" ? "127.0.0.1" : host;
  std::cout << "sekimori " SEKIMORI_VERSION "\n"
            << "  UI:        http://" << shown << ":" << http.port() << "/\n"
            << "  workspace: " << workspace.string() << "\n"
            << "Press Ctrl+C to stop.\n"
            << std::flush;

  std::signal(SIGINT, [](int) { g_stop = true; });
  std::signal(SIGTERM, [](int) { g_stop = true; });
  while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(200));
  std::cout << "stopping\n";
  http.stop();
  host_server.stop();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
#endif
  std::vector<std::string> args(argv + 1, argv + argc);
  if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") {
    std::cout << kUsage;
    return args.empty() ? 2 : 0;
  }
  std::string cmd = args[0];
  args.erase(args.begin());
  if (cmd == "run") return cmd_run(args);
  if (cmd == "serve") return cmd_serve(args);
  if (cmd == "version" || cmd == "--version") {
    std::cout << "sekimori " SEKIMORI_VERSION "\n";
    return 0;
  }
  std::cerr << "unknown command: " << cmd << "\n\n" << kUsage;
  return 2;
}
