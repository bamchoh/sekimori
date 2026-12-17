#include "../i18n.hpp"
#include "tcp.hpp"

#include "stream_channel.hpp"

namespace sekimori::transport {

namespace {
std::string endpoint_text(const asio::ip::tcp::endpoint& ep) {
  return "tcp " + ep.address().to_string() + ":" + std::to_string(ep.port());
}
}  // namespace

void tcp_connect(asio::io_context& io, const std::string& host, std::uint16_t port,
                 std::chrono::milliseconds timeout,
                 std::function<void(ChannelPtr, const std::string&)> done) {
  struct State {
    explicit State(asio::io_context& io) : resolver(io), socket(io), timer(io) {}
    asio::ip::tcp::resolver resolver;
    asio::ip::tcp::socket socket;
    asio::steady_timer timer;
    std::function<void(ChannelPtr, const std::string&)> done;
    bool finished = false;
    void finish(ChannelPtr ch, const std::string& error) {
      if (finished) return;
      finished = true;
      timer.cancel();
      done(std::move(ch), error);
    }
  };
  auto st = std::make_shared<State>(io);
  st->done = std::move(done);
  st->timer.expires_after(timeout);
  st->timer.async_wait([st](std::error_code ec) {
    if (ec || st->finished) return;
    std::error_code ignored;
    st->resolver.cancel();
    st->socket.close(ignored);
    st->finish(nullptr, tr("connect timed out"));
  });
  st->resolver.async_resolve(host, std::to_string(port),
                             [st](std::error_code ec, asio::ip::tcp::resolver::results_type results) {
                               if (st->finished) return;
                               if (ec) {
                                 st->finish(nullptr, tr("cannot resolve host: {0}", ec.message()));
                                 return;
                               }
                               asio::async_connect(st->socket, results,
                                                   [st](std::error_code ec2, const asio::ip::tcp::endpoint& ep) {
                                                     if (st->finished) return;
                                                     if (ec2) {
                                                       st->finish(nullptr, tr("connect failed: {0}", ec2.message()));
                                                       return;
                                                     }
                                                     std::error_code ignored;
                                                     st->socket.set_option(asio::ip::tcp::no_delay(true), ignored);
                                                     auto ch = std::make_shared<StreamChannel<asio::ip::tcp::socket>>(
                                                         std::move(st->socket), endpoint_text(ep));
                                                     st->finish(ch, "");
                                                   });
                             });
}

TcpListener::TcpListener(asio::io_context& io) : io_(io), acceptor_(io) {}

TcpListener::~TcpListener() { stop(); }

std::string TcpListener::listen(const std::string& host, std::uint16_t port, std::function<void(ChannelPtr)> on_accept) {
  std::error_code ec;
  auto address = asio::ip::make_address(host.empty() ? "0.0.0.0" : host, ec);
  if (ec) return tr("bad listen address \"{0}\": {1}", host, ec.message());
  asio::ip::tcp::endpoint ep(address, port);
  acceptor_.open(ep.protocol(), ec);
  if (!ec) acceptor_.set_option(asio::socket_base::reuse_address(true), ec);
  if (!ec) acceptor_.bind(ep, ec);
  if (!ec) acceptor_.listen(asio::socket_base::max_listen_connections, ec);
  if (ec) {
    std::error_code ignored;
    acceptor_.close(ignored);
    return tr("cannot listen on {0}: {1}", endpoint_text(ep), ec.message());
  }
  port_ = acceptor_.local_endpoint().port();
  on_accept_ = std::move(on_accept);
  accept_next();
  return "";
}

void TcpListener::stop() {
  std::error_code ignored;
  acceptor_.close(ignored);
}

void TcpListener::accept_next() {
  acceptor_.async_accept([this](std::error_code ec, asio::ip::tcp::socket socket) {
    if (ec == asio::error::operation_aborted || !acceptor_.is_open()) return;
    if (!ec) {
      std::error_code ignored;
      socket.set_option(asio::ip::tcp::no_delay(true), ignored);
      auto remote = socket.remote_endpoint(ignored);
      auto ch = std::make_shared<StreamChannel<asio::ip::tcp::socket>>(std::move(socket), endpoint_text(remote));
      if (on_accept_) on_accept_(ch);
    }
    accept_next();
  });
}

}  // namespace sekimori::transport
