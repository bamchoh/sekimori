#include "../i18n.hpp"
#include "udp.hpp"

#include <atomic>

namespace sekimori::transport {

namespace {

std::string endpoint_text(const asio::ip::udp::endpoint& ep) {
  return "udp " + ep.address().to_string() + ":" + std::to_string(ep.port());
}

class UdpChannel : public Channel, public std::enable_shared_from_this<UdpChannel> {
 public:
  UdpChannel(asio::ip::udp::socket socket, std::string peer) : socket_(std::move(socket)), peer_(std::move(peer)) {}

  void start(ChannelEvents events) override {
    auto self = shared_from_this();
    asio::post(socket_.get_executor(), [self, events = std::move(events)]() mutable {
      self->events_ = std::move(events);
      self->receive_next();
    });
  }
  void send(Bytes data) override {
    auto self = shared_from_this();
    asio::post(socket_.get_executor(), [self, data = std::move(data)]() mutable {
      if (!self->open_) return;
      auto buf = std::make_shared<Bytes>(std::move(data));
      self->socket_.async_send(asio::buffer(*buf), [self, buf](std::error_code ec, std::size_t) {
        // A datagram that cannot be delivered (ICMP unreachable) is not a reason to close.
        if (!ec && self->events_.on_sent) self->events_.on_sent(*buf);
      });
    });
  }
  void close() override { abort(); }
  void abort() override {
    auto self = shared_from_this();
    asio::post(socket_.get_executor(), [self] { self->finish(tr("closed by this side")); });
  }
  bool is_open() const override { return open_; }
  bool is_datagram() const override { return true; }
  std::string peer() const override { return peer_; }

 private:
  void receive_next() {
    if (!open_) return;
    auto self = shared_from_this();
    socket_.async_receive(asio::buffer(buffer_), [self](std::error_code ec, std::size_t n) {
      if (ec == asio::error::operation_aborted || !self->open_) return;
      // connection_refused etc. come from ICMP for an earlier datagram: keep listening.
      if (!ec && self->events_.on_data) self->events_.on_data(Bytes(self->buffer_.begin(), self->buffer_.begin() + n));
      self->receive_next();
    });
  }
  void finish(const std::string& reason) {
    if (!open_) return;
    open_ = false;
    std::error_code ignored;
    socket_.close(ignored);
    if (events_.on_closed) events_.on_closed(reason);
  }

  asio::ip::udp::socket socket_;
  std::string peer_;
  ChannelEvents events_;
  std::array<std::uint8_t, 65536> buffer_{};
  std::atomic<bool> open_{true};
};

}  // namespace

ChannelPtr udp_open(asio::io_context& io, const std::string& host, std::uint16_t port, std::string& error,
                    std::uint16_t local_port) {
  std::error_code ec;
  asio::ip::udp::resolver resolver(io);
  auto results = resolver.resolve(asio::ip::udp::v4(), host, std::to_string(port), ec);
  if (ec || results.empty()) {
    error = tr("cannot resolve host \"{0}\": {1}", host, ec.message());
    return nullptr;
  }
  auto remote = results.begin()->endpoint();
  asio::ip::udp::socket socket(io);
  socket.open(remote.protocol(), ec);
  if (!ec) socket.bind(asio::ip::udp::endpoint(remote.protocol(), local_port), ec);
  if (!ec) socket.connect(remote, ec);
  if (ec) {
    error = tr("cannot open UDP socket to {0}: {1}", endpoint_text(remote), ec.message());
    return nullptr;
  }
  return std::make_shared<UdpChannel>(std::move(socket), endpoint_text(remote));
}

// One remote endpoint of a UdpServer.
class UdpServer::Peer : public Channel, public std::enable_shared_from_this<UdpServer::Peer> {
 public:
  Peer(UdpServer& server, asio::ip::udp::endpoint remote) : server_(server), alive_(server.alive_), remote_(remote) {}

  void start(ChannelEvents events) override {
    auto self = shared_from_this();
    asio::post(server_.io_, [self, events = std::move(events)]() mutable {
      self->events_ = std::move(events);
      for (auto& d : self->early_) {
        if (self->events_.on_data) self->events_.on_data(d);
      }
      self->early_.clear();
      self->started_ = true;
    });
  }
  void send(Bytes data) override {
    auto self = shared_from_this();
    asio::post(server_.io_, [self, data = std::move(data)]() mutable {
      if (!self->open_ || !*self->alive_) return;
      auto buf = std::make_shared<Bytes>(std::move(data));
      self->server_.socket_.async_send_to(asio::buffer(*buf), self->remote_, [self, buf](std::error_code ec, std::size_t) {
        if (!ec && self->events_.on_sent) self->events_.on_sent(*buf);
      });
    });
  }
  void close() override { abort(); }
  void abort() override {
    auto self = shared_from_this();
    asio::post(server_.io_, [self] {
      if (*self->alive_) self->server_.peers_.erase(self->remote_);
      self->finish(tr("closed by this side"));
    });
  }
  bool is_open() const override { return open_; }
  bool is_datagram() const override { return true; }
  std::string peer() const override { return endpoint_text(remote_); }

  void deliver(Bytes data) {
    if (!started_) {
      early_.push_back(std::move(data));
    } else if (events_.on_data) {
      events_.on_data(data);
    }
  }
  void finish(const std::string& reason) {
    if (!open_) return;
    open_ = false;
    if (events_.on_closed) events_.on_closed(reason);
  }

 private:
  UdpServer& server_;
  std::shared_ptr<bool> alive_;
  asio::ip::udp::endpoint remote_;
  ChannelEvents events_;
  std::vector<Bytes> early_;
  bool started_ = false;
  std::atomic<bool> open_{true};
};

UdpServer::UdpServer(asio::io_context& io) : io_(io), socket_(io) {}

UdpServer::~UdpServer() {
  stop();
  *alive_ = false;
}

std::string UdpServer::listen(const std::string& host, std::uint16_t port, std::function<void(ChannelPtr)> on_peer) {
  std::error_code ec;
  auto address = asio::ip::make_address(host.empty() ? "0.0.0.0" : host, ec);
  if (ec) return tr("bad listen address \"{0}\": {1}", host, ec.message());
  asio::ip::udp::endpoint ep(address, port);
  socket_.open(ep.protocol(), ec);
  if (!ec) socket_.bind(ep, ec);
  if (ec) {
    std::error_code ignored;
    socket_.close(ignored);
    return tr("cannot listen on {0}: {1}", endpoint_text(ep), ec.message());
  }
  port_ = socket_.local_endpoint().port();
  on_peer_ = std::move(on_peer);
  receive_next();
  return "";
}

void UdpServer::stop() {
  std::error_code ignored;
  socket_.close(ignored);
  for (auto& [ep, peer] : peers_) peer->finish(tr("server stopped"));
  peers_.clear();
}

ChannelPtr UdpServer::peer_to(const std::string& host, std::uint16_t port, std::string& error) {
  if (!socket_.is_open()) {
    error = tr("not listening");
    return nullptr;
  }
  std::error_code ec;
  auto address = asio::ip::make_address_v4(host, ec);
  if (ec) {
    error = tr("bad address \"{0}\": {1}", host, ec.message());
    return nullptr;
  }
  asio::ip::udp::endpoint ep(address, port);
  auto it = peers_.find(ep);
  if (it != peers_.end()) return it->second;
  auto peer = std::make_shared<Peer>(*this, ep);
  peers_.emplace(ep, peer);
  if (on_peer_) on_peer_(peer);
  return peer;
}

void UdpServer::receive_next() {
  auto alive = alive_;
  socket_.async_receive_from(asio::buffer(buffer_), from_, [this, alive](std::error_code ec, std::size_t n) {
    if (!*alive || ec == asio::error::operation_aborted || !socket_.is_open()) return;
    if (!ec) {
      auto it = peers_.find(from_);
      if (it == peers_.end()) {
        auto peer = std::make_shared<Peer>(*this, from_);
        it = peers_.emplace(from_, peer).first;
        if (on_peer_) on_peer_(peer);
      }
      it->second->deliver(Bytes(buffer_.begin(), buffer_.begin() + n));
    }
    receive_next();
  });
}

}  // namespace sekimori::transport
