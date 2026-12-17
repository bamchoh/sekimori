#pragma once
// A small HTTP/1.1 server for the browser UI and the API.
// Each connection is served on its own thread (one request, then close), so a
// long request (running a scenario) does not hold up the others.
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>

#include <asio.hpp>

#include "websocket.hpp"

namespace sekimori::http {

struct Request {
  std::string method;
  std::string path;  // decoded, without the query
  std::map<std::string, std::string> query;
  std::map<std::string, std::string> headers;  // names in lower case
  std::string body;
};

struct Response {
  int status = 200;
  std::string content_type = "application/json; charset=utf-8";
  std::string body;
  std::map<std::string, std::string> headers;
  // Set to accept a WebSocket upgrade: runs on the connection's thread until it returns.
  std::function<void(WebSocket&)> websocket;
};

using Handler = std::function<Response(const Request&)>;

std::string url_decode(const std::string& s, bool plus_is_space);
const char* status_text(int status);

class Server {
 public:
  Server();
  ~Server();

  // Listens on host:port (port 0 picks one). Returns an error, or "".
  std::string start(const std::string& host, std::uint16_t port, Handler handler);
  void stop();
  std::uint16_t port() const { return port_; }

  static constexpr std::size_t max_body = 16 * 1024 * 1024;

 private:
  void accept_next();

  asio::io_context io_;
  asio::ip::tcp::acceptor acceptor_;
  std::thread thread_;
  std::shared_ptr<Handler> handler_;
  std::shared_ptr<std::atomic<int>> active_ = std::make_shared<std::atomic<int>>(0);
  std::uint16_t port_ = 0;
};

}  // namespace sekimori::http
