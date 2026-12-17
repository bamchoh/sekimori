#pragma once
// Fan-out of events (JSON text) to every open WebSocket.
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>

namespace sekimori::http {

class EventHub {
 public:
  class Subscription {
   public:
    // The next event, or nullopt after `timeout` (or when the hub closes: see closed()).
    std::optional<std::string> next(std::chrono::milliseconds timeout) {
      std::unique_lock lock(mutex_);
      cv_.wait_for(lock, timeout, [this] { return !queue_.empty() || closed_; });
      if (queue_.empty()) return std::nullopt;
      std::string e = std::move(queue_.front());
      queue_.pop_front();
      return e;
    }
    bool closed() {
      std::lock_guard lock(mutex_);
      return closed_;
    }

   private:
    friend class EventHub;
    void push(const std::string& e) {
      {
        std::lock_guard lock(mutex_);
        if (queue_.size() >= 5000) queue_.pop_front();  // a stalled browser must not grow memory forever
        queue_.push_back(e);
      }
      cv_.notify_one();
    }
    void close() {
      {
        std::lock_guard lock(mutex_);
        closed_ = true;
      }
      cv_.notify_one();
    }
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::string> queue_;
    bool closed_ = false;
  };

  std::shared_ptr<Subscription> subscribe() {
    auto s = std::make_shared<Subscription>();
    std::lock_guard lock(mutex_);
    subs_.insert(s);
    return s;
  }
  void unsubscribe(const std::shared_ptr<Subscription>& s) {
    std::lock_guard lock(mutex_);
    subs_.erase(s);
  }
  void publish(const std::string& event) {
    std::lock_guard lock(mutex_);
    for (auto& s : subs_) s->push(event);
  }
  void close_all() {
    std::lock_guard lock(mutex_);
    for (auto& s : subs_) s->close();
    subs_.clear();
  }
  std::size_t count() {
    std::lock_guard lock(mutex_);
    return subs_.size();
  }

 private:
  std::mutex mutex_;
  std::set<std::shared_ptr<Subscription>> subs_;
};

}  // namespace sekimori::http
