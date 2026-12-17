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
#include "i18n.hpp"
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

constexpr const char* kUsageEn =
    "sekimori " SEKIMORI_VERSION " - FA communication protocol test tool\n"
    "\n"
    "Usage:\n"
    "  sekimori run <scenario.yaml> [--json] [--verbose]\n"
    "      Run a scenario and print the verdicts. Exit code 0 when every step passes.\n"
    "  sekimori serve [--http HOST:PORT] [--workspace DIR] [--server server.yaml]\n"
    "      Start the browser UI (default http://127.0.0.1:8790/).\n"
    "      --http 0.0.0.0:8790 lets other PCs open it.\n"
    "      --server starts the built-in server (with its faults) right away.\n"
    "  sekimori version\n"
    "\n"
    "Options for every command:\n"
    "  --lang ja|en   language of messages (default: SEKIMORI_LANG, then the system's)\n";

constexpr const char* kUsageJa =
    "sekimori " SEKIMORI_VERSION " - FA 向け通信プロトコルのテストツール\n"
    "\n"
    "使い方:\n"
    "  sekimori run <シナリオ.yaml> [--json] [--verbose]\n"
    "      シナリオを実行して合否を出します。すべて合格したときだけ終了コードが 0 です。\n"
    "  sekimori serve [--http ホスト:ポート] [--workspace フォルダ] [--server サーバー.yaml]\n"
    "      ブラウザの画面を開きます（既定は http://127.0.0.1:8790/）。\n"
    "      --http 0.0.0.0:8790 にすると、ほかの PC からも開けます。\n"
    "      --server を付けると、内蔵サーバーを（故障の設定とともに）すぐ起動します。\n"
    "  sekimori version\n"
    "\n"
    "どのコマンドにも付けられるもの:\n"
    "  --lang ja|en   メッセージの言語（既定は SEKIMORI_LANG、なければシステムの言語）\n";

const char* usage() { return sekimori::i18n::current() == sekimori::i18n::Lang::Ja ? kUsageJa : kUsageEn; }

std::atomic<bool> g_stop{false};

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

int cmd_run(const std::vector<std::string>& args) {
  std::string file;
  bool json = false, verbose = false;
  for (const auto& a : args) {
    if (a == "--json") json = true;
    else if (a == "--verbose" || a == "-v") verbose = true;
    else if (file.empty()) file = a;
    else {
      std::cerr << sekimori::tr("unexpected argument: {0}", a) << "\n";
      return 2;
    }
  }
  if (file.empty()) {
    std::cerr << usage();
    return 2;
  }
  std::string text;
  if (!read_file(file, text)) {
    std::cerr << sekimori::tr("cannot read {0}", file) << "\n";
    return 2;
  }
  sekimori::scenario::Scenario sc;
  try {
    sc = sekimori::scenario::parse_scenario(text);
  } catch (const sekimori::scenario::ConfigError& e) {
    std::cerr << file << ": " << e.what() << "\n";
    return 2;
  }
  sekimori::scenario::RunOptions opt;
  if (verbose) opt.log = [](const sekimori::LogEntry& e) { std::cerr << sekimori::format_log(e) << "\n"; };
  auto result = sekimori::scenario::run_scenario(sc, opt);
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
        std::cerr << sekimori::tr("{0} needs a value", a) << "\n";
        std::exit(2);
      }
      return args[++i];
    };
    if (a == "--http") {
      if (!split_host_port(value(), host, port)) {
        std::cerr << sekimori::tr("--http must be HOST:PORT") << "\n";
        return 2;
      }
    } else if (a == "--workspace") {
      workspace = value();
    } else if (a == "--server") {
      server_file = value();
    } else {
      std::cerr << sekimori::tr("unexpected argument: {0}", a) << "\n";
      return 2;
    }
  }
  workspace = std::filesystem::absolute(workspace);

  sekimori::LogBuffer log;
  sekimori::scenario::ServerHost host_server(log);
  if (!server_file.empty()) {
    std::string text;
    if (!read_file(server_file, text)) {
      std::cerr << sekimori::tr("cannot read {0}", server_file) << "\n";
      return 2;
    }
    try {
      auto cfg = sekimori::scenario::parse_server_text(text);
      std::string err = host_server.start(cfg, workspace);
      if (!err.empty()) {
        std::cerr << err << "\n";
        return 1;
      }
      std::cout << sekimori::tr("built-in server: {0}", host_server.listen_text()) << "\n";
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
            << "  " << sekimori::tr("UI:        {0}", "http://" + shown + ":" + std::to_string(http.port()) + "/") << "\n"
            << "  " << sekimori::tr("workspace: {0}", utf8(workspace)) << "\n"
            << sekimori::tr("Press Ctrl+C to stop.") << "\n"
            << std::flush;

  std::signal(SIGINT, [](int) { g_stop = true; });
  std::signal(SIGTERM, [](int) { g_stop = true; });
  while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(200));
  std::cout << sekimori::tr("stopping") << "\n";
  api.shutdown();
  http.stop();
  host_server.stop();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
#endif
  std::vector<std::string> args;
  sekimori::i18n::set_default(sekimori::i18n::from_environment());
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--lang" && i + 1 < argc) {
      if (auto l = sekimori::i18n::parse(argv[++i])) sekimori::i18n::set_default(*l);
      continue;
    }
    args.push_back(std::move(a));
  }
  if (args.empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help") {
    std::cout << usage();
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
  std::cerr << sekimori::tr("unknown command: {0}", cmd) << "\n\n" << usage();
  return 2;
}
