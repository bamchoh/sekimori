// sekimori.exe: the UI in a window (WebView2). Windows only.
//
//   sekimori.exe [--workspace DIR] [--server file.yaml] [--lang ja|en]
//   sekimori.exe --smoke-test REPORT   (CI: open the window, wait for the page, write REPORT, exit)
//
// The UI talks to the same HTTP API as before, served on 127.0.0.1 at a free port;
// nothing listens on other addresses. Files live in Documents\sekimori unless --workspace.
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <webview/webview.h>

#include "backend.hpp"
#include "i18n.hpp"

namespace {

std::wstring wide(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<std::size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

// --smoke-test: no message boxes (nobody to press OK); the report file gets the text.
std::filesystem::path g_report;

void write_report(const std::string& text) {
  std::ofstream out(g_report, std::ios::binary | std::ios::trunc);
  out << text << "\n";
}

void show_error(const std::string& text) {
  if (!g_report.empty()) {
    write_report("error: " + text);
    return;
  }
  MessageBoxW(nullptr, wide(text).c_str(), L"sekimori", MB_OK | MB_ICONERROR);
}

std::filesystem::path documents_folder() {
  PWSTR path = nullptr;
  std::filesystem::path out;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &path))) out = path;
  CoTaskMemFree(path);
  if (out.empty()) out = std::filesystem::current_path();
  return out / L"sekimori";
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  using namespace sekimori;
  i18n::set_default(i18n::from_environment());

  app::BackendOptions opt;
  opt.workspace = documents_folder();
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; argv && i < argc; ++i) {
    std::wstring a = argv[i];
    bool has_value = i + 1 < argc;
    if (a == L"--workspace" && has_value) {
      opt.workspace = std::filesystem::absolute(argv[++i]);
    } else if (a == L"--server" && has_value) {
      opt.server_file = std::filesystem::absolute(argv[++i]);
    } else if (a == L"--smoke-test" && has_value) {
      g_report = std::filesystem::absolute(argv[++i]);
    } else if (a == L"--lang" && has_value) {
      if (auto l = i18n::parse(narrow(argv[++i]))) i18n::set_default(*l);
    } else {
      show_error(tr("unexpected argument: {0}", narrow(a)));
      LocalFree(argv);
      return 2;
    }
  }
  LocalFree(argv);

  app::Backend backend;
  std::string err = backend.start(opt);
  if (!err.empty()) {
    show_error(err);
    return 1;
  }

  int code = 0;
  try {
    bool devtools = GetEnvironmentVariableW(L"SEKIMORI_DEVTOOLS", nullptr, 0) > 0;
    webview::webview w(devtools, nullptr);
    w.set_title("sekimori " SEKIMORI_VERSION);
    w.set_size(1440, 900, WEBVIEW_HINT_NONE);
    std::atomic<bool> done{false};
    std::thread watchdog;
    if (!g_report.empty()) {
      // The page reports once React has drawn something; give up after 60 s.
      w.bind("__sekimoriLoaded", [&](const std::string& req) -> std::string {
        write_report("loaded " + req);
        done = true;
        w.terminate();
        return "";
      });
      w.init(
          "window.addEventListener('load', () => setTimeout(() => {"
          "  const root = document.getElementById('root');"
          "  if (root && root.children.length > 0) __sekimoriLoaded(document.title);"
          "}, 1000));");
      watchdog = std::thread([&] {
        for (int i = 0; i < 600 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (!done) {
          write_report("error: the page did not load within 60 s");
          code = 3;
          w.dispatch([&] { w.terminate(); });
        }
      });
    }
    w.navigate(backend.url());
    w.run();
    done = true;
    if (watchdog.joinable()) watchdog.join();
  } catch (const std::exception& e) {
    show_error(tr("cannot open the window (is the WebView2 Runtime installed?): {0}", e.what()));
    code = 1;
  }
  backend.stop();
  return code;
}
