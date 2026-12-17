#include "log.hpp"

#include <cstdio>
#include <ctime>

namespace sekimori {

const char* to_string(LogKind kind) {
  switch (kind) {
    case LogKind::Rx: return "rx";
    case LogKind::Tx: return "tx";
    case LogKind::Info: return "info";
    case LogKind::Fault: return "fault";
    case LogKind::Error: return "error";
  }
  return "?";
}

std::string format_log(const LogEntry& e) {
  auto t = std::chrono::system_clock::to_time_t(e.at);
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(e.at.time_since_epoch()).count() % 1000;
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  char head[32];
  std::snprintf(head, sizeof head, "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms));
  std::string out = std::string(head) + " " + e.source + " " + to_string(e.kind);
  if (!e.peer.empty()) out += " [" + e.peer + "]";
  if (!e.data.empty()) out += " " + to_hex(e.data);
  if (!e.text.empty()) out += " " + e.text;
  return out;
}

}  // namespace sekimori
