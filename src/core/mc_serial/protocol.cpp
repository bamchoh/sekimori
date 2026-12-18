// Mitsubishi MC protocol on a serial line (serial communication module C24, computer link),
// built on the protocol SDK. The memory and the commands are SLMP's (slmp/slmp.hpp): the same
// devices, and the same request bodies (command, subcommand, data), in other frames.
//
// Format 4 (ASCII; numbers in hex text, high digit first; every message ends in CR LF):
//   request:            ENQ head body [sum] CR LF
//   answer with data:   STX head data ETX [sum] CR LF
//   answer, no data:    ACK head CR LF
//   error answer:       NAK head error code CR LF
// The sum is the low byte of the sum of the characters from the head to the end of the body
// (answers: to ETX, ETX included), as 2 hex digits; whether it is there is a setting.
//
// The head (the frame ID and the access route) and the body by frame:
//   4C: "F8" station(2) network(2) PC(2) I/O(4) unit station(2) self(2)   body as SLMP ASCII
//   3C: "F9" station(2) network(2) PC(2) self(2)                          body as SLMP ASCII
//   2C: "FB" station(2) self(2)                                           body as SLMP ASCII
//   1C: station(2) PC(2) (no frame ID); the body is command(2) wait(1) device(5) points(2) data
// SLMP ASCII bodies: command(4) subcommand(4) device code(2) number(6) points(4) data (see
// slmp/ascii.hpp). QnA error codes are 4 digits (the SLMP end code); 1C error codes are 2.
// 1C commands: BR / BW (bit devices, a character per point) and WR / WW (words, 4 hex digits
// each; on bit devices 16 points per word). Devices are 5 characters: a 1-letter name and 4 digits
// (hex for X, Y, B, W) or a 2-letter name (TS, TC, TN, CS, CC, CN) and 3 digits. Points "00" = 256.
//
// Format 5 (4C only, binary; numbers little-endian):
//   DLE STX length(2) F8 route(7) body DLE ETX [sum(2 characters)]
//   the answer's body: FF FF (answer ID), end code(2), data
// The length counts from F8 to the end of the body. A byte 10H in it is sent twice (counted
// once). The sum adds the bytes from the length to the end of the body.
//
// A server answers whichever frame and format a request comes in. Only its station is checked.
#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "byte_order.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "slmp/ascii.hpp"
#include "slmp/request.hpp"
#include "slmp/slmp.hpp"
#include "yaml_util.hpp"

namespace sekimori::mc_serial {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 5008;
constexpr std::size_t kMaxFrame = 8192;

constexpr std::uint8_t STX = 0x02, ETX = 0x03, ENQ = 0x05, ACK = 0x06, DLE = 0x10, NAK = 0x15, CR = 0x0D, LF = 0x0A;

// 1C error codes (2 digits).
namespace end1c {
constexpr std::uint32_t sum = 0x02;
constexpr std::uint32_t area = 0x06;  // the command, device or points
}  // namespace end1c

enum class Kind { F4C, F3C, F2C, F1C };

const char* frame_id(Kind k) {
  switch (k) {
    case Kind::F4C: return "F8";
    case Kind::F3C: return "F9";
    case Kind::F2C: return "FB";
    case Kind::F1C: return "";
  }
  return "";
}
// Characters of the head after the frame ID.
std::size_t route_chars(Kind k) {
  switch (k) {
    case Kind::F4C: return 14;
    case Kind::F3C: return 8;
    case Kind::F2C: return 4;
    case Kind::F1C: return 4;
  }
  return 0;
}
std::string hex_text(std::uint32_t v, int width) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%0*X", width, v);
  return buf;
}

std::optional<std::uint32_t> parse_hex_text(const std::string& s, std::size_t at, std::size_t n) {
  if (at + n > s.size() || n == 0) return std::nullopt;
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < n; ++i) {
    char c = s[at + i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0) return std::nullopt;
    v = v * 16 + static_cast<std::uint32_t>(d);
  }
  return v;
}

std::string sum_text(const std::string& s) {
  unsigned x = 0;
  for (unsigned char c : s) x += c;
  return hex_text(x & 0xFF, 2);
}

std::uint8_t sum_bytes(const Bytes& b) {
  unsigned x = 0;
  for (auto c : b) x += c;
  return static_cast<std::uint8_t>(x);
}

bool starts(std::uint8_t c) { return c == ENQ || c == STX || c == ACK || c == NAK || c == DLE; }

// Frames: format 4 up to CR LF; format 5 from DLE STX to DLE ETX and its sum. Bytes before a
// frame come out as a frame of their own (the caller discards it).
protocol::FrameCutter make_cutter(bool sum) {
  return protocol::FrameCutter([sum](const Bytes& b) {
    if (!starts(b[0])) {
      std::size_t k = 1;
      while (k < b.size() && !starts(b[k])) ++k;
      return protocol::Measured::frame(k);
    }
    if (b[0] == DLE) {
      if (b.size() < 2) return protocol::Measured::need_more();
      if (b[1] != STX) return protocol::Measured::frame(1);
      for (std::size_t i = 2; i + 1 < b.size(); ++i) {
        if (b[i] != DLE) continue;
        if (b[i + 1] == DLE) {
          ++i;
          continue;
        }
        if (b[i + 1] == STX) return protocol::Measured::frame(i);  // a new frame: the one before was cut
        if (b[i + 1] == ETX) return protocol::Measured::frame(i + 2 + (sum ? 2 : 0));
      }
    } else {
      for (std::size_t i = 1; i + 1 < b.size(); ++i) {
        if (b[i] == CR && b[i + 1] == LF) return protocol::Measured::frame(i + 2);
      }
    }
    if (b.size() > kMaxFrame) return protocol::Measured::bad(tr("a frame of {0} bytes without an end; discarded", b.size()));
    return protocol::Measured::need_more();
  });
}

// Format 5: the payload (length, F8, route, body) of a frame, the DLEs undoubled and the sum checked.
std::optional<Bytes> unwrap5(const Bytes& b, bool sum, std::string& error) {
  const std::size_t tail = sum ? 2 : 0;
  if (b.size() < 4 + tail || b[0] != DLE || b[1] != STX || b[b.size() - tail - 2] != DLE || b[b.size() - tail - 1] != ETX) {
    error = tr("not a format 5 frame");
    return std::nullopt;
  }
  Bytes payload;
  for (std::size_t i = 2; i < b.size() - tail - 2; ++i) {
    if (b[i] == DLE) {
      if (i + 1 >= b.size() - tail - 2 || b[i + 1] != DLE) {
        error = tr("a DLE in the data is not doubled");
        return std::nullopt;
      }
      ++i;
    }
    payload.push_back(b[i]);
  }
  if (sum) {
    std::string got(b.end() - 2, b.end());
    if (got != hex_text(sum_bytes(payload), 2)) {
      error = tr("the sum check {0} does not match ({1})", got, hex_text(sum_bytes(payload), 2));
      return std::nullopt;
    }
  }
  if (payload.size() < 3 + 7 || get_le16(payload, 0) != payload.size() - 2) {
    error = tr("the length of the format 5 frame does not match");
    return std::nullopt;
  }
  if (payload[2] != 0xF8) {
    error = tr("frame ID {0} is not F8 (4C)", hex_text(payload[2], 2));
    return std::nullopt;
  }
  return payload;
}

Bytes wrap5(const Bytes& route, const Bytes& body, bool sum) {
  Bytes payload;
  put_le16(payload, static_cast<std::uint32_t>(1 + route.size() + body.size()));
  payload.push_back(0xF8);
  payload.insert(payload.end(), route.begin(), route.end());
  payload.insert(payload.end(), body.begin(), body.end());
  Bytes out{DLE, STX};
  for (auto c : payload) {
    if (c == DLE) out.push_back(DLE);
    out.push_back(c);
  }
  out.push_back(DLE);
  out.push_back(ETX);
  if (sum) {
    std::string s = hex_text(sum_bytes(payload), 2);
    out.insert(out.end(), s.begin(), s.end());
  }
  return out;
}

// Format 4: ctrl head text [ETX] [sum] CR LF.
Bytes build4(std::uint8_t ctrl, const std::string& head, const std::string& text, bool sum) {
  std::string s = head + text;
  if (ctrl == STX) s.push_back(static_cast<char>(ETX));
  if (sum && (ctrl == ENQ || ctrl == STX)) s += sum_text(s);
  Bytes out{ctrl};
  out.insert(out.end(), s.begin(), s.end());
  out.push_back(CR);
  out.push_back(LF);
  return out;
}

// ---------------------------------------------------------------------------------------------
// 1C: commands as SLMP bodies

const char* const kNames1C[] = {"TS", "TC", "TN", "CS", "CC", "CN", "X", "Y", "M", "L", "S", "B", "F", "V", "D", "W", "R"};

// "D0100" -> the SLMP device.
std::optional<slmp::Address> device_from_1c(const std::string& s) {
  if (s.size() != 5) return std::nullopt;
  for (const char* n : kNames1C) {
    std::string name = n;
    if (s.rfind(name, 0) != 0) continue;
    std::string num = s.substr(name.size());
    if (num.find_first_not_of("0123456789ABCDEF") != std::string::npos) return std::nullopt;
    auto a = slmp::parse_address(name + num);
    if (!a || slmp::format_address(*a).rfind(name, 0) != 0) return std::nullopt;
    if (!slmp::devices()[a->device].hex && num.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    return a;
  }
  return std::nullopt;
}

// The SLMP device -> "D0100"; nullopt when 1C cannot name it.
std::optional<std::string> device_to_1c(const slmp::Address& a) {
  const auto& d = slmp::devices()[a.device];
  std::string name = d.name;
  bool known = false;
  for (const char* n : kNames1C) known = known || name == n;
  if (!known) return std::nullopt;
  const std::size_t digits = 5 - name.size();
  char buf[16];
  if (d.hex) std::snprintf(buf, sizeof buf, "%0*X", static_cast<int>(digits), a.number);
  else std::snprintf(buf, sizeof buf, "%0*u", static_cast<int>(digits), a.number);
  if (std::string(buf).size() != digits) return std::nullopt;
  return name + buf;
}

// A batch read / write body (0401 / 1401, subcommand 0000 / 0001) as a 1C body:
// command(2) wait(1) device(5) points(2) data.
std::optional<std::string> body_to_1c(const Bytes& body, std::string& error) {
  if (body.size() < 10) {
    error = tr("this request cannot be sent in a 1C frame (batch read and write only)");
    return std::nullopt;
  }
  const std::uint16_t command = static_cast<std::uint16_t>(get_le16(body, 0));
  const std::uint16_t sub = static_cast<std::uint16_t>(get_le16(body, 2));
  if ((command != slmp::cmd::batch_read && command != slmp::cmd::batch_write) || sub > 1) {
    error = tr("this request cannot be sent in a 1C frame (batch read and write only)");
    return std::nullopt;
  }
  slmp::Address a;
  a.number = static_cast<std::uint32_t>(body[4] | (body[5] << 8) | (body[6] << 16));
  bool found = false;
  for (std::size_t i = 0; i < slmp::devices().size(); ++i) {
    if (slmp::devices()[i].code == body[7]) a.device = i, found = true;
  }
  auto dev = found ? device_to_1c(a) : std::nullopt;
  if (!dev) {
    error = tr("{0} cannot be named in a 1C frame", found ? slmp::format_address(a) : hex_text(body[7], 2));
    return std::nullopt;
  }
  const std::uint32_t points = get_le16(body, 8);
  if (points == 0 || points > 256) {
    error = tr("a 1C frame takes 1..256 points, not {0}", points);
    return std::nullopt;
  }
  std::string out = std::string(sub ? "B" : "W") + (command == slmp::cmd::batch_read ? "R" : "W") + "0" + *dev + hex_text(points & 0xFF, 2);
  if (command == slmp::cmd::batch_write) {
    auto text = slmp::ascii::request_to_text(body, error);
    if (!text) return std::nullopt;
    out.append(text->begin() + 20, text->end());  // the data, written as in SLMP ASCII
  }
  return out;
}

// A 1C body -> an SLMP body; nullopt with the 1C error code.
std::optional<Bytes> body_from_1c(const std::string& t, std::uint32_t& code) {
  code = end1c::area;
  if (t.size() < 10) return std::nullopt;
  const std::string cmd = t.substr(0, 2);
  if (cmd != "BR" && cmd != "BW" && cmd != "WR" && cmd != "WW") return std::nullopt;
  if (!parse_hex_text(t, 2, 1)) return std::nullopt;
  auto dev = device_from_1c(t.substr(3, 5));
  auto points = parse_hex_text(t, 8, 2);
  if (!dev || !points) return std::nullopt;
  const bool bits = cmd[0] == 'B';
  const bool write = cmd[1] == 'W';
  if (bits && !slmp::devices()[dev->device].bit) return std::nullopt;
  const std::uint32_t n = *points == 0 ? 256 : *points;
  Bytes head;
  put_le16(head, write ? slmp::cmd::batch_write : slmp::cmd::batch_read);
  put_le16(head, bits ? 1 : 0);
  Bytes d = slmp::encode_device(*dev);
  head.insert(head.end(), d.begin(), d.end());
  put_le16(head, n);
  const std::string data = t.substr(10);
  if (!write) {
    if (!data.empty()) return std::nullopt;
    return head;
  }
  // The data is as in SLMP ASCII: write it after an SLMP ASCII head and read the whole.
  Bytes dummy = head;
  dummy.resize(head.size() + (bits ? (n + 1) / 2 : n * 2), 0);
  std::string error;
  auto text = slmp::ascii::request_to_text(dummy, error);
  if (!text) return std::nullopt;
  Bytes full(text->begin(), text->begin() + 20);
  full.insert(full.end(), data.begin(), data.end());
  std::uint16_t end = 0;
  auto bin = slmp::ascii::request_from_text(full, end);
  if (!bin) return std::nullopt;
  return bin;
}

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::optional<std::uint32_t> station;  // unset: answer any
  bool sum = true;
};

struct SessionState {
  protocol::FrameCutter cutter = make_cutter(true);
  bool configured = false;  // the cutter follows the server's sum check setting
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) cfg_ = *o;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    if (!s->configured) {
      s->cutter = make_cutter(cfg_.sum);
      s->configured = true;
    }
    for (auto& f : frames(s, s->cutter, data)) on_frame(s, f);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& frame) {
    if (frame[0] == DLE) {
      on_format5(s, frame);
      return;
    }
    if (frame.size() < 2 || frame[frame.size() - 2] != CR) {
      info(s, tr("{0} bytes that are not an MC frame; discarded", frame.size()));
      return;
    }
    // What came before the last control character was a frame cut short.
    std::size_t at = frame.size() - 2;
    while (at > 0 && !starts(frame[at - 1])) --at;
    if (at == 0) return;
    const std::uint8_t ctrl = frame[at - 1];
    std::string text(frame.begin() + static_cast<long>(at), frame.end() - 2);
    if (ctrl == ACK || ctrl == NAK) return;  // the host's answer to a read
    if (ctrl != ENQ) {
      info(s, tr("not an MC request; discarded"));
      return;
    }
    Kind kind = Kind::F1C;
    if (text.rfind("F8", 0) == 0) kind = Kind::F4C;
    else if (text.rfind("F9", 0) == 0) kind = Kind::F3C;
    else if (text.rfind("FB", 0) == 0) kind = Kind::F2C;
    const std::size_t head_len = std::string(frame_id(kind)).size() + route_chars(kind);
    std::string head = text.substr(0, std::min(head_len, text.size()));
    auto station = parse_hex_text(text, std::string(frame_id(kind)).size(), 2);
    if (text.size() < head_len || !station) {
      info(s, tr("not an MC request; discarded"));
      return;
    }
    if (cfg_.station && *station != *cfg_.station) {
      info(s, tr("station {0} is not ours, no response", *station));
      return;
    }
    const bool qna = kind != Kind::F1C;
    std::uint32_t code = 0;
    Bytes body;
    Bytes data;
    std::string body_text = text.substr(head_len);
    if (cfg_.sum) {
      if (body_text.size() < 2 || body_text.substr(body_text.size() - 2) != sum_text(text.substr(0, text.size() - 2))) {
        code = qna ? slmp::end::content : end1c::sum;
      }
      if (body_text.size() >= 2) body_text.resize(body_text.size() - 2);
    }
    if (code == 0) {
      if (qna) {
        std::uint16_t c = 0;
        auto bin = slmp::ascii::request_from_text(Bytes(body_text.begin(), body_text.end()), c);
        if (bin) body = *bin;
        code = c;
      } else {
        auto bin = body_from_1c(body_text, code);
        if (bin) {
          body = *bin;
          code = 0;
        }
      }
    }
    if (code == 0) {
      code = slmp::process(memory(), body, data);
      if (!qna && code != 0) code = end1c::area;
    }
    auto fault = slmp::fault_request(body, 0xFF);
    fault.unit = *station;
    auto rule = select_fault(s, fault);
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) { code = qna ? c & 0xFFFF : c & 0xFF; };
    faults.wrong_unit = [&] {
      std::size_t p = std::string(frame_id(kind)).size();
      head.replace(p, 2, hex_text((*station + 1) & 0x1F, 2));
    };
    const bool sum = cfg_.sum;
    faults.bad_checksum = [sum](Bytes& out) {
      // The last character of the sum (before CR LF), when there is one.
      if (!sum || out.empty() || out[0] != STX || out.size() < 5) return;
      auto& c = out[out.size() - 3];
      c = c == '0' ? '1' : '0';
    };
    faults.edit(rule);
    Bytes out;
    if (code != 0) {
      out = build4(NAK, head, hex_text(code, qna ? 4 : 2), false);
    } else {
      Bytes t = slmp::ascii::response_to_text(body, data);
      std::string answer(t.begin(), t.end());
      out = answer.empty() ? build4(ACK, head, "", false) : build4(STX, head, answer, cfg_.sum);
    }
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  void on_format5(const SessionPtr& s, const Bytes& frame) {
    std::string error;
    auto payload = unwrap5(frame, cfg_.sum, error);
    if (!payload) {
      info(s, tr("{0}, no response", error));
      return;
    }
    Bytes route(payload->begin() + 3, payload->begin() + 10);
    const std::uint32_t station = route[0];
    if (cfg_.station && station != *cfg_.station) {
      info(s, tr("station {0} is not ours, no response", station));
      return;
    }
    Bytes body(payload->begin() + 10, payload->end());
    Bytes data;
    std::uint32_t code = slmp::process(memory(), body, data);
    auto fault = slmp::fault_request(body, 0xFF);
    fault.unit = station;
    auto rule = select_fault(s, fault);
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) { code = c & 0xFFFF; };
    faults.wrong_unit = [&] { route[0] = static_cast<std::uint8_t>((station + 1) & 0x1F); };
    const bool sum = cfg_.sum;
    faults.bad_checksum = [sum](Bytes& out) {
      if (!sum || out.size() < 2) return;
      auto& c = out[out.size() - 1];
      c = c == '0' ? '1' : '0';
    };
    faults.edit(rule);
    Bytes answer{0xFF, 0xFF};
    put_le16(answer, code);
    if (code == 0) answer.insert(answer.end(), data.begin(), data.end());
    Bytes out = wrap5(route, answer, cfg_.sum);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  ServerConfig cfg_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  Kind kind = Kind::F4C;
  bool binary = false;  // format 5
  bool sum = true;
  std::uint8_t station = 0;
  std::uint8_t network = 0;
  std::uint8_t pc = 0xFF;
};

// A request: an SLMP one, or `text` (what follows the head, as sent).
struct Step : protocol::Request {
  std::shared_ptr<slmp::Request> slmp;
  std::string text;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg), cutter_(make_cutter(cfg.sum)) {
    head_ = frame_id(cfg.kind);
    switch (cfg.kind) {
      case Kind::F4C:
        head_ += hex_text(cfg.station, 2) + hex_text(cfg.network, 2) + hex_text(cfg.pc, 2) + "03FF" + "00" + "00";
        break;
      case Kind::F3C: head_ += hex_text(cfg.station, 2) + hex_text(cfg.network, 2) + hex_text(cfg.pc, 2) + "00"; break;
      case Kind::F2C: head_ += hex_text(cfg.station, 2) + "00"; break;
      case Kind::F1C: head_ += hex_text(cfg.station, 2) + hex_text(cfg.pc, 2); break;
    }
    route5_ = {cfg.station, cfg.network, cfg.pc, 0xFF, 0x03, 0x00, 0x00};
  }

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not an MC protocol request");
      return std::nullopt;
    }
    if (cfg_.binary) {
      if (!step->slmp) {
        error = tr("text requests are for the ASCII formats");
        return std::nullopt;
      }
      return wrap5(route5_, step->slmp->body, cfg_.sum);
    }
    std::string body = step->text;
    if (step->slmp) {
      auto t = cfg_.kind == Kind::F1C ? body_to_1c(step->slmp->body, error) : [&]() -> std::optional<std::string> {
        auto b = slmp::ascii::request_to_text(step->slmp->body, error);
        if (!b) return std::nullopt;
        return std::string(b->begin(), b->end());
      }();
      if (!t) return std::nullopt;
      body = *t;
    }
    return build4(ENQ, head_, body, cfg_.sum);
  }

  void on_data(const Bytes& data) override {
    std::vector<Bytes> frames;
    std::string error;
    bool ok = true;
    if (channel_->is_datagram()) {
      ok = cutter_.check_datagram(data, error);
      if (ok) frames.push_back(data);
    } else {
      ok = cutter_.feed(data, frames, error);
    }
    for (auto& f : frames) on_frame(f);
    if (ok) return;
    if (!waiting()) {
      log(LogKind::Error, {}, error);
      return;
    }
    protocol::Result r;
    r.message = error;
    complete(std::move(r));
  }

 private:
  void on_frame(const Bytes& frame) {
    if (!starts(frame[0])) {
      log(LogKind::Info, {}, tr("{0} bytes that are not an MC frame; discarded", frame.size()));
      return;
    }
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;
    r.response = frame;
    std::string error;
    if (cfg_.binary) {
      read5(step, frame, r);
    } else {
      read4(step, frame, r);
    }
    complete(std::move(r));
  }

  void read5(const Step& step, const Bytes& frame, protocol::Result& r) {
    std::string error;
    auto payload = unwrap5(frame, cfg_.sum, error);
    if (!payload) {
      r.message = error;
      return;
    }
    if (!std::equal(route5_.begin(), route5_.end(), payload->begin() + 3)) {
      r.message = tr("the answer is for another route ({0})", to_hex(Bytes(payload->begin() + 3, payload->begin() + 10)));
      return;
    }
    if (payload->size() < 14 || (*payload)[10] != 0xFF || (*payload)[11] != 0xFF) {
      r.message = tr("the answer has no answer ID (FF FF) and end code");
      return;
    }
    const std::uint16_t code = static_cast<std::uint16_t>(get_le16(*payload, 12));
    if (code != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = code;
      r.message = slmp::end_code_text(code);
      return;
    }
    Bytes data(payload->begin() + 14, payload->end());
    if (!slmp::read_values(*step.slmp, data, r.values, error)) {
      r.message = error;
      r.values = nlohmann::json::array();
      return;
    }
    r.status = protocol::Status::Ok;
  }

  void read4(const Step& step, const Bytes& frame, protocol::Result& r) {
    if (frame.size() < 3 || frame[frame.size() - 2] != CR) {
      r.message = tr("not an MC answer");
      return;
    }
    const std::uint8_t ctrl = frame[0];
    std::string text(frame.begin() + 1, frame.end() - 2);
    if (text.rfind(head_, 0) != 0) {
      r.message = tr("the answer's head \"{0}\" is not \"{1}\"", text.substr(0, head_.size()), head_);
      return;
    }
    std::string rest = text.substr(head_.size());
    const bool qna = cfg_.kind != Kind::F1C;
    if (ctrl == NAK) {
      auto code = parse_hex_text(rest, 0, qna ? 4 : 2);
      if (!code || rest.size() != (qna ? 4u : 2u)) {
        r.message = tr("not an MC answer");
        return;
      }
      r.status = protocol::Status::Exception;
      r.exc_code = *code;
      r.message = qna ? slmp::end_code_text(static_cast<std::uint16_t>(*code)) : tr("1C error code {0}", hex_text(*code, 2));
      return;
    }
    if (ctrl == ACK) {
      if (!rest.empty()) {
        r.message = tr("not an MC answer");
        return;
      }
      if (step.slmp && step.slmp->reads != slmp::Request::Reads::Nothing) {
        r.message = tr("the answer has no data");
        return;
      }
      r.status = protocol::Status::Ok;
      return;
    }
    if (ctrl != STX) {
      r.message = tr("not an MC answer");
      return;
    }
    if (cfg_.sum) {
      if (rest.size() < 3 || rest.substr(rest.size() - 2) != sum_text(text.substr(0, text.size() - 2))) {
        r.message = tr("the sum check does not match the answer");
        return;
      }
      rest.resize(rest.size() - 2);
    }
    if (rest.empty() || rest.back() != static_cast<char>(ETX)) {
      r.message = tr("the answer has no ETX");
      return;
    }
    rest.pop_back();
    if (!step.slmp) {
      r.status = protocol::Status::Ok;
      r.message = rest;
      return;
    }
    std::string error;
    auto bin = slmp::ascii::response_from_text(step.slmp->body, Bytes(rest.begin(), rest.end()), error);
    if (!bin) {
      r.message = error;
      return;
    }
    if (!slmp::read_values(*step.slmp, *bin, r.values, error)) {
      r.message = error;
      r.values = nlohmann::json::array();
      return;
    }
    r.status = protocol::Status::Ok;
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_;
  std::string head_;
  Bytes route5_;
};

// ---------------------------------------------------------------------------------------------
// The protocol

bool on_off(const YAML::Node& n, const std::string& what) {
  std::string v = text(n, what);
  if (v == "on" || v == "true") return true;
  if (v == "off" || v == "false") return false;
  fail(n, "{0} must be on or off", what);
}

class McSerialProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "mc-serial"; }
  std::string title() const override { return "MC protocol (serial)"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"serial", "tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"mc_frame", "format", "sum_check", "station", "network", "pc"}; }
  std::vector<std::string> server_keys() const override { return {"sum_check", "station"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::choice_field("mc_frame", tr("Frame"), {{"4c", "4C"}, {"3c", "3C"}, {"2c", "2C"}, {"1c", "1C"}}),
      protocol::choice_field("format", tr("Format"), {{"4", tr("Format 4 (ASCII)")}, {"5", tr("Format 5 (binary)")}}),
      protocol::switch_field("sum_check", tr("Sum check"), true),
      protocol::number_field("station", tr("Station"), 0, 31, "0"),
      protocol::number_field("network", tr("Network"), 0, 255, "0"),
      protocol::number_field("pc", tr("PC"), 0, 255, "255")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::switch_field("sum_check", tr("Sum check"), true),
      protocol::number_field("station", tr("Station"), 0, 31, tr("any"))};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["mc_frame"]) {
      std::string f = text(root["mc_frame"], "mc_frame");
      for (auto& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (f == "4c") o->kind = Kind::F4C;
      else if (f == "3c") o->kind = Kind::F3C;
      else if (f == "2c") o->kind = Kind::F2C;
      else if (f == "1c") o->kind = Kind::F1C;
      else fail(root["mc_frame"], "mc_frame must be 4c, 3c, 2c or 1c");
    }
    if (root["format"]) {
      std::string f = text(root["format"], "format");
      if (f != "4" && f != "5") fail(root["format"], "format must be 4 (ASCII) or 5 (binary, 4C only)");
      o->binary = f == "5";
      if (o->binary && o->kind != Kind::F4C) fail(root["format"], "format 5 is for the 4C frame only");
    }
    if (root["sum_check"]) o->sum = on_off(root["sum_check"], "sum_check");
    if (root["station"]) o->station = static_cast<std::uint8_t>(integer_in(root["station"], "station", 0, 31));
    if (root["network"]) o->network = static_cast<std::uint8_t>(integer_in(root["network"], "network", 0, 255));
    if (root["pc"]) o->pc = static_cast<std::uint8_t>(integer_in(root["pc"], "pc", 0, 255));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap()) {
      if (node["station"]) o->station = static_cast<std::uint32_t>(integer_in(node["station"], "station", 0, 31));
      if (node["sum_check"]) o->sum = on_off(node["sum_check"], "sum_check");
    }
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "X") return tr("Input");
    if (n == "Y") return tr("Output");
    if (n == "M") return tr("Internal relay");
    if (n == "L") return tr("Latch relay");
    if (n == "F") return tr("Annunciator");
    if (n == "V") return tr("Edge relay");
    if (n == "B") return tr("Link relay");
    if (n == "SM") return tr("Special relay");
    if (n == "SB") return tr("Link special relay");
    if (n == "DX") return tr("Direct input");
    if (n == "DY") return tr("Direct output");
    if (n == "TS") return tr("Timer contact");
    if (n == "TC") return tr("Timer coil");
    if (n == "SS") return tr("Retentive timer contact");
    if (n == "SC") return tr("Retentive timer coil");
    if (n == "CS") return tr("Counter contact");
    if (n == "CC") return tr("Counter coil");
    if (n == "D") return tr("Data register");
    if (n == "W") return tr("Link register");
    if (n == "R") return tr("File register");
    if (n == "ZR") return tr("File register (serial numbers)");
    if (n == "SD") return tr("Special register");
    if (n == "SW") return tr("Link special register");
    if (n == "TN") return tr("Timer current value");
    if (n == "SN") return tr("Retentive timer current value");
    if (n == "CN") return tr("Counter current value");
    if (n == "Z") return tr("Index register");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "batch_read") return tr("Batch read");
    if (n == "batch_write") return tr("Batch write");
    if (n == "random_read") return tr("Random read");
    if (n == "random_write") return tr("Random write");
    if (n == "read_type_name") return tr("Read the model name");
    if (n == "loopback") return tr("Loopback test");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return slmp::memory_areas(); }

  // SLMP requests ({ read: D100, count: 2 }, ...), or { text: "..." }: what follows the head, as
  // sent (the sum and CR LF are added).
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    auto step = std::make_shared<Step>();
    if (n.IsMap() && n["text"]) {
      if (n.size() != 1) fail(n, "text is a request of its own: {0}", "{ text: \"04010000D*0001000001\" }");
      step->text = text(n["text"], "text");
      return step;
    }
    step->slmp = slmp::parse_request(n);
    return step;
  }

  std::optional<std::uint32_t> parse_function(const std::string& t) const override {
    auto c = slmp::parse_command(t);
    if (!c) return std::nullopt;
    return *c;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (auto c : slmp::known_commands()) out.push_back(slmp::command_name(c));
    return out;
  }
  std::string function_name(std::uint32_t code) const override {
    return code <= 0xFFFF ? slmp::command_name(static_cast<std::uint16_t>(code)) : std::to_string(code);
  }
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongUnit, FaultAction::BadChecksum});
  }

  std::shared_ptr<protocol::Server> create_server(asio::io_context& io, protocol::ServerSettings s) const override {
    return std::make_shared<Server>(io, std::move(s));
  }
  std::shared_ptr<protocol::Client> create_client(asio::io_context& io, transport::ChannelPtr main,
                                                  protocol::ClientSettings s) const override {
    ClientConfig cfg;
    if (const auto* o = dynamic_cast<const ClientConfig*>(s.options.get())) cfg = *o;
    auto c = std::make_shared<Client>(io, std::move(main), s.timeout_ms, cfg);
    c->start();
    return c;
  }
};

}  // namespace

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<McSerialProtocol>(); }

}  // namespace sekimori::mc_serial
