#include "../i18n.hpp"
#include "loopback.hpp"

#include <atomic>
#include <vector>

namespace sekimori::transport {

namespace {

class LoopbackChannel : public Channel, public std::enable_shared_from_this<LoopbackChannel> {
 public:
  LoopbackChannel(asio::io_context& io, bool datagram, std::string name)
      : io_(io), datagram_(datagram), name_(std::move(name)) {}

  void set_other(const std::shared_ptr<LoopbackChannel>& other) { other_ = other; }

  void start(ChannelEvents events) override {
    auto self = shared_from_this();
    asio::post(io_, [self, events = std::move(events)]() mutable {
      self->events_ = std::move(events);
      self->started_ = true;
      auto early = std::move(self->early_);
      for (auto& d : early) self->deliver(std::move(d));
    });
  }
  void send(Bytes data) override {
    auto self = shared_from_this();
    asio::post(io_, [self, data = std::move(data)]() mutable {
      if (!self->open_) return;
      if (self->events_.on_sent) self->events_.on_sent(data);
      if (auto other = self->other_.lock()) other->deliver(std::move(data));
    });
  }
  void close() override { abort(); }
  void abort() override {
    auto self = shared_from_this();
    asio::post(io_, [self] {
      if (auto other = self->other_.lock()) other->finish(tr("closed by the other side"));
      self->finish(tr("closed by this side"));
    });
  }
  bool is_open() const override { return open_; }
  bool is_datagram() const override { return datagram_; }
  std::string peer() const override { return name_; }

 private:
  void deliver(Bytes data) {
    if (!open_) return;
    if (!started_) {
      early_.push_back(std::move(data));
      return;
    }
    if (events_.on_data) events_.on_data(data);
  }
  void finish(const std::string& reason) {
    if (!open_) return;
    open_ = false;
    if (events_.on_closed) events_.on_closed(reason);
  }

  asio::io_context& io_;
  bool datagram_;
  std::string name_;
  std::weak_ptr<LoopbackChannel> other_;
  ChannelEvents events_;
  std::vector<Bytes> early_;
  bool started_ = false;
  std::atomic<bool> open_{true};
};

}  // namespace

std::pair<ChannelPtr, ChannelPtr> make_loopback_pair(asio::io_context& io, bool datagram) {
  auto a = std::make_shared<LoopbackChannel>(io, datagram, "loopback (server side)");
  auto b = std::make_shared<LoopbackChannel>(io, datagram, "loopback (client side)");
  a->set_other(b);
  b->set_other(a);
  return {a, b};
}

}  // namespace sekimori::transport
