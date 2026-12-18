// Mitsubishi MC protocol, A-compatible 1E frame, over TCP or UDP (AJ71E71, QJ71E71, FX3U-ENET),
// built on the protocol SDK. The memory is SLMP's (slmp/slmp.hpp): the requests are turned into
// SLMP bodies and answered by slmp::process.
//
// Binary code (numbers little-endian):
//   request:  subheader(1) PC(1, FF) timer(2) [head device: number(4) code(2)] [points(1) 00] data
//   answer:   subheader | 80, completion code(1) (00 normal; 5B: an abnormal code(1) follows), data
// ASCII code: every byte is 2 hex characters, high digit first, except that a device is its code
// (4 characters) then its number (8), and bit data is a character a point ("0" / "1", one "0"
// added to an odd count). Binary bit data is 4 bits a point, the first point in the high bits.
// Device codes are the name's characters: D = 4420, R = 5220, TN = 544E, X = 5820, ...
//
// Subheaders: 00 / 01 batch read (bits / words), 02 / 03 batch write, 04 / 05 test (random write:
// points(1) 00, then device and value(1 for bits, 2 for words) for each), 13 remote RUN, 14
// remote STOP, 15 PC model (one byte), 16 loopback (a count(1) and that many bytes; in ASCII
// code that many characters). Points 00 = 256.
#include "protocol.hpp"

#include <cstdio>

#include "byte_order.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "slmp/request.hpp"
#include "slmp/slmp.hpp"
#include "yaml_util.hpp"

namespace sekimori::mc_1e {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 5000;
constexpr std::uint8_t kModelCode = 0xF3;  // FX3U / FX3UC (not checked against the manual)

namespace sub {
constexpr std::uint8_t read_bits = 0x00;
constexpr std::uint8_t read_words = 0x01;
constexpr std::uint8_t write_bits = 0x02;
constexpr std::uint8_t write_words = 0x03;
constexpr std::uint8_t test_bits = 0x04;
constexpr std::uint8_t test_words = 0x05;
constexpr std::uint8_t remote_run = 0x13;
constexpr std::uint8_t remote_stop = 0x14;
constexpr std::uint8_t read_type = 0x15;
constexpr std::uint8_t loopback = 0x16;
}  // namespace sub

struct Command {
  const char* name;
  std::uint8_t code;
};
const Command kCommands[] = {{"batch_read_bits", sub::read_bits},   {"batch_read_words", sub::read_words},
                             {"batch_write_bits", sub::write_bits}, {"batch_write_words", sub::write_words},
                             {"test_bits", sub::test_bits},         {"test_words", sub::test_words},
                             {"remote_run", sub::remote_run},       {"remote_stop", sub::remote_stop},
                             {"read_type", sub::read_type},         {"loopback", sub::loopback}};

std::optional<std::uint8_t> command_code(const std::string& t) {
  for (const auto& c : kCommands) {
    if (t == c.name) return c.code;
  }
  if (t.rfind("0x", 0) == 0 && t.size() > 2 && t.size() <= 4 && t.find_first_not_of("0123456789abcdefABCDEF", 2) == std::string::npos) {
    return static_cast<std::uint8_t>(std::stoul(t.substr(2), nullptr, 16));
  }
  return std::nullopt;
}
std::string command_text(std::uint32_t code) {
  for (const auto& c : kCommands) {
    if (c.code == code) return c.name;
  }
  char buf[8];
  std::snprintf(buf, sizeof buf, "0x%02X", code & 0xFF);
  return buf;
}

// Completion codes the server gives (not checked against the manual).
namespace done {
constexpr std::uint8_t ok = 0x00;
constexpr std::uint8_t command = 0x50;  // the subheader is not a command
constexpr std::uint8_t ascii = 0x54;    // not hex text
constexpr std::uint8_t device = 0x56;   // the device or its number
constexpr std::uint8_t points = 0x57;   // the points or the data length
}  // namespace done

std::string completion_text(std::uint32_t c) {
  switch (c) {
    case done::command: return tr("completion code 50: not a command");
    case done::ascii: return tr("completion code 54: not ASCII hex");
    case done::device: return tr("completion code 56: the device is wrong");
    case done::points: return tr("completion code 57: the points or the data do not fit");
    default: {
      char buf[8];
      std::snprintf(buf, sizeof buf, "%02X", c & 0xFF);
      return tr("completion code {0}", buf);
    }
  }
}

// The 1E names, their SLMP devices.
const char* const kDevices[] = {"X", "Y", "M", "L", "S", "B", "F", "D", "W", "R", "TN", "TS", "CN", "CS"};

std::uint16_t device_code(const std::string& name) {
  return static_cast<std::uint16_t>((static_cast<unsigned char>(name[0]) << 8) | (name.size() > 1 ? static_cast<unsigned char>(name[1]) : 0x20));
}

std::optional<std::size_t> slmp_device(std::uint16_t code) {
  for (const char* n : kDevices) {
    if (device_code(n) != code) continue;
    for (std::size_t i = 0; i < slmp::devices().size(); ++i) {
      if (std::string(slmp::devices()[i].name) == n) return i;
    }
  }
  return std::nullopt;
}

std::optional<std::uint16_t> code_of(std::size_t slmp_index) {
  std::string name = slmp::devices()[slmp_index].name;
  for (const char* n : kDevices) {
    if (name == n) return device_code(n);
  }
  return std::nullopt;
}

int hex_digit(std::uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// Reads fields in binary or ASCII code.
struct Reader {
  const Bytes& b;
  bool ascii;
  std::size_t at = 0;
  bool bad = false;   // not hex text
  bool short_ = false;

  std::uint32_t hex(std::size_t chars) {
    if (at + chars > b.size()) {
      short_ = true;
      return 0;
    }
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < chars; ++i) {
      int d = hex_digit(b[at + i]);
      if (d < 0) bad = true;
      v = v * 16 + static_cast<std::uint32_t>(d < 0 ? 0 : d);
    }
    at += chars;
    return v;
  }
  std::uint32_t le(std::size_t n) {
    if (at + n > b.size()) {
      short_ = true;
      return 0;
    }
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < n; ++i) v |= static_cast<std::uint32_t>(b[at + i]) << (8 * i);
    at += n;
    return v;
  }
  std::uint32_t u8() { return ascii ? hex(2) : le(1); }
  std::uint32_t u16() { return ascii ? hex(4) : le(2); }
  // number, code
  std::pair<std::uint32_t, std::uint16_t> device() {
    if (ascii) {
      auto code = static_cast<std::uint16_t>(hex(4));
      return {hex(8), code};
    }
    std::uint32_t n = le(4);
    return {n, static_cast<std::uint16_t>(le(2))};
  }
  // n points of bit data, as SLMP's 4 bits a point
  Bytes bits(std::uint32_t n) {
    Bytes out;
    if (!ascii) {
      std::size_t k = (n + 1) / 2;
      if (at + k > b.size()) {
        short_ = true;
        return out;
      }
      out.assign(b.begin() + static_cast<long>(at), b.begin() + static_cast<long>(at + k));
      at += k;
      return out;
    }
    std::size_t k = (n + 1) / 2 * 2;
    if (at + k > b.size()) {
      short_ = true;
      return out;
    }
    for (std::size_t i = 0; i < n; i += 2) {
      int hi = hex_digit(b[at + i]), lo = hex_digit(b[at + i + 1]);
      if (hi < 0 || hi > 1 || lo < 0 || lo > 1) bad = true;
      out.push_back(static_cast<std::uint8_t>(((hi & 1) << 4) | (lo & 1)));
    }
    at += k;
    return out;
  }
  bool done() const { return at == b.size(); }
};

struct Writer {
  bool ascii;
  Bytes out{};
  void hex(std::uint32_t v, int chars) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%0*X", chars, v);
    out.insert(out.end(), buf, buf + chars);
  }
  void le(std::uint32_t v, int n) {
    for (int i = 0; i < n; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  }
  void u8(std::uint32_t v) { ascii ? hex(v & 0xFF, 2) : le(v, 1); }
  void u16(std::uint32_t v) { ascii ? hex(v & 0xFFFF, 4) : le(v, 2); }
  void device(std::uint32_t number, std::uint16_t code) {
    if (ascii) {
      hex(code, 4);
      hex(number, 8);
    } else {
      le(number, 4);
      le(code, 2);
    }
  }
  // SLMP bit data (4 bits a point) of n points
  void bits(const Bytes& d, std::uint32_t n) {
    if (!ascii) {
      out.insert(out.end(), d.begin(), d.end());
      return;
    }
    for (std::uint32_t i = 0; i < n; ++i) out.push_back(((i % 2 == 0 ? d[i / 2] >> 4 : d[i / 2]) & 1) ? '1' : '0');
    if (n % 2) out.push_back('0');
  }
  // SLMP word data (little-endian)
  void words(const Bytes& d) {
    for (std::size_t i = 0; i + 1 < d.size(); i += 2) u16(get_le16(d, i));
  }
};

// Bytes in the request at the start of b (binary code; ASCII is twice that, but a loopback): 0 when
// more must arrive. Unknown subheaders: what is there.
std::size_t request_length(const Bytes& b, bool ascii) {
  const std::size_t u = ascii ? 2 : 1;
  if (b.size() < 4 * u) return 0;
  Reader r{b, ascii};
  std::uint32_t s = r.u8();
  if (r.bad) return b.size();
  auto points_at = [&](std::size_t pos) -> std::optional<std::uint32_t> {
    if (b.size() < pos + u) return std::nullopt;
    Reader p{b, ascii, pos};
    std::uint32_t n = p.u8();
    return n == 0 ? 256 : n;
  };
  switch (s) {
    case sub::read_bits:
    case sub::read_words:
      return 12 * u;
    case sub::write_bits:
    case sub::write_words: {
      auto n = points_at(10 * u);
      if (!n) return 0;
      return 12 * u + (s == sub::write_bits ? (*n + 1) / 2 * u : *n * 2 * u);
    }
    case sub::test_bits:
    case sub::test_words: {
      auto n = points_at(4 * u);
      if (!n) return 0;
      return 6 * u + *n * (6 + (s == sub::test_bits ? 1 : 2)) * u;
    }
    case sub::remote_run:
    case sub::remote_stop:
    case sub::read_type:
      return 4 * u;
    case sub::loopback: {
      if (b.size() < 5 * u) return 0;
      Reader p{b, ascii, 4 * u};
      std::uint32_t n = p.u8();
      return 5 * u + n;
    }
    default:
      return b.size();
  }
}

bool is_ascii(const Bytes& b) { return !b.empty() && b[0] >= '0'; }

protocol::FrameCutter make_request_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    std::size_t n = request_length(b, is_ascii(b));
    if (n == 0) return protocol::Measured::need_more();
    return protocol::Measured::frame(n);
  });
}

// ---------------------------------------------------------------------------------------------
// Server

struct SessionState {
  protocol::FrameCutter cutter = make_request_cutter();
};

struct Parsed {
  std::uint8_t sub = 0;
  std::uint8_t done = done::ok;
  Bytes body;  // SLMP body
  FaultRequest fault;
  std::uint32_t points = 0;
  Bytes loop;  // loopback data
};

Parsed parse_request_frame(const Bytes& frame, bool ascii) {
  Parsed p;
  Reader r{frame, ascii};
  p.sub = static_cast<std::uint8_t>(r.u8());
  r.u8();   // PC
  r.u16();  // timer
  p.fault.function = p.sub;
  p.fault.unit = 0xFF;
  auto fail = [&](std::uint8_t c) {
    p.done = c;
    p.body.clear();
    return p;
  };
  auto spec = [&](Bytes& body, std::uint32_t number, std::uint16_t code) -> bool {
    auto dev = slmp_device(code);
    if (!dev || number > 0xFFFFFF) return false;
    slmp::Address a{*dev, number};
    Bytes d = slmp::encode_device(a);
    body.insert(body.end(), d.begin(), d.end());
    if (p.fault.area.empty()) {
      p.fault.area = slmp::devices()[*dev].name;
      p.fault.address = number;
    }
    return true;
  };
  switch (p.sub) {
    case sub::read_bits:
    case sub::read_words:
    case sub::write_bits:
    case sub::write_words: {
      const bool bits = p.sub == sub::read_bits || p.sub == sub::write_bits;
      const bool write = p.sub == sub::write_bits || p.sub == sub::write_words;
      auto [number, code] = r.device();
      std::uint32_t n = r.u8();
      r.u8();
      n = n == 0 ? 256 : n;
      p.points = n;
      p.fault.count = n;
      put_le16(p.body, write ? slmp::cmd::batch_write : slmp::cmd::batch_read);
      put_le16(p.body, bits ? 1 : 0);
      if (!spec(p.body, number, code)) return fail(done::device);
      put_le16(p.body, n);
      if (write) {
        if (bits) {
          Bytes d = r.bits(n);
          p.body.insert(p.body.end(), d.begin(), d.end());
        } else {
          for (std::uint32_t i = 0; i < n; ++i) put_le16(p.body, r.u16());
        }
      }
      break;
    }
    case sub::test_bits:
    case sub::test_words: {
      const bool bits = p.sub == sub::test_bits;
      std::uint32_t n = r.u8();
      r.u8();
      n = n == 0 ? 256 : n;
      p.fault.count = n;
      put_le16(p.body, slmp::cmd::random_write);
      put_le16(p.body, bits ? 1 : 0);
      p.body.push_back(static_cast<std::uint8_t>(n));
      if (!bits) p.body.push_back(0);
      for (std::uint32_t i = 0; i < n; ++i) {
        auto [number, code] = r.device();
        if (!spec(p.body, number, code)) return fail(done::device);
        if (bits) p.body.push_back(static_cast<std::uint8_t>(r.u8()));
        else put_le16(p.body, r.u16());
      }
      break;
    }
    case sub::remote_run:
    case sub::remote_stop:
    case sub::read_type:
      break;
    case sub::loopback: {
      std::uint32_t n = r.u8();
      if (r.at + n > frame.size()) return fail(done::points);
      p.loop.assign(frame.begin() + static_cast<long>(r.at), frame.begin() + static_cast<long>(r.at + n));
      r.at += n;
      break;
    }
    default:
      return fail(done::command);
  }
  if (r.bad) return fail(done::ascii);
  if (r.short_ || !r.done()) return fail(done::points);
  return p;
}

std::uint8_t completion_of(std::uint16_t end) {
  switch (end) {
    case 0: return done::ok;
    case slmp::end::unsupported: return done::command;
    case slmp::end::device_range: return done::device;
    default: return done::points;
  }
}

class Server : public protocol::ServerBase<SessionState> {
 public:
  using ServerBase::ServerBase;

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    for (auto& f : frames(s, s->cutter, data)) on_frame(s, f);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& frame) {
    const bool ascii = is_ascii(frame);
    Parsed p = parse_request_frame(frame, ascii);
    Bytes data;
    if (p.done == done::ok && !p.body.empty()) p.done = completion_of(slmp::process(memory(), p.body, data));
    std::uint8_t sub_out = static_cast<std::uint8_t>(p.sub | 0x80);
    std::uint32_t code = p.done;
    auto rule = select_fault(s, p.fault);
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) { code = c & 0xFF; };
    faults.wrong_function = [&] { sub_out = static_cast<std::uint8_t>(sub_out ^ 0x01); };
    faults.edit(rule);
    Writer w{ascii};
    w.u8(sub_out);
    w.u8(code);
    if (code == 0x5B) w.u8(0x10);  // an abnormal code: PC number error
    if (code == 0) {
      switch (p.sub) {
        case sub::read_bits: w.bits(data, p.points); break;
        case sub::read_words: w.words(data); break;
        case sub::read_type: w.u8(kModelCode); break;
        case sub::loopback:
          w.u8(static_cast<std::uint32_t>(p.loop.size()));
          w.out.insert(w.out.end(), p.loop.begin(), p.loop.end());
          break;
        default: break;
      }
    }
    faults.finish(rule, w.out);
    reply(s, std::move(w.out), rule);
  }
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  bool ascii = false;
  std::uint8_t pc = 0xFF;
};

struct Step : protocol::Request {
  std::shared_ptr<slmp::Request> slmp;
  std::optional<std::uint8_t> remote;  // remote_run / remote_stop
  Bytes raw;                           // a whole request, as sent
};

// The 1E request for an SLMP body; nullopt with `error`.
struct Encoded {
  Bytes frame;
  std::uint8_t sub = 0;
  std::uint32_t points = 0;
};

std::optional<Encoded> encode_request(const Bytes& body, const ClientConfig& cfg, std::uint16_t timer, std::string& error) {
  Encoded e;
  if (body.size() < 4) {
    error = tr("this request cannot be sent in a 1E frame");
    return std::nullopt;
  }
  const std::uint16_t command = static_cast<std::uint16_t>(get_le16(body, 0));
  const std::uint16_t subc = static_cast<std::uint16_t>(get_le16(body, 2));
  Writer w{cfg.ascii};
  auto device_at = [&](std::size_t at) -> std::optional<std::pair<std::uint32_t, std::uint16_t>> {
    if (at + 4 > body.size()) return std::nullopt;
    std::uint32_t number = static_cast<std::uint32_t>(body[at] | (body[at + 1] << 8) | (body[at + 2] << 16));
    for (std::size_t i = 0; i < slmp::devices().size(); ++i) {
      if (slmp::devices()[i].code != body[at + 3]) continue;
      auto code = code_of(i);
      if (!code) {
        error = tr("{0} cannot be named in a 1E frame", slmp::format_address(slmp::Address{i, number}));
        return std::nullopt;
      }
      return std::make_pair(number, *code);
    }
    error = tr("this request cannot be sent in a 1E frame");
    return std::nullopt;
  };
  auto head = [&](std::uint8_t s) {
    e.sub = s;
    w.u8(s);
    w.u8(cfg.pc);
    w.u16(timer);
  };
  if ((command == slmp::cmd::batch_read || command == slmp::cmd::batch_write) && subc <= 1 && body.size() >= 10) {
    const bool bits = subc == 1;
    const bool write = command == slmp::cmd::batch_write;
    auto dev = device_at(4);
    if (!dev) return std::nullopt;
    std::uint32_t n = get_le16(body, 8);
    if (n == 0 || n > 256) {
      error = tr("a 1E frame takes 1..256 points, not {0}", n);
      return std::nullopt;
    }
    head(write ? (bits ? sub::write_bits : sub::write_words) : (bits ? sub::read_bits : sub::read_words));
    w.device(dev->first, dev->second);
    w.u8(n & 0xFF);
    w.u8(0);
    if (write) {
      Bytes d(body.begin() + 10, body.end());
      if (bits) w.bits(d, n);
      else w.words(d);
    }
    e.points = n;
  } else if (command == slmp::cmd::random_write && subc <= 1 && body.size() >= 5) {
    const bool bits = subc == 1;
    std::uint32_t n = body[4];
    std::size_t at = 5;
    if (!bits) {
      if (body.size() < 6 || body[5] != 0) {
        error = tr("a 1E frame has no double words");
        return std::nullopt;
      }
      at = 6;
    }
    head(bits ? sub::test_bits : sub::test_words);
    w.u8(n);
    w.u8(0);
    for (std::uint32_t i = 0; i < n; ++i) {
      auto dev = device_at(at);
      if (!dev) return std::nullopt;
      at += 4;
      w.device(dev->first, dev->second);
      if (bits) w.u8(body[at++]);
      else {
        w.u16(get_le16(body, at));
        at += 2;
      }
    }
  } else if (command == slmp::cmd::read_type_name) {
    head(sub::read_type);
  } else if (command == slmp::cmd::loopback && body.size() >= 6) {
    std::uint32_t n = get_le16(body, 4);
    if (n > 254) {
      error = tr("a 1E loopback takes 1..254 bytes");
      return std::nullopt;
    }
    head(sub::loopback);
    w.u8(n);
    w.out.insert(w.out.end(), body.begin() + 6, body.end());
  } else {
    error = tr("this request cannot be sent in a 1E frame");
    return std::nullopt;
  }
  e.frame = std::move(w.out);
  return e;
}

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg),
        cutter_([this](const Bytes& b) { return measure(b); }) {}

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a 1E request");
      return std::nullopt;
    }
    const std::uint16_t timer = static_cast<std::uint16_t>(std::clamp(timeout_ms_ / 250, 1, 0xFFFF));
    sent_ = {};
    if (!step->raw.empty()) {
      sent_.sub = step->raw[0];
      if (cfg_.ascii && step->raw.size() >= 2) sent_.sub = static_cast<std::uint8_t>(Reader{step->raw, true}.u8());
      sent_.raw = true;
      return step->raw;
    }
    if (step->remote) {
      Writer w{cfg_.ascii};
      w.u8(*step->remote);
      w.u8(cfg_.pc);
      w.u16(timer);
      sent_.sub = *step->remote;
      return w.out;
    }
    auto e = encode_request(step->slmp->body, cfg_, timer, error);
    if (!e) return std::nullopt;
    sent_.sub = e->sub;
    sent_.points = e->points;
    if (e->sub == sub::loopback) sent_.points = get_le16(step->slmp->body, 4);
    return e->frame;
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
  // The answer's length, from the request sent.
  protocol::Measured measure(const Bytes& b) {
    const std::size_t u = cfg_.ascii ? 2 : 1;
    if (b.size() < 2 * u) return protocol::Measured::need_more();
    Reader r{b, cfg_.ascii};
    r.u8();
    std::uint32_t code = r.u8();
    if (r.bad) return protocol::Measured::bad(tr("not a 1E answer"));
    if (code == 0x5B) return protocol::Measured::frame(3 * u);
    if (code != 0 || sent_.raw) return protocol::Measured::frame(code != 0 ? 2 * u : b.size());
    std::size_t data = 0;
    switch (sent_.sub) {
      case sub::read_bits: data = (sent_.points + 1) / 2 * u; break;
      case sub::read_words: data = sent_.points * 2 * u; break;
      case sub::read_type: data = u; break;
      case sub::loopback: data = u + sent_.points; break;
      default: break;
    }
    return protocol::Measured::frame(2 * u + data);
  }

  void on_frame(const Bytes& frame) {
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;
    r.response = frame;
    Reader rd{frame, cfg_.ascii};
    std::uint32_t s = rd.u8();
    std::uint32_t code = rd.u8();
    if (s != (sent_.sub | 0x80u)) {
      r.message = tr("the answer is for {0}, expected {1}", command_text(s & 0x7F), command_text(sent_.sub));
      complete(std::move(r));
      return;
    }
    if (code != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = code;
      r.message = completion_text(code);
      if (code == 0x5B) {
        char buf[8];
        std::snprintf(buf, sizeof buf, "%02X", rd.u8());
        r.message = tr("completion code 5B, abnormal code {0}", buf);
      }
      complete(std::move(r));
      return;
    }
    if (sent_.raw || !step.slmp) {
      r.status = protocol::Status::Ok;
      if (sent_.raw && rd.at < frame.size()) {
        Bytes rest(frame.begin() + static_cast<long>(rd.at), frame.end());
        r.message = cfg_.ascii ? std::string(rest.begin(), rest.end()) : to_hex(rest);
      }
      complete(std::move(r));
      return;
    }
    Bytes data;
    switch (sent_.sub) {
      case sub::read_bits: data = rd.bits(sent_.points); break;
      case sub::read_words:
        for (std::uint32_t i = 0; i < sent_.points; ++i) put_le16(data, rd.u16());
        break;
      case sub::read_type:
        r.message = command_text(rd.u8()).substr(2);
        break;
      case sub::loopback: {
        std::uint32_t n = rd.u8();
        if (rd.at + n <= frame.size()) {
          r.message = std::string(frame.begin() + static_cast<long>(rd.at), frame.begin() + static_cast<long>(rd.at + n));
          rd.at += n;
        }
        break;
      }
      default: break;
    }
    if (rd.bad || rd.short_ || !rd.done()) {
      r.message = tr("not a 1E answer");
      complete(std::move(r));
      return;
    }
    std::string error;
    if (sent_.sub == sub::read_bits || sent_.sub == sub::read_words) {
      if (!slmp::read_values(*step.slmp, data, r.values, error)) {
        r.message = error;
        r.values = nlohmann::json::array();
        complete(std::move(r));
        return;
      }
    }
    r.status = protocol::Status::Ok;
    complete(std::move(r));
  }

  struct Sent {
    std::uint8_t sub = 0;
    std::uint32_t points = 0;
    bool raw = false;
  };

  ClientConfig cfg_;
  Sent sent_;
  protocol::FrameCutter cutter_;
};

// ---------------------------------------------------------------------------------------------
// The protocol

class Mc1eProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "mc-1e"; }
  std::string title() const override { return "MC protocol 1E"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"code", "pc"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::choice_field("code", tr("Code"), {{"binary", "Binary"}, {"ascii", "ASCII"}}),
      protocol::number_field("pc", tr("PC"), 0, 255, "255")};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["code"]) {
      std::string c = text(root["code"], "code");
      if (c != "binary" && c != "ascii") fail(root["code"], "code must be binary or ascii");
      o->ascii = c == "ascii";
    }
    if (root["pc"]) o->pc = static_cast<std::uint8_t>(integer_in(root["pc"], "pc", 0, 255));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node&) const override { return std::make_shared<protocol::Options>(); }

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
    if (n == "batch_read_bits") return tr("Batch read (bits)");
    if (n == "batch_read_words") return tr("Batch read (words)");
    if (n == "batch_write_bits") return tr("Batch write (bits)");
    if (n == "batch_write_words") return tr("Batch write (words)");
    if (n == "test_bits") return tr("Test (random write, bits)");
    if (n == "test_words") return tr("Test (random write, words)");
    if (n == "remote_run") return tr("Remote RUN");
    if (n == "remote_stop") return tr("Remote STOP");
    if (n == "read_type") return tr("Read the CPU model");
    if (n == "loopback") return tr("Loopback test");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return slmp::memory_areas(); }

  // SLMP requests that 1E has ({ read: D100, count: 2 }, write, write_random, command:
  // read_type_name / loopback), { remote: run | stop }, or { raw: "..." } (the whole request:
  // hex bytes in binary code, the text in ASCII code).
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options& o) const override {
    auto step = std::make_shared<Step>();
    const auto* cfg = dynamic_cast<const ClientConfig*>(&o);
    if (n.IsMap() && n["remote"]) {
      if (n.size() != 1) fail(n, "remote is a request of its own: {0}", "{ remote: run }");
      std::string v = text(n["remote"], "remote");
      if (v != "run" && v != "stop") fail(n["remote"], "remote must be run or stop");
      step->remote = v == "run" ? sub::remote_run : sub::remote_stop;
      return step;
    }
    if (n.IsMap() && n["raw"]) {
      if (n.size() != 1) fail(n, "raw is a request of its own: {0}", "{ raw: \"01 FF 0A 00 64 00 00 00 20 44 01 00\" }");
      std::string t = text(n["raw"], "raw");
      if (cfg && cfg->ascii) {
        step->raw.assign(t.begin(), t.end());
      } else {
        auto b = parse_hex(t);
        if (!b || b->empty()) fail(n["raw"], "raw must be hex bytes: the whole request as sent");
        step->raw = *b;
      }
      if (step->raw.empty()) fail(n["raw"], "raw must be hex bytes: the whole request as sent");
      return step;
    }
    step->slmp = slmp::parse_request(n);
    return step;
  }

  std::optional<std::uint32_t> parse_function(const std::string& t) const override {
    auto c = command_code(t);
    if (!c) return std::nullopt;
    return *c;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (const auto& c : kCommands) out.push_back(c.name);
    return out;
  }
  std::string function_name(std::uint32_t code) const override { return command_text(code); }
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongFunction});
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<Mc1eProtocol>(); }

}  // namespace sekimori::mc_1e
