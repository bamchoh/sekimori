#include "http_server.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>

#include <nlohmann/json.hpp>

namespace sekimori::http {

std::string url_decode(const std::string& s, bool plus_is_space) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
        std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
      out.push_back(static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16)));
      i += 2;
    } else if (plus_is_space && s[i] == '+') {
      out.push_back(' ');
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

const char* status_text(int status) {
  switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 500: return "Internal Server Error";
  }
  return "Unknown";
}

namespace {

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string trim(const std::string& s) {
  auto b = s.find_first_not_of(" \t");
  auto e = s.find_last_not_of(" \t\r");
  return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

void write_response(asio::ip::tcp::socket& socket, const Response& r) {
  std::ostringstream head;
  head << "HTTP/1.1 " << r.status << " " << status_text(r.status) << "\r\n";
  if (r.status != 204) {
    head << "Content-Type: " << r.content_type << "\r\n";
    head << "Content-Length: " << r.body.size() << "\r\n";
  }
  head << "Connection: close\r\n";
  head << "Access-Control-Allow-Origin: *\r\n";
  head << "Cache-Control: no-store\r\n";
  for (const auto& [k, v] : r.headers) head << k << ": " << v << "\r\n";
  head << "\r\n";
  std::string h = head.str();
  std::error_code ec;
  asio::write(socket, asio::buffer(h), ec);
  if (!ec && r.status != 204 && !r.body.empty()) asio::write(socket, asio::buffer(r.body), ec);
}

Response error_response(int status, const std::string& message) {
  Response r;
  r.status = status;
  r.body = nlohmann::json{{"error", message}}.dump();
  return r;
}

void serve(asio::ip::tcp::socket socket, std::shared_ptr<Handler> handler) {
  std::error_code ec;
  asio::streambuf buf;
  std::size_t n = asio::read_until(socket, buf, "\r\n\r\n", ec);
  if (ec || n > 64 * 1024) return;
  std::string head(asio::buffers_begin(buf.data()), asio::buffers_begin(buf.data()) + static_cast<long>(n));
  buf.consume(n);

  Request req;
  std::istringstream lines(head);
  std::string line;
  std::getline(lines, line);
  {
    std::istringstream first(line);
    std::string target, version;
    first >> req.method >> target >> version;
    auto q = target.find('?');
    req.path = url_decode(target.substr(0, q), false);
    if (q != std::string::npos) {
      std::istringstream qs(target.substr(q + 1));
      std::string pair;
      while (std::getline(qs, pair, '&')) {
        auto eq = pair.find('=');
        if (eq == std::string::npos) {
          req.query[url_decode(pair, true)] = "";
        } else {
          req.query[url_decode(pair.substr(0, eq), true)] = url_decode(pair.substr(eq + 1), true);
        }
      }
    }
  }
  while (std::getline(lines, line)) {
    auto colon = line.find(':');
    if (colon == std::string::npos) continue;
    req.headers[lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
  }

  std::size_t length = 0;
  if (auto it = req.headers.find("content-length"); it != req.headers.end()) {
    try {
      length = std::stoul(it->second);
    } catch (const std::exception&) {
      write_response(socket, error_response(400, "bad Content-Length"));
      return;
    }
  }
  if (length > Server::max_body) {
    write_response(socket, error_response(413, "body too large"));
    return;
  }
  std::string body(asio::buffers_begin(buf.data()), asio::buffers_end(buf.data()));
  if (body.size() < length) {
    std::string rest(length - body.size(), '\0');
    asio::read(socket, asio::buffer(rest), ec);
    if (ec) return;
    body += rest;
  }
  body.resize(length);
  req.body = std::move(body);

  Response res;
  if (req.method == "OPTIONS") {
    res.status = 204;
    res.headers["Access-Control-Allow-Methods"] = "GET, PUT, POST, DELETE, OPTIONS";
    res.headers["Access-Control-Allow-Headers"] = "Content-Type";
  } else {
    try {
      res = (*handler)(req);
    } catch (const std::exception& e) {
      res = error_response(500, e.what());
    }
  }
  if (res.websocket) {
    auto key = req.headers.find("sec-websocket-key");
    auto upgrade = req.headers.find("upgrade");
    if (key == req.headers.end() || upgrade == req.headers.end() || lower(upgrade->second) != "websocket") {
      write_response(socket, error_response(400, "expected a WebSocket upgrade"));
      return;
    }
    std::string head = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                       "Sec-WebSocket-Accept: " + websocket_accept(key->second) + "\r\n\r\n";
    asio::write(socket, asio::buffer(head), ec);
    if (ec) return;
    WebSocket ws(socket);
    res.websocket(ws);
    socket.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
    return;
  }
  write_response(socket, res);
  socket.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
}

}  // namespace

Server::Server() : acceptor_(io_) {}

Server::~Server() { stop(); }

std::string Server::start(const std::string& host, std::uint16_t port, Handler handler) {
  std::error_code ec;
  auto address = asio::ip::make_address(host, ec);
  if (ec) return "bad address \"" + host + "\": " + ec.message();
  asio::ip::tcp::endpoint ep(address, port);
  acceptor_.open(ep.protocol(), ec);
  if (!ec) acceptor_.set_option(asio::socket_base::reuse_address(true), ec);
  if (!ec) acceptor_.bind(ep, ec);
  if (!ec) acceptor_.listen(asio::socket_base::max_listen_connections, ec);
  if (ec) {
    std::error_code ignored;
    acceptor_.close(ignored);
    return "cannot listen on " + host + ":" + std::to_string(port) + ": " + ec.message();
  }
  port_ = acceptor_.local_endpoint().port();
  handler_ = std::make_shared<Handler>(std::move(handler));
  accept_next();
  thread_ = std::thread([this] { io_.run(); });
  return "";
}

void Server::stop() {
  if (!thread_.joinable()) return;
  asio::post(io_, [this] {
    std::error_code ignored;
    acceptor_.close(ignored);
  });
  thread_.join();
  // Let requests in progress finish (they use sockets of io_).
  for (int i = 0; i < 500 && *active_ > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

void Server::accept_next() {
  acceptor_.async_accept([this](std::error_code ec, asio::ip::tcp::socket socket) {
    if (ec == asio::error::operation_aborted || !acceptor_.is_open()) return;
    if (!ec) {
      // The socket stays registered with io_; only this thread touches it from now on.
      auto active = active_;
      ++*active;
      std::thread([active, handler = handler_, s = std::move(socket)]() mutable {
        serve(std::move(s), handler);
        --*active;
      }).detach();
    }
    accept_next();
  });
}

}  // namespace sekimori::http
