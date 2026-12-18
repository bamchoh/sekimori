// DL/T 645-2007, the communication protocol of Chinese multi-function electricity meters, on a serial
// line (RS-485), or TCP / UDP through a serial gateway, built on the protocol SDK. The server
// plays a meter.
//
// Frame: [FE FE FE FE] 68h A0..A5 68h C L DATA CS 16h
//   A0..A5  the meter's address, 12 BCD digits, the low byte first; AAh in a byte matches any,
//           99 99 99 99 99 99 is a broadcast (no answer)
//   C       control code: 11h read data, 12h read follow-up data, 13h read address, 14h write data,
//           08h broadcast time, 15h write address, 16h freeze, 17h change the baud rate, 18h change
//           a password, 19h / 1Ah / 1Bh clear (maximum demand, meter, events). The answer sets
//           bit 7 (91h ...); an error answer sets bits 7 and 6 (D1h ...) and carries one error byte
//           (bit 0 other, 1 no data requested, 2 password / not allowed, 3 baud rate, 4 too many
//           year zones, 5 too many day periods, 6 too many tariffs)
//   L       the data's length; every data byte is sent plus 33h
//   CS      the sum of the bytes from the first 68h through the data, its low byte
// Data identifiers (DI) are 4 bytes, DI0 (the low byte) first, written as 8 hex digits DI3..DI0
// ("00010000" forward active energy). A value is BCD, the low byte first, in the item's format
// ("XXXXXX.XX": 8 digits, 2 decimals; "-XX.XXXX": the top bit of the high byte is the sign).
// Read (11h): DI -> DI and the value. Write (14h): DI, the password (PA P0 P1 P2), the operator
// code (C0..C3) and the value.
#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>

#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::dlt645 {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 10001;  // a serial gateway
constexpr std::uint8_t kStart = 0x68, kEnd = 0x16, kWake = 0xFE, kAdd = 0x33;
constexpr std::size_t kMaxData = 200;

namespace err {
constexpr std::uint8_t other = 0x01, no_data = 0x02, password = 0x04, baud = 0x08;
}

struct Command {
  const char* name;
  std::uint8_t code;
};
const Command kCommands[] = {{"broadcast_time", 0x08}, {"read", 0x11},          {"read_follow", 0x12},
                             {"read_address", 0x13},   {"write", 0x14},         {"write_address", 0x15},
                             {"freeze", 0x16},         {"change_baud", 0x17},   {"change_password", 0x18},
                             {"clear_demand", 0x19},   {"clear_meter", 0x1A},   {"clear_events", 0x1B}};

std::string hex_text(std::uint64_t v, int chars) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%0*llX", chars, static_cast<unsigned long long>(v));
  return buf;
}

std::string command_text(std::uint32_t code) {
  for (const auto& c : kCommands) {
    if (c.code == code) return c.name;
  }
  return hex_text(code, 2);
}

std::string error_text(std::uint32_t e) {
  std::string out;
  auto add = [&](std::string s) { out += (out.empty() ? "" : ", ") + s; };
  if (e & 0x40) add(tr("too many tariffs"));
  if (e & 0x20) add(tr("too many day periods"));
  if (e & 0x10) add(tr("too many year zones"));
  if (e & 0x08) add(tr("the baud rate cannot change"));
  if (e & 0x04) add(tr("wrong password or not allowed"));
  if (e & 0x02) add(tr("no such data"));
  if (e & 0x01) add(tr("other error"));
  return tr("error {0}: {1}", hex_text(e, 2), out.empty() ? tr("other error") : out);
}

std::uint8_t sum_of(const Bytes& b, std::size_t from, std::size_t to) {
  unsigned s = 0;
  for (std::size_t i = from; i < to; ++i) s += b[i];
  return static_cast<std::uint8_t>(s & 0xFF);
}

// ---------------------------------------------------------------------------------------------
// Formats and values

struct Format {
  int digits = 8;
  int decimals = 2;
  bool is_signed = false;
  std::size_t bytes() const { return static_cast<std::size_t>(digits / 2); }
  std::string text() const {
    std::string s = is_signed ? "-" : "";
    for (int i = 0; i < digits; ++i) {
      if (i == digits - decimals && decimals > 0) s += '.';
      s += 'X';
    }
    return s;
  }
};

std::optional<Format> parse_format(const std::string& t) {
  Format f;
  f.digits = 0;
  f.decimals = 0;
  std::size_t i = 0;
  if (!t.empty() && t[0] == '-') f.is_signed = true, i = 1;
  bool dot = false;
  for (; i < t.size(); ++i) {
    if (t[i] == 'X' || t[i] == 'x') {
      ++f.digits;
      if (dot) ++f.decimals;
    } else if (t[i] == '.' && !dot) {
      dot = true;
    } else {
      return std::nullopt;
    }
  }
  if (f.digits < 2 || f.digits > 16 || f.digits % 2 != 0 || (dot && f.decimals == 0)) return std::nullopt;
  return f;
}

Bytes encode_value(double v, const Format& f) {
  const bool neg = v < 0;
  long double scaled = std::fabs(static_cast<long double>(v)) * std::pow(10.0L, f.decimals);
  auto n = static_cast<unsigned long long>(std::llround(static_cast<double>(scaled)));
  Bytes out;
  for (std::size_t i = 0; i < f.bytes(); ++i) {
    const auto lo = static_cast<std::uint8_t>(n % 10);
    n /= 10;
    const auto hi = static_cast<std::uint8_t>(n % 10);
    n /= 10;
    out.push_back(static_cast<std::uint8_t>(hi << 4 | lo));
  }
  if (f.is_signed) {
    out.back() &= 0x7F;
    if (neg) out.back() |= 0x80;
  }
  return out;
}

std::optional<double> decode_value(const Bytes& b, std::size_t at, const Format& f) {
  bool neg = false;
  unsigned long long n = 0;
  for (std::size_t i = f.bytes(); i-- > 0;) {
    std::uint8_t x = b[at + i];
    if (f.is_signed && i == f.bytes() - 1) {
      neg = (x & 0x80) != 0;
      x &= 0x7F;
    }
    if ((x >> 4) > 9 || (x & 0xF) > 9) return std::nullopt;
    n = n * 100 + (x >> 4) * 10u + (x & 0xF);
  }
  double v = static_cast<double>(n) / std::pow(10.0, f.decimals);
  return neg ? -v : v;
}

struct Item {
  std::uint32_t di;
  Format format;
  double value;
};

// A meter's usual items, served unless the server file replaces them.
std::vector<Item> default_items() {
  auto f = [](const char* t) { return *parse_format(t); };
  return {
      {0x00010000, f("XXXXXX.XX"), 12345.67},  // forward active energy, total (kWh)
      {0x00020000, f("XXXXXX.XX"), 0},         // reverse active energy, total (kWh)
      {0x02010100, f("XXX.X"), 220.1},         // voltage, phase A (V)
      {0x02010200, f("XXX.X"), 220.3},         // voltage, phase B
      {0x02010300, f("XXX.X"), 219.8},         // voltage, phase C
      {0x02020100, f("-XXX.XXX"), 5.123},      // current, phase A (A)
      {0x02020200, f("-XXX.XXX"), 5.087},      // current, phase B
      {0x02020300, f("-XXX.XXX"), 5.201},      // current, phase C
      {0x02030000, f("-XX.XXXX"), 3.3765},     // active power, total (kW)
      {0x02060000, f("-X.XXX"), 0.985},        // power factor, total
      {0x02800002, f("XX.XX"), 50.00},         // grid frequency (Hz)
  };
}

std::optional<std::uint32_t> parse_di(const std::string& t) {
  if (t.size() != 8) return std::nullopt;
  std::uint32_t v = 0;
  for (char c : t) {
    if (!std::isxdigit(static_cast<unsigned char>(c))) return std::nullopt;
    v = v * 16 + static_cast<std::uint32_t>(std::isdigit(static_cast<unsigned char>(c)) ? c - '0' : std::toupper(c) - 'A' + 10);
  }
  return v;
}

// 12 digits (most significant first) -> 6 bytes, the low byte first; 'A' pairs are AAh.
std::optional<Bytes> parse_address(const std::string& t) {
  if (t.size() != 12) return std::nullopt;
  Bytes out(6);
  for (std::size_t i = 0; i < 6; ++i) {
    const char hi = static_cast<char>(std::toupper(static_cast<unsigned char>(t[2 * i])));
    const char lo = static_cast<char>(std::toupper(static_cast<unsigned char>(t[2 * i + 1])));
    std::uint8_t b = 0;
    if (hi == 'A' && lo == 'A') {
      b = 0xAA;
    } else if (std::isdigit(static_cast<unsigned char>(hi)) && std::isdigit(static_cast<unsigned char>(lo))) {
      b = static_cast<std::uint8_t>((hi - '0') << 4 | (lo - '0'));
    } else {
      return std::nullopt;
    }
    out[5 - i] = b;
  }
  return out;
}

std::string address_text(const Bytes& b, std::size_t at) {
  std::string s;
  for (std::size_t i = 6; i-- > 0;) s += hex_text(b[at + i], 2);
  return s;
}

Bytes build_frame(const Bytes& address, std::uint8_t control, const Bytes& data, int preamble) {
  Bytes out(static_cast<std::size_t>(preamble), kWake);
  const std::size_t start = out.size();
  out.push_back(kStart);
  out.insert(out.end(), address.begin(), address.end());
  out.push_back(kStart);
  out.push_back(control);
  out.push_back(static_cast<std::uint8_t>(data.size()));
  for (auto b : data) out.push_back(static_cast<std::uint8_t>(b + kAdd));
  out.push_back(sum_of(out, start, out.size()));
  out.push_back(kEnd);
  return out;
}

// Cuts [FE..] 68 .. 16: wake-up bytes and junk before a 68h are a frame of their own.
protocol::FrameCutter make_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    if (b.empty()) return protocol::Measured::need_more();
    if (b[0] != kStart) {
      std::size_t i = 1;
      while (i < b.size() && b[i] != kStart) ++i;
      return protocol::Measured::frame(i);
    }
    if (b.size() < 10) return protocol::Measured::need_more();
    if (b[7] != kStart) return protocol::Measured::frame(1);  // not a frame: skip this 68h
    return protocol::Measured::frame(12u + b[9]);
  });
}

// A frame (from 68h): its checks, or why not.
std::string check_frame(const Bytes& f) {
  if (f.size() < 12 || f[0] != kStart || f[7] != kStart || f.size() != 12u + f[9]) return tr("not a {0} frame", "DL/T 645");
  if (f.back() != kEnd) return tr("the frame does not end with 16h");
  if (sum_of(f, 0, f.size() - 2) != f[f.size() - 2]) return tr("the checksum does not match");
  return {};
}

Bytes data_of(const Bytes& f) {
  Bytes d;
  for (std::size_t i = 10; i < 10u + f[9]; ++i) d.push_back(static_cast<std::uint8_t>(f[i] - kAdd));
  return d;
}

std::uint32_t get_di(const Bytes& d) {
  return static_cast<std::uint32_t>(d[0] | d[1] << 8 | d[2] << 16 | static_cast<std::uint32_t>(d[3]) << 24);
}
void put_di(Bytes& d, std::uint32_t di) {
  for (int i = 0; i < 4; ++i) d.push_back(static_cast<std::uint8_t>(di >> (8 * i)));
}

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  Bytes address = *parse_address("000000000001");
  std::optional<Bytes> password;  // PA P0 P1 P2; unset: any
  int preamble = 0;
  std::vector<Item> items = default_items();
};

struct SessionState {
  protocol::FrameCutter cutter = make_cutter();
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) cfg_ = *o;
    address_ = cfg_.address;
    auto& m = memory();
    std::lock_guard lock(m.mutex());
    for (std::size_t i = 0; i < cfg_.items.size(); ++i) {
      if (m.is_zero(i, 0)) m.set_real(i, 0, cfg_.items[i].value);
    }
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    for (auto& f : frames(s, s->cutter, data)) on_frame(s, f);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& f) {
    if (f[0] != kStart) {
      if (std::any_of(f.begin(), f.end(), [](std::uint8_t b) { return b != kWake; }))
        info(s, tr("{0} bytes that are not a {1} frame; discarded", f.size(), "DL/T 645"));
      return;
    }
    if (auto why = check_frame(f); !why.empty()) {
      info(s, tr("{0}; no response", why));
      return;
    }
    const std::uint8_t control = f[8];
    if (control & 0x80) {
      info(s, tr("an answer, not a request; no response"));
      return;
    }
    bool broadcast = true, ours = true;
    for (int i = 0; i < 6; ++i) {
      if (f[1 + i] != 0x99) broadcast = false;
      if (f[1 + i] != 0xAA && f[1 + i] != address_[static_cast<std::size_t>(i)]) ours = false;
    }
    const Bytes d = data_of(f);
    const std::uint8_t code = control & 0x1F;
    if (broadcast || code == 0x08) {
      info(s, tr("a broadcast; no response"));
      return;
    }
    if (!ours) {
      info(s, tr("address {0} is not ours, no response", address_text(f, 1)));
      return;
    }
    FaultRequest fr;
    fr.function = code;
    std::uint8_t error = 0;
    Bytes out_data;
    process(code, d, error, out_data, fr);
    auto rule = select_fault(s, fr);
    std::uint8_t out_control = static_cast<std::uint8_t>(code | 0x80);
    Bytes address = address_;
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) { error = static_cast<std::uint8_t>(c == 0 ? err::other : c); };
    faults.wrong_unit = [&] { address[0] = static_cast<std::uint8_t>(address[0] == 0x99 ? 0 : address[0] + 1); };
    faults.wrong_function = [&] { out_control = static_cast<std::uint8_t>((out_control & 0xE0) | ((code + 1) & 0x1F)); };
    faults.bad_checksum = [](Bytes& out) { out[out.size() - 2] = static_cast<std::uint8_t>(out[out.size() - 2] ^ 0x01); };
    faults.edit(rule);
    if (error != 0) {
      out_control = static_cast<std::uint8_t>(out_control | 0x40);
      out_data = Bytes{error};
    }
    Bytes out = build_frame(address, out_control, out_data, cfg_.preamble);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  void process(std::uint8_t code, const Bytes& d, std::uint8_t& error, Bytes& out, FaultRequest& fr) {
    auto& m = memory();
    std::lock_guard lock(m.mutex());
    auto item_of = [&](std::uint32_t di) -> std::optional<std::size_t> {
      for (std::size_t i = 0; i < cfg_.items.size(); ++i) {
        if (cfg_.items[i].di == di) return i;
      }
      return std::nullopt;
    };
    switch (code) {
      case 0x11: {
        if (d.size() < 4) {
          error = err::other;
          return;
        }
        const std::uint32_t di = get_di(d);
        fr.area = hex_text(di, 8);
        fr.address = 0;
        auto i = item_of(di);
        if (!i) {
          error = err::no_data;
          return;
        }
        put_di(out, di);
        Bytes v = encode_value(m.get_real(*i, 0), cfg_.items[*i].format);
        out.insert(out.end(), v.begin(), v.end());
        return;
      }
      case 0x12:
        error = err::no_data;
        return;
      case 0x13:
        if (!d.empty()) {
          error = err::other;
          return;
        }
        out = address_;
        return;
      case 0x14: {
        if (d.size() < 12) {
          error = err::other;
          return;
        }
        const std::uint32_t di = get_di(d);
        fr.area = hex_text(di, 8);
        fr.address = 0;
        if (cfg_.password && !std::equal(cfg_.password->begin(), cfg_.password->end(), d.begin() + 4)) {
          error = err::password;
          return;
        }
        auto i = item_of(di);
        if (!i) {
          error = err::no_data;
          return;
        }
        const Format& f = cfg_.items[*i].format;
        if (d.size() != 12 + f.bytes()) {
          error = err::other;
          return;
        }
        auto v = decode_value(d, 12, f);
        if (!v) {
          error = err::other;
          return;
        }
        m.set_real(*i, 0, *v);
        return;
      }
      case 0x15:
        if (d.size() != 6) {
          error = err::other;
          return;
        }
        address_ = d;
        return;
      case 0x17:
        if (d.size() != 1) {
          error = err::baud;
          return;
        }
        out = d;
        return;
      case 0x18:
        if (d.size() != 12) {
          error = err::other;
          return;
        }
        if (cfg_.password && !std::equal(cfg_.password->begin(), cfg_.password->end(), d.begin() + 4)) {
          error = err::password;
          return;
        }
        out.assign(d.begin() + 8, d.end());
        if (cfg_.password) cfg_.password = out;
        return;
      case 0x16:
      case 0x19:
      case 0x1A:
      case 0x1B:
        return;
      default:
        error = err::other;
        return;
    }
  }

  ServerConfig cfg_;
  Bytes address_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  Bytes address = *parse_address("AAAAAAAAAAAA");
  Bytes password{0, 0, 0, 0};  // PA P0 P1 P2
  Bytes operator_code{0, 0, 0, 0};
  int preamble = 4;
};

struct Step : protocol::Request {
  std::uint8_t control = 0x11;
  Bytes data;
  std::optional<std::uint32_t> di;  // a read or write: the answer's DI must match
  std::optional<Format> format;     // a read: how to show the value
  bool address = false;             // read address: show it
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(std::move(cfg)), cutter_(make_cutter()) {}

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "DL/T 645");
      return std::nullopt;
    }
    Bytes data = step->data;
    if (step->control == 0x14 && data.size() >= 12) {  // the password and the operator code
      std::copy(cfg_.password.begin(), cfg_.password.end(), data.begin() + 4);
      std::copy(cfg_.operator_code.begin(), cfg_.operator_code.end(), data.begin() + 8);
    }
    return build_frame(cfg_.address, step->control, data, cfg_.preamble);
  }

  void on_data(const Bytes& data) override {
    std::vector<Bytes> frames;
    std::string error;
    bool ok = true;
    if (channel_->is_datagram()) {
      std::size_t i = 0;
      while (i < data.size() && data[i] == kWake) ++i;
      frames.emplace_back(data.begin() + static_cast<std::ptrdiff_t>(i), data.end());
    } else {
      ok = cutter_.feed(data, frames, error);
    }
    for (auto& f : frames) on_frame(f);
    if (ok || !waiting()) return;
    protocol::Result r;
    r.message = error;
    complete(std::move(r));
  }

 private:
  void on_frame(const Bytes& f) {
    if (f.empty() || f[0] != kStart) return;  // wake-up bytes
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;
    r.response = f;
    read(step, f, r);
    complete(std::move(r));
  }

  void read(const Step& step, const Bytes& f, protocol::Result& r) {
    if (auto why = check_frame(f); !why.empty()) {
      r.message = why;
      return;
    }
    for (int i = 0; i < 6; ++i) {
      const auto want = cfg_.address[static_cast<std::size_t>(i)];
      if (want != 0xAA && f[1 + i] != want && step.control != 0x15) {
        r.message = tr("the answer is from address {0}", address_text(f, 1));
        return;
      }
    }
    const std::uint8_t control = f[8];
    if ((control & 0x1F) != (step.control & 0x1F) || (control & 0x80) == 0) {
      r.message = tr("the answer's control code is {0}, expected {1}", hex_text(control, 2), hex_text(step.control | 0x80, 2));
      return;
    }
    const Bytes d = data_of(f);
    if (control & 0x40) {
      const std::uint8_t e = d.empty() ? 0 : d[0];
      r.status = protocol::Status::Exception;
      r.exc_code = e;
      r.message = error_text(e);
      return;
    }
    if (step.address) {
      if (d.size() != 6) {
        r.message = tr("not a {0} answer", "DL/T 645");
        return;
      }
      r.status = protocol::Status::Ok;
      r.message = address_text(d, 0);
      for (auto b : d) r.values.push_back(b);
      return;
    }
    if (step.di && step.control == 0x11) {
      if (d.size() < 4 || get_di(d) != *step.di) {
        r.message = tr("the answer is for {0}, expected {1}", d.size() < 4 ? std::string("?") : hex_text(get_di(d), 8), hex_text(*step.di, 8));
        return;
      }
      if (step.format) {
        if (d.size() != 4 + step.format->bytes()) {
          r.message = tr("the value has {0} bytes, the format {1} takes {2}", d.size() - 4, step.format->text(), step.format->bytes());
          return;
        }
        auto v = decode_value(d, 4, *step.format);
        if (!v) {
          r.message = tr("the value is not BCD");
          return;
        }
        r.status = protocol::Status::Ok;
        r.values.push_back(*v);
        return;
      }
      r.status = protocol::Status::Ok;
      for (std::size_t i = 4; i < d.size(); ++i) r.values.push_back(d[i]);
      return;
    }
    r.status = protocol::Status::Ok;
    for (auto b : d) r.values.push_back(b);
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_;
};

// ---------------------------------------------------------------------------------------------
// The protocol

Bytes four_bytes(const YAML::Node& n, const std::string& what) {
  const std::string t = text(n, what);
  auto v = t.size() == 8 ? parse_di(t) : std::nullopt;
  if (!v) fail(n, "{0} is 8 hex digits (\"00123456\")", what);
  // written high first: "02123456" = PA 02, P2 12, P1 34, P0 56 -> PA P0 P1 P2
  return Bytes{static_cast<std::uint8_t>(*v >> 24), static_cast<std::uint8_t>(*v), static_cast<std::uint8_t>(*v >> 8),
               static_cast<std::uint8_t>(*v >> 16)};
}

Bytes address_of(const YAML::Node& n) {
  auto a = parse_address(text(n, "address"));
  if (!a) fail(n, "address is 12 digits, AA for any byte (\"000000000001\", \"AAAAAAAAAAAA\")");
  return *a;
}

Format format_of(const YAML::Node& n) {
  auto f = parse_format(text(n, "format"));
  if (!f) fail(n, "format is like XXXXXX.XX or -XX.XXXX (an even number of digits, 2..16)");
  return *f;
}

std::uint32_t di_of(const YAML::Node& n, const std::string& what) {
  auto di = parse_di(text(n, what));
  if (!di) fail(n, "a data identifier is 8 hex digits, DI3 first (\"00010000\")");
  return *di;
}

class Dlt645Protocol : public protocol::Protocol {
 public:
  std::string name() const override { return "dlt645"; }
  std::string title() const override { return "DL/T 645-2007"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"serial", "tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"address", "password", "operator", "preamble"}; }
  std::vector<std::string> server_keys() const override { return {"address", "password", "preamble", "items"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::text_field("address", tr("Meter address"), "AAAAAAAAAAAA"),
      protocol::text_field("password", tr("Password"), "00000000"),
      protocol::text_field("operator", tr("Operator code"), "00000000"),
      protocol::number_field("preamble", tr("Preamble bytes"), 0, 4, "4")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::text_field("address", tr("Meter address"), "000000000001"),
      protocol::text_field("password", tr("Password"), tr("any")),
      protocol::number_field("preamble", tr("Preamble bytes"), 0, 4, "0")};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["address"]) o->address = address_of(root["address"]);
    if (root["password"]) o->password = four_bytes(root["password"], "password");
    if (root["operator"]) {
      Bytes b = four_bytes(root["operator"], "operator");
      // the operator code goes C0 C1 C2 C3: low first
      o->operator_code = Bytes{b[1], b[2], b[3], b[0]};
    }
    if (root["preamble"]) o->preamble = static_cast<int>(integer_in(root["preamble"], "preamble", 0, 4));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (!node || !node.IsMap()) return o;
    if (node["address"]) {
      o->address = address_of(node["address"]);
      if (std::find(o->address.begin(), o->address.end(), 0xAA) != o->address.end())
        fail(node["address"], "a meter's address has no AA");
    }
    if (node["password"]) o->password = four_bytes(node["password"], "password");
    if (node["preamble"]) o->preamble = static_cast<int>(integer_in(node["preamble"], "preamble", 0, 4));
    if (const auto& items = node["items"]) {
      if (!items.IsMap()) fail(items, "items is a map of data identifiers and formats ({ \"00010000\": XXXXXX.XX })");
      for (const auto& kv : items) {
        const std::uint32_t di = di_of(kv.first, "item");
        Item it{di, format_of(kv.second), 0};
        auto at = std::find_if(o->items.begin(), o->items.end(), [&](const Item& x) { return x.di == di; });
        if (at != o->items.end()) *at = it;
        else o->items.push_back(it);
      }
    }
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "00010000") return tr("Forward active energy, total");
    if (n == "00020000") return tr("Reverse active energy, total");
    if (n == "02010100") return tr("Voltage, phase A");
    if (n == "02010200") return tr("Voltage, phase B");
    if (n == "02010300") return tr("Voltage, phase C");
    if (n == "02020100") return tr("Current, phase A");
    if (n == "02020200") return tr("Current, phase B");
    if (n == "02020300") return tr("Current, phase C");
    if (n == "02030000") return tr("Active power, total");
    if (n == "02060000") return tr("Power factor, total");
    if (n == "02800002") return tr("Grid frequency");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "broadcast_time") return tr("Broadcast time sync");
    if (n == "read") return tr("Read data");
    if (n == "read_follow") return tr("Read follow-up data");
    if (n == "read_address") return tr("Read the address");
    if (n == "write") return tr("Write data");
    if (n == "write_address") return tr("Write the address");
    if (n == "freeze") return tr("Freeze");
    if (n == "change_baud") return tr("Change the baud rate");
    if (n == "change_password") return tr("Change the password");
    if (n == "clear_demand") return tr("Clear maximum demand");
    if (n == "clear_meter") return tr("Clear the meter");
    if (n == "clear_events") return tr("Clear events");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options& o) const override {
    const auto* c = dynamic_cast<const ServerConfig*>(&o);
    const std::vector<Item> items = c ? c->items : default_items();
    std::vector<protocol::AreaInfo> out;
    for (const auto& i : items) out.push_back({hex_text(i.di, 8), protocol::ValueType::LReal, 1});
    return out;
  }

  // { read: "00010000" } (a known item, or format: XXXXXX.XX; otherwise the value's bytes) |
  // { write: "04000401", value: 1.5, format: XX.XX } | { command: read_address | freeze | clear_meter
  // | clear_demand | clear_events } | { write_address: "000000000002" } |
  // { raw: "11 00 00 01 00" } (control code and data, before adding 33h; the answer's data as values)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    static const char* kKinds = "read, write, command, write_address, raw";
    if (!n.IsMap()) fail(n, "request must be a map: {0}", kKinds);
    check_keys(n, {"read", "write", "format", "value", "values", "command", "write_address", "raw"});
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      auto bytes = parse_hex(text(n["raw"], "raw"));
      if (!bytes || bytes->empty() || bytes->size() > kMaxData + 1) fail(n["raw"], "raw is the control code and data in hex (\"11 00 00 01 00\")");
      step->control = (*bytes)[0];
      step->data.assign(bytes->begin() + 1, bytes->end());
      return step;
    }
    if (n["command"]) {
      std::string c = text(n["command"], "command");
      if (c == "read_address") step->control = 0x13, step->address = true;
      else if (c == "freeze") step->control = 0x16, step->data = Bytes{0x99, 0x99, 0x99, 0x99};
      else if (c == "clear_demand") step->control = 0x19;
      else if (c == "clear_meter") step->control = 0x1A;
      else if (c == "clear_events") step->control = 0x1B;
      else fail(n["command"], "command is read_address, freeze, clear_demand, clear_meter or clear_events");
      return step;
    }
    if (n["write_address"]) {
      step->control = 0x15;
      step->data = address_of(n["write_address"]);
      return step;
    }
    const bool rd = static_cast<bool>(n["read"]);
    const char* what = rd ? "read" : "write";
    if (!n[what]) fail(n, "request must be a map: {0}", kKinds);
    const std::uint32_t di = di_of(n[what], what);
    step->di = di;
    std::optional<Format> format;
    if (n["format"]) format = format_of(n["format"]);
    else {
      for (const auto& i : default_items()) {
        if (i.di == di) format = i.format;
      }
    }
    if (rd) {
      step->control = 0x11;
      put_di(step->data, di);
      step->format = format;
      return step;
    }
    step->control = 0x14;
    // the client's password and operator code are filled in when sent
    put_di(step->data, di);
    step->data.resize(12, 0);
    YAML::Node vnode = n["values"] ? n["values"] : n["value"];
    if (!vnode) fail(n, "write needs value or values");
    if (n["values"]) {
      for (const auto& x : number_list(vnode)) {
        if (!x.is_number_integer() || x.get<long long>() < 0 || x.get<long long>() > 255) fail(vnode, "{0} must be {1}..{2}", "value", 0, 255);
        step->data.push_back(static_cast<std::uint8_t>(x.get<long long>()));
      }
    } else {
      if (!format) fail(n, "write needs format for {0} (XXXXXX.XX), or values as bytes", hex_text(di, 8));
      const auto v = number_list(vnode);
      if (v.size() != 1 || !v[0].is_number()) fail(vnode, "{0} must be a number", "value");
      const double x = v[0].get<double>();
      if (x < 0 && !format->is_signed) fail(vnode, "the format {0} has no sign", format->text());
      if (std::fabs(x) * std::pow(10.0, format->decimals) >= std::pow(10.0, format->digits - (format->is_signed ? 1 : 0)))
        fail(vnode, "{0} does not fit in {1}", x, format->text());
      Bytes b = encode_value(x, *format);
      step->data.insert(step->data.end(), b.begin(), b.end());
    }
    return step;
  }

  std::optional<std::uint32_t> parse_function(const std::string& t) const override {
    for (const auto& c : kCommands) {
      if (t == c.name) return c.code;
    }
    return std::nullopt;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (const auto& c : kCommands) out.push_back(c.name);
    return out;
  }
  std::string function_name(std::uint32_t code) const override { return command_text(code); }
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongUnit, FaultAction::WrongFunction, FaultAction::BadChecksum});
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<Dlt645Protocol>(); }

}  // namespace sekimori::dlt645
