#pragma once
// What servers and clients report as they work: bytes in and out, faults, errors.
#include <chrono>
#include <functional>
#include <string>

#include "bytes.hpp"

namespace sekimori {

enum class LogKind { Rx, Tx, Info, Fault, Error };

struct LogEntry {
  std::chrono::system_clock::time_point at = std::chrono::system_clock::now();
  std::string source;  // "server", "client"
  LogKind kind = LogKind::Info;
  std::string peer;    // channel's peer()
  Bytes data;          // for Rx / Tx
  std::string text;
};

using LogSink = std::function<void(const LogEntry&)>;

const char* to_string(LogKind kind);
// "12:34:56.789 server tx tcp 127.0.0.1:5000 00 01 ..." for consoles.
std::string format_log(const LogEntry& e);

}  // namespace sekimori
