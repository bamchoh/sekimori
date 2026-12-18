// Pro-face Memory Link: the host reads and writes the display's words (system area and user area,
// addresses 0..9999) with ESC commands. Written from Pro-face's GP-Pro EX device connection manual
// for the "Memory Link" driver (chapters "SIO" and "LAN"); the manual's worked examples are in
// tests/test_memlink.cpp.
//
// Ethernet (frame: ethernet, TCP or UDP), binary only:
//   command:  'B' tc(1) dc(1) frame_no(1) length(4, big endian)  body
//   response: 'b' 0     0     0          length(4)              body
//   body of a command:  ESC 'R' address(2) count(2)  |  ESC 'W' address(2) count(2) words(2 x count)
//   body of a response: ACK (06h)  |  NAK (15h)  |  ESC 'A' words(2 x count)
//   Numbers are big endian; length counts the body. tc / dc are 0 for a plain exchange (the
//   transaction marker and destination block they can announce are not supported).
//
// Serial (frame: serial), extended mode ("拡張モード"), ASCII (code: ascii) or binary (code: binary):
//   command:  [ENQ station(2)] ESC cmd fields [sum] [CR LF]
//   answer:   [station(2)] ACK [CR LF]  |  [station(2)] NAK [CR LF]
//           | [station(2)] ESC 'A' words [ETX sum] [CR LF]
//   A field is 4 hex characters in ASCII, 2 bytes (big endian) in binary. The write command
//   carries its word count: ESC 'W' address count words. The sum (checksum: on) is the low byte of
//   the sum of the bytes from ESC (2 hex characters in ASCII, 1 byte in binary); in an answer it
//   runs through ETX. CR LF (crlf: on) is for ASCII only. The station number (station: 0..31, the
//   1:n connection) is 2 hex characters; unset is the 1:1 connection. In binary 1:n, a 05h or 02h
//   byte after the station is sent twice.
// Compatible mode ("互換モード", mode: compatible), ASCII, 1:1:
//   ESC 'R' address count CR -> ESC 'A' words CR;  ESC 'W' address words CR (no answer).
//
// Checked against the manual's examples: ESC W 0064 0002 1A2C 145B with the ASCII sum C1 and the
// binary sum 8D, ESC R 0064 0002 with F9 (ASCII) / D3 (binary), the answer ESC A 1A2C 145B ETX
// with 22 (ASCII) / 14 (binary). Not checked with a real display: the bytes before an answer in
// the 1:n connection (taken as the station number, an STX before it is accepted), the station
// number as 2 characters in binary, an error code after NAK (the manual shows the codes on the
// display; the client takes 2 hex characters between NAK and CR LF as the code if there are any).
#include "protocol.hpp"

#include <cstdio>

#include "byte_order.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::memlink {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 8020;  // the display's port is set in GP-Pro EX (1024..65535)
constexpr std::uint32_t kWords = 10000;      // addresses 0000h..270Fh
constexpr std::size_t kHeader = 8;           // Ethernet: marker, tc, dc, frame number, length
constexpr std::size_t kMaxBody = 4 + 2 * 1024;

constexpr std::uint8_t STX = 0x02, ETX = 0x03, ENQ = 0x05, ACK = 0x06, LF = 0x0A, CR = 0x0D, NAK = 0x15, ESC = 0x1B;

namespace fn {
constexpr std::uint8_t read = 'R';
constexpr std::uint8_t write = 'W';
}  // namespace fn

const char* kArea = "memory";

std::vector<protocol::AreaInfo> memory_areas() { return {{kArea, protocol::ValueType::UInt, kWords}}; }

std::string hex2(std::uint32_t v) {
  char buf[3];
  std::snprintf(buf, sizeof buf, "%02X", v & 0xFF);
  return buf;
}

std::string hex_byte(std::uint8_t c) { return hex2(c) + "h"; }

// ---------------------------------------------------------------------------------------------
// Options (the same keys for the client and the server)

struct Link : protocol::Options {
  bool serial = false;      // frame: ethernet | serial
  bool binary = false;      // code: ascii | binary (serial)
  bool compatible = false;  // mode: extended | compatible (serial)
  std::optional<std::uint8_t> station;  // 1:n (serial); unset: 1:1
  bool checksum = true;     // ETX and sum (serial, extended)
  bool crlf = true;         // CR LF after a frame (serial, extended, ASCII)

  bool ascii() const { return serial && !binary; }
  bool multi() const { return serial && !compatible && station.has_value(); }
  bool stuffed() const { return serial && binary && multi(); }
  bool sums() const { return serial && !compatible && checksum; }
  bool terminated() const { return serial && !compatible && !binary && crlf; }
  // The most words one command carries.
  std::uint32_t max_count() const { return serial && !binary ? 256 : 512; }
};

void parse_link(const YAML::Node& node, Link& o) {
  if (!node || !node.IsMap()) return;
  if (node["frame"]) {
    std::string f = text(node["frame"], "frame");
    if (f != "ethernet" && f != "serial") fail(node["frame"], "frame is ethernet or serial");
    o.serial = f == "serial";
  }
  if (node["code"]) {
    std::string c = text(node["code"], "code");
    if (c != "ascii" && c != "binary") fail(node["code"], "code is ascii or binary");
    o.binary = c == "binary";
  }
  if (node["mode"]) {
    std::string m = text(node["mode"], "mode");
    if (m != "extended" && m != "compatible") fail(node["mode"], "mode is extended or compatible");
    o.compatible = m == "compatible";
  }
  if (node["station"]) o.station = static_cast<std::uint8_t>(integer_in(node["station"], "station", 0, 31));
  if (node["checksum"]) o.checksum = node["checksum"].as<bool>();
  if (node["crlf"]) o.crlf = node["crlf"].as<bool>();
  if (o.compatible && o.binary) fail(node["code"], "the compatible mode is ASCII only");
}

// ---------------------------------------------------------------------------------------------
// Commands and what the display does with them

struct Command {
  std::uint8_t cmd = 0;
  std::uint16_t address = 0;
  std::uint16_t count = 0;
  std::vector<std::uint16_t> words;  // write
};

enum class Answer { Ack, Nak, Data, None };

struct Reply {
  Answer kind = Answer::Nak;
  std::vector<std::uint16_t> words;  // Data
};

// Does a command with the display's words.
Reply process(protocol::Memory& m, const Command& c, std::uint32_t max_count) {
  Reply r;
  if (c.cmd != fn::read && c.cmd != fn::write) return r;  // undefined command (error 10)
  if (c.count == 0 || c.count > max_count) return r;
  if (static_cast<std::uint32_t>(c.address) + c.count > kWords) return r;  // system area range (FA / FB)
  std::lock_guard lock(m.mutex());
  if (c.cmd == fn::read) {
    for (std::uint32_t i = 0; i < c.count; ++i) r.words.push_back(static_cast<std::uint16_t>(m.get(0, c.address + i)));
    r.kind = Answer::Data;
  } else {
    if (c.words.size() != c.count) return r;  // data count mismatch (12)
    for (std::uint32_t i = 0; i < c.count; ++i) m.set(0, c.address + i, c.words[i]);
    r.kind = Answer::Ack;
  }
  return r;
}

FaultRequest fault_request(const Command& c, std::optional<std::uint8_t> station) {
  FaultRequest q;
  q.function = c.cmd;
  if (station) q.unit = *station;
  if (c.cmd == fn::read || c.cmd == fn::write) {
    q.area = kArea;
    q.address = c.address;
    q.count = c.count;
  }
  return q;
}

// ---------------------------------------------------------------------------------------------
// Ethernet frames

Bytes ethernet_frame(std::uint8_t marker, const Bytes& body) {
  Bytes out{marker, 0, 0, 0};
  put_be32(out, static_cast<std::uint32_t>(body.size()));
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

protocol::Measured ethernet_measure(const Bytes& b) {
    if (b[0] != 'B' && b[0] != 'b') {
      return protocol::Measured::bad(tr("not a Memory Link frame (first byte {0}); {1} bytes discarded", hex_byte(b[0]), b.size()));
    }
    if (b.size() < kHeader) return protocol::Measured::need_more();
    std::uint32_t length = get_be32(b, 4);
    if (length > kMaxBody) return protocol::Measured::bad(tr("length {0} is out of range; {1} bytes discarded", length, b.size()));
    return protocol::Measured::frame(kHeader + length);
}

protocol::FrameCutter ethernet_cutter() { return protocol::FrameCutter(ethernet_measure); }

// ---------------------------------------------------------------------------------------------
// Serial frames

void put_field(Bytes& out, std::uint16_t v, bool binary) {
  if (binary) {
    put_be16(out, v);
  } else {
    char buf[5];
    std::snprintf(buf, sizeof buf, "%04X", v);
    out.insert(out.end(), buf, buf + 4);
  }
}

std::uint8_t sum_of(const Bytes& b) {
  std::uint32_t s = 0;
  for (auto c : b) s += c;
  return static_cast<std::uint8_t>(s);
}

// prefix, then core (from ESC) with ETX and the sum as the link says, then CR LF.
// sum_delta makes a wrong sum on purpose (the bad_checksum fault).
Bytes serial_frame(const Link& l, const std::string& prefix, Bytes core, bool etx, int sum_delta = 0) {
  Bytes out(prefix.begin(), prefix.end());
  if (l.compatible) {
    out.insert(out.end(), core.begin(), core.end());
    out.push_back(CR);
    return out;
  }
  if (l.sums()) {
    if (etx) core.push_back(ETX);
    std::uint8_t s = static_cast<std::uint8_t>(sum_of(core) + sum_delta);
    if (l.binary) {
      core.push_back(s);
    } else {
      std::string h = hex2(s);
      core.insert(core.end(), h.begin(), h.end());
    }
  }
  for (auto c : core) {
    if (l.stuffed() && (c == ENQ || c == STX)) out.push_back(c);
    out.push_back(c);
  }
  if (l.terminated()) {
    out.push_back(CR);
    out.push_back(LF);
  }
  return out;
}

Bytes serial_command(const Link& l, const Command& c) {
  Bytes core{ESC, c.cmd};
  put_field(core, c.address, l.binary);
  if (c.cmd == fn::read || !l.compatible) put_field(core, c.count, l.binary);
  for (auto w : c.words) put_field(core, w, l.binary);
  std::string prefix = l.multi() ? std::string(1, static_cast<char>(ENQ)) + hex2(*l.station) : "";
  return serial_frame(l, prefix, std::move(core), false);
}

Bytes serial_answer(const Link& l, std::optional<std::uint8_t> station, const Reply& r, int sum_delta = 0) {
  std::string prefix = l.multi() && station ? hex2(*station) : "";
  if (r.kind == Answer::Data) {
    Bytes core{ESC, 'A'};
    for (auto w : r.words) put_field(core, w, l.binary);
    return serial_frame(l, prefix, std::move(core), true, sum_delta);
  }
  Bytes out(prefix.begin(), prefix.end());
  out.push_back(r.kind == Answer::Ack ? ACK : NAK);
  if (l.terminated()) {
    out.push_back(CR);
    out.push_back(LF);
  }
  return out;
}

// Reading a serial frame from the start of a buffer. Throws More when it is not all there yet,
// Bad when it cannot be a frame.
struct More {};
struct Bad {
  std::string error;
};

int hex_digit(std::uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

class Reader {
 public:
  Reader(const Bytes& b, const Link& l) : b_(b), l_(l) {}

  std::size_t pos() const { return pos_; }
  std::uint8_t peek() const {
    if (pos_ >= b_.size()) throw More{};
    return b_[pos_];
  }
  // A byte as it is on the wire.
  std::uint8_t raw() {
    std::uint8_t c = peek();
    ++pos_;
    return c;
  }
  void expect_raw(std::uint8_t want) {
    std::uint8_t c = raw();
    if (c != want) throw Bad{tr("{0} where {1} was expected", hex_byte(c), hex_byte(want))};
  }
  // A byte of the part after the station: doubled 05h / 02h in binary 1:n, counted in the sum.
  std::uint8_t byte(bool summed = true) {
    std::uint8_t c = raw();
    if (l_.stuffed() && (c == ENQ || c == STX) && raw() != c) {
      throw Bad{tr("{0} is not sent twice", hex_byte(c))};
    }
    if (summed) sum_ += c;
    return c;
  }
  void expect(std::uint8_t want) {
    std::uint8_t c = byte();
    if (c != want) throw Bad{tr("{0} where {1} was expected", hex_byte(c), hex_byte(want))};
  }
  std::uint32_t hex(int digits, bool summed = true, bool raw_bytes = false) {
    std::uint32_t v = 0;
    for (int i = 0; i < digits; ++i) {
      std::uint8_t c = raw_bytes ? raw() : byte(summed);
      int d = hex_digit(c);
      if (d < 0) throw Bad{tr("{0} is not a hex digit", hex_byte(c))};
      v = v * 16 + static_cast<std::uint32_t>(d);
    }
    return v;
  }
  std::uint16_t field() {
    if (!l_.binary) return static_cast<std::uint16_t>(hex(4));
    std::uint16_t hi = byte();
    return static_cast<std::uint16_t>(hi << 8 | byte());
  }
  void start_sum() { sum_ = 0; }
  std::uint8_t sum() const { return static_cast<std::uint8_t>(sum_); }
  // The sum at the end of a frame; true if it is the one computed.
  bool check_sum() {
    std::uint8_t want = sum();
    std::uint8_t got = l_.binary ? byte(false) : static_cast<std::uint8_t>(hex(2, false));
    return got == want;
  }
  void terminator() {
    if (l_.compatible) {
      expect_raw(CR);
    } else if (l_.terminated()) {
      expect_raw(CR);
      expect_raw(LF);
    }
  }
  // Skips through the next LF (an unreadable ASCII frame that ends with CR LF).
  void skip_line() {
    while (raw() != LF) {
    }
  }

 private:
  const Bytes& b_;
  const Link& l_;
  std::size_t pos_ = 0;
  std::uint32_t sum_ = 0;
};

// A command as the display reads it.
struct ReadCommand {
  Command command;
  std::optional<std::uint8_t> station;
  bool readable = true;  // false: answer NAK (an undefined command, a wrong sum, a bad count)
  std::string problem;
  std::size_t length = 0;
};

ReadCommand read_command(const Bytes& b, const Link& l) {
  ReadCommand out;
  Reader r(b, l);
  auto& c = out.command;
  if (l.multi()) {
    r.expect_raw(ENQ);
    out.station = static_cast<std::uint8_t>(r.hex(2, false, true));
  }
  r.start_sum();
  r.expect(ESC);
  c.cmd = r.byte();
  if (c.cmd != fn::read && c.cmd != fn::write) {
    if (!l.terminated() && !l.compatible) throw Bad{tr("command {0} is not known", hex_byte(c.cmd))};
    if (l.compatible) {
      while (r.raw() != CR) {
      }
    } else {
      r.skip_line();
    }
    out.readable = false;
    out.problem = tr("command {0} is not known", hex_byte(c.cmd));
    out.length = r.pos();
    return out;
  }
  c.address = r.field();
  if (l.compatible && c.cmd == fn::write) {
    while (r.peek() != CR) {
      c.words.push_back(r.field());
      if (c.words.size() > l.max_count()) throw Bad{tr("more than {0} words", l.max_count())};
    }
    c.count = static_cast<std::uint16_t>(c.words.size());
  } else {
    c.count = r.field();
  }
  if (c.cmd == fn::write && !l.compatible) {
    if (c.count == 0 || c.count > l.max_count()) {
      if (!l.terminated()) throw Bad{tr("word count {0} is out of range", c.count)};
      r.skip_line();
      out.readable = false;
      out.problem = tr("word count {0} is out of range", c.count);
      out.length = r.pos();
      return out;
    }
    for (std::uint32_t i = 0; i < c.count; ++i) c.words.push_back(r.field());
  }
  if (l.sums()) {
    std::uint8_t without_etx = r.sum();
    bool etx = r.peek() == ETX;  // a host may put ETX before the sum; the sum is then through ETX
    if (etx) r.byte();
    std::uint8_t want = r.sum();
    std::uint8_t got = l.binary ? r.byte(false) : static_cast<std::uint8_t>(r.hex(2, false));
    if (got != want && got != without_etx) {
      out.readable = false;
      out.problem = tr("the sum is {0}, expected {1}", hex2(got), hex2(want));
    }
  }
  r.terminator();
  out.length = r.pos();
  return out;
}

// An answer as the host reads it, for the command it sent.
struct ReadAnswer {
  std::optional<std::uint8_t> station;
  Answer kind = Answer::None;
  std::vector<std::uint16_t> words;
  std::optional<std::uint32_t> code;  // after NAK
  bool sum_ok = true;
  std::size_t length = 0;
};

ReadAnswer read_answer(const Bytes& b, const Link& l, std::uint16_t count) {
  ReadAnswer out;
  Reader r(b, l);
  if (l.multi()) {
    if (r.peek() == STX) r.raw();
    out.station = static_cast<std::uint8_t>(r.hex(2, false, true));
  }
  std::uint8_t first = r.peek();
  if (first == ACK || first == NAK) {
    r.raw();
    out.kind = first == ACK ? Answer::Ack : Answer::Nak;
    if (out.kind == Answer::Nak && l.terminated() && r.peek() != CR) {
      std::uint32_t code = 0;
      int digits = 0;
      while (r.peek() != CR) {
        int d = hex_digit(r.raw());
        if (d < 0 || ++digits > 2) throw Bad{tr("NAK is followed by something that is not an error code")};
        code = code * 16 + static_cast<std::uint32_t>(d);
      }
      out.code = code;
    }
    if (l.terminated()) r.terminator();  // compatible mode: NAK alone
    out.length = r.pos();
    return out;
  }
  r.start_sum();
  r.expect(ESC);
  r.expect('A');
  for (std::uint32_t i = 0; i < count; ++i) out.words.push_back(r.field());
  if (l.sums()) {
    r.expect(ETX);
    out.sum_ok = r.check_sum();
  }
  r.terminator();
  out.kind = Answer::Data;
  out.length = r.pos();
  return out;
}

template <class F>
protocol::Measured measure_with(F&& read) {
  try {
    return protocol::Measured::frame(read());
  } catch (const More&) {
    return protocol::Measured::need_more();
  } catch (const Bad& e) {
    return protocol::Measured::bad(e.error);
  }
}

// ---------------------------------------------------------------------------------------------
// Server (the display)

struct SessionState {
  std::optional<protocol::FrameCutter> cutter;
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<Link>()) link_ = *o;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    if (!s->cutter) {
      if (link_.serial) {
        s->cutter.emplace([this](const Bytes& b) { return measure_with([&] { return read_command(b, link_).length; }); });
      } else {
        s->cutter.emplace(ethernet_cutter());
      }
    }
    for (auto& frame : frames(s, *s->cutter, data)) {
      if (link_.serial) {
        on_serial(s, frame);
      } else {
        on_ethernet(s, frame);
      }
    }
  }

 private:
  void on_ethernet(const SessionPtr& s, const Bytes& frame) {
    if (frame[0] != 'B') {
      info(s, tr("not a command frame; no response"));
      return;
    }
    if (frame[1] != 0 || frame[2] != 0) info(s, tr("transaction control {0} / destination control {1} are not supported; answered as a plain exchange", frame[1], frame[2]));
    Bytes body(frame.begin() + kHeader, frame.end());
    Command c;
    bool parsed = body.size() >= 6 && body[0] == ESC;
    if (parsed) {
      c.cmd = body[1];
      c.address = get_be16(body, 2);
      c.count = get_be16(body, 4);
      if (c.cmd == fn::write) {
        if (body.size() != 6 + 2u * c.count) {
          parsed = false;
        } else {
          for (std::size_t i = 0; i < c.count; ++i) c.words.push_back(get_be16(body, 6 + 2 * i));
        }
      } else if (c.cmd == fn::read && body.size() != 6) {
        parsed = false;
      }
    } else if (body.size() >= 2 && body[0] == ESC) {
      c.cmd = body[1];
    }
    Reply res = parsed ? process(memory(), c, link_.max_count()) : Reply{};
    auto rule = select_fault(s, fault_request(c, std::nullopt));
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t) { res = Reply{}; };
    faults.bad_checksum = [](Bytes& out) { out[7] = static_cast<std::uint8_t>(out[7] + 1); };  // length one too long
    faults.edit(rule);
    Bytes answer;
    if (res.kind == Answer::Data) {
      answer = {ESC, 'A'};
      for (auto w : res.words) put_be16(answer, w);
    } else {
      answer.push_back(res.kind == Answer::Ack ? ACK : NAK);
    }
    Bytes out = ethernet_frame('b', answer);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  void on_serial(const SessionPtr& s, const Bytes& frame) {
    ReadCommand rc = read_command(frame, link_);
    if (link_.multi() && rc.station != link_.station) {
      if (rc.station == 0xFF && rc.readable) {  // to every station: done, never answered
        process(memory(), rc.command, link_.max_count());
        info(s, tr("station FF (all stations): done, no response"));
      } else {
        info(s, tr("station {0} is not ours, no response", hex2(rc.station.value_or(0))));
      }
      return;
    }
    if (!rc.readable) info(s, rc.problem);
    Reply res = rc.readable ? process(memory(), rc.command, link_.max_count()) : Reply{};
    if (link_.compatible && rc.command.cmd == fn::write && res.kind == Answer::Ack) res.kind = Answer::None;
    auto rule = select_fault(s, fault_request(rc.command, rc.station));
    std::optional<std::uint8_t> station = rc.station;
    int sum_delta = 0;
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t) { res = Reply{}; };
    faults.wrong_unit = [&] {
      if (station) station = static_cast<std::uint8_t>(*station + 1);
    };
    faults.bad_checksum = [&](Bytes& out) {
      sum_delta = 1;
      if (res.kind == Answer::Data && link_.sums()) out = serial_answer(link_, station, res, sum_delta);
    };
    faults.edit(rule);
    if (res.kind == Answer::None) return;  // compatible mode: a write has no answer
    Bytes out = serial_answer(link_, station, res);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  Link link_;
};

// ---------------------------------------------------------------------------------------------
// Client (the host)

struct Step : protocol::Request {
  Command command;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, Link link)
      : RequestClient(io, std::move(ch), timeout_ms), link_(link) {}

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "Memory Link");
      return std::nullopt;
    }
    const Command& c = step->command;
    if (c.count > link_.max_count()) {
      error = tr("{0} words in one command; at most {1} here", c.count, link_.max_count());
      return std::nullopt;
    }
    if (!link_.serial) {
      Bytes body{ESC, c.cmd};
      put_be16(body, c.address);
      put_be16(body, c.count);
      for (auto w : c.words) put_be16(body, w);
      return ethernet_frame('B', body);
    }
    if (link_.compatible && c.cmd == fn::write) {
      // No answer comes: the request is done once it is sent.
      asio::post(io_, [weak = std::weak_ptr<RequestClient>(shared_from_this()), this, token = ++token_] {
        auto self = weak.lock();
        if (!self || !waiting() || token != token_) return;
        protocol::Result r;
        r.status = protocol::Status::Ok;
        complete(std::move(r));
      });
    }
    return serial_command(link_, c);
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
    r.response = data;
    complete(std::move(r));
  }

 private:
  protocol::Measured measure(const Bytes& b) {
    if (!link_.serial) return ethernet_measure(b);
    if (!waiting()) return protocol::Measured::bad(tr("no request is waiting; {0} bytes discarded", b.size()));
    const auto& c = dynamic_cast<const Step&>(*current().request).command;
    std::uint16_t count = c.cmd == fn::read ? c.count : 0;
    return measure_with([&] { return read_answer(b, link_, count).length; });
  }

  void on_frame(const Bytes& frame) {
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& c = dynamic_cast<const Step&>(*current().request).command;
    protocol::Result r;  // Error unless set below
    r.response = frame;
    Answer kind = Answer::None;
    std::vector<std::uint16_t> words;
    std::optional<std::uint32_t> code;
    if (!link_.serial) {
      if (frame[0] != 'b') {
        log(LogKind::Info, {}, tr("not a response frame; discarded"));
        return;
      }
      Bytes body(frame.begin() + kHeader, frame.end());
      if (body.size() == 1 && (body[0] == ACK || body[0] == NAK)) {
        kind = body[0] == ACK ? Answer::Ack : Answer::Nak;
      } else if (body.size() >= 2 && body[0] == ESC && body[1] == 'A') {
        if ((body.size() - 2) % 2 != 0 || c.cmd != fn::read || body.size() != 2 + 2u * c.count) {
          r.message = tr("the response has {0} data bytes, expected {1}", body.size() - 2, 2 * c.count);
          complete(std::move(r));
          return;
        }
        for (std::size_t i = 2; i < body.size(); i += 2) words.push_back(get_be16(body, i));
        kind = Answer::Data;
      } else {
        // Something the display sends by itself (an interrupt, a demand for polling): not an answer.
        log(LogKind::Info, {}, tr("not an answer to the command (body {0}); discarded", to_hex(body)));
        return;
      }
    } else {
      ReadAnswer a = read_answer(frame, link_, c.cmd == fn::read ? c.count : 0);
      if (link_.multi() && a.station != link_.station) {
        log(LogKind::Info, {}, tr("station {0} is not the one asked ({1}); discarded", hex2(a.station.value_or(0)), hex2(*link_.station)));
        return;
      }
      if (!a.sum_ok) {
        r.message = tr("the sum of the response is wrong");
        complete(std::move(r));
        return;
      }
      kind = a.kind;
      words = std::move(a.words);
      code = a.code;
    }
    if (kind == Answer::Nak) {
      r.status = protocol::Status::Exception;
      r.exc_code = code.value_or(0);
      r.message = code ? tr("NAK, error code {0}", hex2(*code)) : tr("NAK");
    } else if (c.cmd == fn::read && kind == Answer::Data) {
      for (auto w : words) r.values.push_back(w);
      r.status = protocol::Status::Ok;
    } else if (c.cmd == fn::write && kind == Answer::Ack) {
      r.status = protocol::Status::Ok;
    } else {
      r.message = tr("the response does not match the request");
    }
    complete(std::move(r));
  }

  Link link_;
  protocol::FrameCutter cutter_{[this](const Bytes& b) { return measure(b); }};
  std::uint64_t token_ = 0;
};

// ---------------------------------------------------------------------------------------------
// The protocol

class MemlinkProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "memlink"; }
  std::string title() const override { return "Pro-face Memory Link"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"tcp", "udp", "serial"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"frame", "code", "mode", "station", "checksum", "crlf"}; }
  std::vector<std::string> server_keys() const override { return {"frame", "code", "mode", "station", "checksum", "crlf"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::choice_field("frame", tr("Frame"), {{"ethernet", "Ethernet"}, {"serial", tr("Serial")}}),
      protocol::choice_field("code", tr("Code"), {{"ascii", "ASCII"}, {"binary", "Binary"}}),
      protocol::choice_field("mode", tr("Mode"), {{"extended", tr("Extended")}, {"compatible", tr("Compatible")}}),
      protocol::number_field("station", tr("Station"), 0, 31, tr("none")),
      protocol::switch_field("checksum", tr("Checksum"), true),
      protocol::switch_field("crlf", tr("CR LF at the end"), true)};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::choice_field("frame", tr("Frame"), {{"ethernet", "Ethernet"}, {"serial", tr("Serial")}}),
      protocol::choice_field("code", tr("Code"), {{"ascii", "ASCII"}, {"binary", "Binary"}}),
      protocol::choice_field("mode", tr("Mode"), {{"extended", tr("Extended")}, {"compatible", tr("Compatible")}}),
      protocol::number_field("station", tr("Station"), 0, 31, tr("none")),
      protocol::switch_field("checksum", tr("Checksum"), true),
      protocol::switch_field("crlf", tr("CR LF at the end"), true)};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<Link>();
    parse_link(root, *o);
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<Link>();
    parse_link(node, *o);
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "memory") return tr("Memory");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "read") return tr("Read");
    if (n == "write") return tr("Write");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  // request: { read: 100, count: 2 } | { write: 100, values: [0x1A2C, 0x145B] } (also value: 1)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: {0}", "read, write");
    check_keys(n, {"read", "write", "count", "value", "values"});
    auto step = std::make_shared<Step>();
    auto& c = step->command;
    if (n["read"]) {
      c.cmd = fn::read;
      c.address = static_cast<std::uint16_t>(integer_in(n["read"], "read", 0, kWords - 1));
      c.count = n["count"] ? static_cast<std::uint16_t>(integer_in(n["count"], "count", 1, 512)) : 1;
    } else if (n["write"]) {
      c.cmd = fn::write;
      c.address = static_cast<std::uint16_t>(integer_in(n["write"], "write", 0, kWords - 1));
      const YAML::Node v = n["values"] ? n["values"] : n["value"];
      if (!v) fail(n, "write needs value or values");
      if (v.IsSequence()) {
        for (const auto& x : v) c.words.push_back(word_value(x));
      } else {
        c.words.push_back(word_value(v));
      }
      if (c.words.empty() || c.words.size() > 512) fail(v, "{0} must be {1}..{2}", "values", 1, 512);
      c.count = static_cast<std::uint16_t>(c.words.size());
    } else {
      fail(n, "request must be a map: {0}", "read, write");
    }
    return step;
  }

  std::optional<std::uint32_t> parse_function(const std::string& text) const override {
    if (text == "read") return fn::read;
    if (text == "write") return fn::write;
    return std::nullopt;
  }
  std::vector<std::string> function_names() const override { return {"read", "write"}; }
  std::string function_name(std::uint32_t code) const override {
    return code == fn::read ? "read" : code == fn::write ? "write" : std::to_string(code);
  }
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongUnit, FaultAction::BadChecksum});
  }

  std::shared_ptr<protocol::Server> create_server(asio::io_context& io, protocol::ServerSettings s) const override {
    return std::make_shared<Server>(io, std::move(s));
  }
  std::shared_ptr<protocol::Client> create_client(asio::io_context& io, transport::ChannelPtr main,
                                                  protocol::ClientSettings s) const override {
    Link link;
    if (const auto* o = dynamic_cast<const Link*>(s.options.get())) link = *o;
    auto c = std::make_shared<Client>(io, std::move(main), s.timeout_ms, link);
    c->start();
    return c;
  }
};

}  // namespace

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<MemlinkProtocol>(); }

}  // namespace sekimori::memlink
