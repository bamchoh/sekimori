// sekimori-cli: the command line of sekimori (the window is sekimori.exe, gui_main.cpp).
//
//   sekimori-cli run <scenario.yaml> [--json] [--verbose]
//   sekimori-cli serve [--port N] [--workspace DIR] [--server server.yaml]
//   sekimori-cli protocols [name]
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

#include "backend.hpp"
#include "i18n.hpp"
#include "http/http_server.hpp"
#include "log_buffer.hpp"
#include "protocol/protocol.hpp"
#include "scenario/scenario.hpp"
#include "scenario/server_host.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

constexpr const char* kUsageEn =
    "sekimori-cli " SEKIMORI_VERSION " - FA communication protocol test tool, command line\n"
    "\n"
    "Usage:\n"
    "  sekimori-cli run <scenario.yaml> [--json] [--verbose]\n"
    "      Run a scenario and print the verdicts. Exit code 0 when every step passes.\n"
    "  sekimori-cli serve [--port N] [--workspace DIR] [--server server.yaml]\n"
    "      Serve the UI at http://127.0.0.1:N/ (default 8790), for working on the UI.\n"
    "      The UI is normally opened with sekimori.exe.\n"
    "  sekimori-cli protocols [name]\n"
    "      Print the protocols as JSON (keys, areas, functions, fault actions), as /api/protocols.\n"
    "  sekimori-cli version\n"
    "\n"
    "Options for every command:\n"
    "  --lang ja|en   language of messages (default: SEKIMORI_LANG, then the system's)\n";

constexpr const char* kUsageJa =
    "sekimori-cli " SEKIMORI_VERSION " - FA 向け通信プロトコルのテストツール（コマンドライン）\n"
    "\n"
    "使い方:\n"
    "  sekimori-cli run <シナリオ.yaml> [--json] [--verbose]\n"
    "      シナリオを実行して合否を出します。すべて合格したときだけ終了コードが 0 です。\n"
    "  sekimori-cli serve [--port N] [--workspace フォルダ] [--server サーバー.yaml]\n"
    "      画面を http://127.0.0.1:N/（既定は 8790）で出します。画面の開発用です。\n"
    "      ふだんは sekimori.exe で開きます。\n"
    "  sekimori-cli protocols [名前]\n"
    "      プロトコルの定義（キー・エリア・関数・障害）を JSON で出します（/api/protocols と同じ）。\n"
    "  sekimori-cli version\n"
    "\n"
    "どのコマンドにも付けられるもの:\n"
    "  --lang ja|en   メッセージの言語（既定は SEKIMORI_LANG、なければシステムの言語）\n";

const char* usage() { return sekimori::i18n::current() == sekimori::i18n::Lang::Ja ? kUsageJa : kUsageEn; }

std::atomic<bool> g_stop{false};

using sekimori::app::read_file;
using sekimori::app::utf8;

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

int cmd_protocols(const std::vector<std::string>& args) {
  namespace protocol = sekimori::protocol;
  if (args.size() > 1) {
    std::cerr << sekimori::tr("unexpected argument: {0}", args[1]) << "\n";
    return 2;
  }
  if (args.size() == 1) {
    const auto* proto = protocol::find(args[0]);
    if (!proto) {
      std::cerr << sekimori::tr("unknown protocol \"{0}\" ({1})", args[0], protocol::protocol_names()) << "\n";
      return 2;
    }
    std::cout << proto->describe().dump(2) << "\n";
    return 0;
  }
  nlohmann::json list = nlohmann::json::array();
  for (const auto* proto : protocol::protocols()) list.push_back(proto->describe());
  std::cout << list.dump(2) << "\n";
  return 0;
}

int cmd_serve(const std::vector<std::string>& args) {
  sekimori::app::BackendOptions opt;
  opt.port = 8790;
  opt.workspace = std::filesystem::current_path();
  for (std::size_t i = 0; i < args.size(); ++i) {
    const auto& a = args[i];
    auto value = [&]() -> std::string {
      if (i + 1 >= args.size()) {
        std::cerr << sekimori::tr("{0} needs a value", a) << "\n";
        std::exit(2);
      }
      return args[++i];
    };
    if (a == "--port") {
      try {
        int p = std::stoi(value());
        if (p < 0 || p > 65535) throw std::out_of_range("port");
        opt.port = static_cast<std::uint16_t>(p);
      } catch (const std::exception&) {
        std::cerr << sekimori::tr("{0} must be {1}..{2}", "--port", 0, 65535) << "\n";
        return 2;
      }
    } else if (a == "--workspace") {
      opt.workspace = value();
    } else if (a == "--server") {
      opt.server_file = value();
    } else {
      std::cerr << sekimori::tr("unexpected argument: {0}", a) << "\n";
      return 2;
    }
  }
  opt.workspace = std::filesystem::absolute(opt.workspace);

  sekimori::app::Backend backend;
  std::string err = backend.start(opt);
  if (!err.empty()) {
    std::cerr << err << "\n";
    return 1;
  }
  std::cout << "sekimori " SEKIMORI_VERSION "\n"
            << "  " << sekimori::tr("UI:        {0}", backend.url()) << "\n"
            << "  " << sekimori::tr("workspace: {0}", utf8(opt.workspace)) << "\n";
  if (auto s = backend.server_text(); !s.empty()) std::cout << "  " << sekimori::tr("built-in server: {0}", s) << "\n";
  std::cout << sekimori::tr("Press Ctrl+C to stop.") << "\n" << std::flush;

  std::signal(SIGINT, [](int) { g_stop = true; });
  std::signal(SIGTERM, [](int) { g_stop = true; });
  while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(200));
  std::cout << sekimori::tr("stopping") << "\n";
  backend.stop();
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
  if (cmd == "protocols") return cmd_protocols(args);
  if (cmd == "version" || cmd == "--version") {
    std::cout << "sekimori-cli " SEKIMORI_VERSION "\n";
    return 0;
  }
  std::cerr << sekimori::tr("unknown command: {0}", cmd) << "\n\n" << usage();
  return 2;
}
