#pragma once
// The latest log entries, numbered, for clients that poll (GET /api/log?since=N).
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

#include "log.hpp"

namespace sekimori {

class LogBuffer {
 public:
  explicit LogBuffer(std::size_t capacity = 2000) : capacity_(capacity) {}

  void add(LogEntry e) {
    std::lock_guard lock(mutex_);
    entries_.emplace_back(++last_, std::move(e));
    while (entries_.size() > capacity_) entries_.pop_front();
  }
  // Entries numbered after `since`.
  std::vector<std::pair<std::uint64_t, LogEntry>> since(std::uint64_t since) const {
    std::lock_guard lock(mutex_);
    std::vector<std::pair<std::uint64_t, LogEntry>> out;
    for (const auto& p : entries_) {
      if (p.first > since) out.push_back(p);
    }
    return out;
  }
  void clear() {
    std::lock_guard lock(mutex_);
    entries_.clear();
  }

 private:
  mutable std::mutex mutex_;
  std::size_t capacity_;
  std::uint64_t last_ = 0;
  std::deque<std::pair<std::uint64_t, LogEntry>> entries_;
};

}  // namespace sekimori
