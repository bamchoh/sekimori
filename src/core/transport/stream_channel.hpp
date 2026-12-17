#pragma once
// Channel over an asio stream (TCP socket or serial port).
#include <array>
#include <atomic>
#include <deque>
#include <type_traits>

#include <asio.hpp>

#include "../i18n.hpp"
#include "channel.hpp"

namespace sekimori::transport {

template <class Stream>
class StreamChannel : public Channel, public std::enable_shared_from_this<StreamChannel<Stream>> {
 public:
  StreamChannel(Stream stream, std::string peer) : stream_(std::move(stream)), peer_(std::move(peer)) {}

  void start(ChannelEvents events) override {
    auto self = this->shared_from_this();
    asio::post(stream_.get_executor(), [self, events = std::move(events)]() mutable {
      self->events_ = std::move(events);
      self->read_next();
    });
  }

  void send(Bytes data) override {
    auto self = this->shared_from_this();
    asio::post(stream_.get_executor(), [self, data = std::move(data)]() mutable {
      if (!self->open_ || self->closing_) return;
      self->queue_.push_back(std::move(data));
      if (self->queue_.size() == 1) self->write_next();
    });
  }

  void close() override {
    auto self = this->shared_from_this();
    asio::post(stream_.get_executor(), [self] {
      if (self->queue_.empty()) {
        self->finish(tr("closed by this side"));
      } else {
        self->closing_ = true;
      }
    });
  }

  void abort() override {
    auto self = this->shared_from_this();
    asio::post(stream_.get_executor(), [self] { self->finish(tr("closed by this side")); });
  }

  bool is_open() const override { return open_; }
  std::string peer() const override { return peer_; }

 private:
  void read_next() {
    if (!open_) return;
    auto self = this->shared_from_this();
    stream_.async_read_some(asio::buffer(buffer_), [self](std::error_code ec, std::size_t n) {
      if (ec) {
        self->finish(ec == asio::error::eof ? tr("closed by the other side") : ec.message());
        return;
      }
      if (self->events_.on_data) self->events_.on_data(Bytes(self->buffer_.begin(), self->buffer_.begin() + n));
      self->read_next();
    });
  }

  void write_next() {
    auto self = this->shared_from_this();
    asio::async_write(stream_, asio::buffer(queue_.front()), [self](std::error_code ec, std::size_t) {
      if (ec) {
        self->finish(ec.message());
        return;
      }
      if (self->events_.on_sent) self->events_.on_sent(self->queue_.front());
      self->queue_.pop_front();
      if (!self->queue_.empty()) {
        self->write_next();
      } else if (self->closing_) {
        self->finish(tr("closed by this side"));
      }
    });
  }

  void finish(const std::string& reason) {
    if (!open_) return;
    open_ = false;
    queue_.clear();
    std::error_code ignored;
    if constexpr (std::is_same_v<Stream, asio::ip::tcp::socket>) {
      stream_.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
    }
    stream_.close(ignored);
    if (events_.on_closed) events_.on_closed(reason);
  }

  Stream stream_;
  std::string peer_;
  ChannelEvents events_;
  std::array<std::uint8_t, 4096> buffer_{};
  std::deque<Bytes> queue_;
  std::atomic<bool> open_{true};
  bool closing_ = false;
};

}  // namespace sekimori::transport
