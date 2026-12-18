// sekimori.exe: the UI in a window (WebView2). Windows only.
//
//   sekimori.exe [--workspace DIR] [--server file.yaml] [--lang ja|en]
//   sekimori.exe --smoke-test REPORT   (CI: open the window, wait for the page, write REPORT, exit)
//
// The UI talks to the same HTTP API as before, served on 127.0.0.1 at a free port;
// nothing listens on other addresses. Files live in Documents\sekimori unless --workspace.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <fstream>
#include <string>
#include <thread>
#include <cwchar>
#include <vector>

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <webview/webview.h>

#include "backend.hpp"
#include "resource.h"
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

// The UI's settings (language, pane sizes): %APPDATA%\sekimori\ui-state.json.
std::filesystem::path ui_state_file() {
  PWSTR path = nullptr;
  std::filesystem::path out;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &path))) out = path;
  CoTaskMemFree(path);
  if (out.empty()) return {};
  return out / L"sekimori" / L"ui-state.json";
}

// The webview library makes its window at a default size and shows it at once; until WebView2 is
// ready and the page drawn, it showed a white rectangle at that size on black. So the window is
// made off the screen (a CBT hook while the library makes it), given its size and its first paint
// there, and put on the screen once the page has loaded. (The same way as bamchoh/tsukuraku.)
LRESULT CALLBACK offscreen_window(int code, WPARAM wp, LPARAM lp) {
  if (code == HCBT_CREATEWND) {
    auto* cw = reinterpret_cast<CBT_CREATEWNDW*>(lp);
    wchar_t cls[32] = {};
    GetClassNameW(reinterpret_cast<HWND>(wp), cls, 32);
    if (cw && cw->lpcs && !cw->lpcs->hwndParent && std::wcscmp(cls, L"webview") == 0) {
      cw->lpcs->x = -32000;
      cw->lpcs->y = -32000;
    }
  }
  return CallNextHookEx(nullptr, code, wp, lp);
}

// Onto the screen, in the middle of the work area, in front. The window is not hidden on the way:
// a hidden window gives its place in front to the one behind it (Explorer, when sekimori was
// started from there), and Windows does not let a program take it back later.
bool g_shown = false;

// The application icon (sekimori.rc) on the title bar, the taskbar and Alt+Tab. The window class
// is webview's, so the icon is set on the window and its class here.
void set_icon(HWND hwnd) {
  if (!hwnd) return;
  HINSTANCE inst = GetModuleHandleW(nullptr);
  auto load = [&](int metric_x, int metric_y) {
    return static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_SEKIMORI), IMAGE_ICON,
                                         GetSystemMetrics(metric_x), GetSystemMetrics(metric_y),
                                         LR_DEFAULTCOLOR | LR_SHARED));
  };
  HICON big = load(SM_CXICON, SM_CYICON);
  HICON small_icon = load(SM_CXSMICON, SM_CYSMICON);
  if (big) {
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big));
    SetClassLongPtrW(hwnd, GCLP_HICON, reinterpret_cast<LONG_PTR>(big));
  }
  if (small_icon) {
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
    SetClassLongPtrW(hwnd, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(small_icon));
  }
}

void show_centered(HWND hwnd) {
  if (!hwnd || g_shown) return;
  g_shown = true;
  RECT r{}, wa{};
  GetWindowRect(hwnd, &r);
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
  const int aw = wa.right - wa.left, ah = wa.bottom - wa.top;
  const int w = std::min<int>(r.right - r.left, aw), h = std::min<int>(r.bottom - r.top, ah);
  WINDOWPLACEMENT pl{};
  pl.length = sizeof(pl);
  GetWindowPlacement(hwnd, &pl);
  const int x = std::max(0, (aw - w) / 2), y = std::max(0, (ah - h) / 2);  // (work area coordinates)
  pl.rcNormalPosition = RECT{x, y, x + w, y + h};
  pl.showCmd = SW_SHOWNORMAL;
  SetWindowPlacement(hwnd, &pl);
  // Starting WebView2 takes a moment, and the right to come to the front that a program started from
  // Explorer has may be gone by then. Joined to the input of the window in front for a moment, it
  // may take that place (only now, at the start).
  const HWND fg = GetForegroundWindow();
  const DWORD me = GetCurrentThreadId(), them = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
  const bool joined = fg && fg != hwnd && them && them != me && AttachThreadInput(me, them, TRUE);
  BringWindowToTop(hwnd);
  SetForegroundWindow(hwnd);
  if (joined) AttachThreadInput(me, them, FALSE);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  using namespace sekimori;
  i18n::set_default(i18n::from_environment());

  app::BackendOptions opt;
  opt.workspace = documents_folder();
  opt.ui_state = ui_state_file();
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
    // Before the page paints, WebView2 shows this colour (the page's background, --bg), not white.
    SetEnvironmentVariableW(L"WEBVIEW2_DEFAULT_BACKGROUND_COLOR", L"FFF4F5F7");
    HHOOK offscreen = SetWindowsHookExW(WH_CBT, &offscreen_window, nullptr, GetCurrentThreadId());
    std::unique_ptr<webview::webview> view;
    try {
      view = std::make_unique<webview::webview>(devtools, nullptr);
    } catch (...) {
      if (offscreen) UnhookWindowsHookEx(offscreen);
      throw;
    }
    if (offscreen) UnhookWindowsHookEx(offscreen);
    webview::webview& w = *view;
    w.set_title("sekimori " SEKIMORI_VERSION);
    w.set_size(1440, 900, WEBVIEW_HINT_NONE);
    HWND hwnd = nullptr;
    if (auto r = w.window(); r.ok()) hwnd = static_cast<HWND>(r.value());
    set_icon(hwnd);
    // On the screen when the page has drawn (the page calls __sekimoriShown), or after 5 s at the
    // latest so a slow page still shows its window.
    w.bind("__sekimoriShown", [&](const std::string&) -> std::string {
      show_centered(hwnd);
      return "";
    });
    w.init(
        "window.addEventListener('load', () => requestAnimationFrame(() => requestAnimationFrame(() => __sekimoriShown())));");
    if (hwnd) SetTimer(hwnd, 0x5e3, 5000, [](HWND h, UINT, UINT_PTR id, DWORD) {
      KillTimer(h, id);
      show_centered(h);
    });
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
