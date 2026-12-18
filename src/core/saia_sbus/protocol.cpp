// SAIA-Burgess S-Bus (Saia PCD), built on the protocol SDK. The server plays a PCD. Two framings:
//
// Ether-S-Bus (UDP or TCP, port 5050):
//   length(4, the whole frame) version(1: 0 or 1) protocol type(1: 0) sequence(2) attribute(1) ...
//   CRC(2)
// S-Bus data mode (serial, or TCP / UDP through a serial gateway):
//   B5h attribute(1) ... CRC(2), where after the B5h every B5h is sent as C5h 00h and every C5h as
//   C5h 01h (the CRC covers the frame before escaping, B5h included).
// Numbers are big-endian; the CRC is CRC-16/XMODEM (polynomial 1021h, initial 0) over every byte
// before it. The server tells the framings apart by the first byte (B5h, or the length's 00h).
//
// Attribute: 0 request, 1 response, 2 ACK / NAK. A request is station(1) command(1) data:
//   read counters / registers / timers (00h / 06h / 07h): count-1 (1) address(2)
//       -> response: count values, 4 bytes each (signed 32-bit)
//   read flags / inputs / outputs (02h / 03h / 05h): count-1 address(2)
//       -> response: (count + 7) / 8 bytes, the first element in bit 0 of the first byte
//   write counters / registers / timers (0Ah / 0Eh / 0Fh): byte count(1: 4 n + 1) address values
//   write flags / outputs (0Bh / 0Dh): byte count(1: bytes + 2) address count-1 (1) bits
//   read / write the real-time clock (04h / 0Ch): 8 BCD bytes: week, weekday, year, month, day,
//       hour, minute, second
//   read the PCD status (14h..1Bh): one character ('R' run, 'S' stop, 'H' halt)
//   read the S-Bus station number (1Dh): one byte
// A write is answered with an ACK (attribute 2, code 0000); a refusal with a NAK (code 0001 no
// reason, 0002 password, 0003 reduced protocol, 0004 PGU port in use). Station 255 is a
// broadcast: no response. The data mode frames are as in the S-Bus data mode of PCD serial ports.
#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>

#include "byte_order.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::saia_sbus {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 5050;
constexpr std::uint8_t FS = 0xB5, ESC = 0xC5;
constexpr std::uint8_t kRequest = 0, kResponse = 1, kAckNak = 2;
constexpr std::uint32_t kBroadcast = 255;
constexpr std::size_t kMaxFrame = 2048;
constexpr std::uint32_t kMaxValues = 32;  // registers, timers, counters a request
constexpr std::uint32_t kMaxBits = 128;   // flags, inputs, outputs a request

namespace cmd {
constexpr std::uint8_t rd_counter = 0x00, rd_flag = 0x02, rd_input = 0x03, rd_rtc = 0x04, rd_output = 0x05,
                       rd_register = 0x06, rd_timer = 0x07, wr_counter = 0x0A, wr_flag = 0x0B, wr_rtc = 0x0C,
                       wr_output = 0x0D, wr_register = 0x0E, wr_timer = 0x0F, rd_status_cpu0 = 0x14,
                       rd_status_own = 0x1B, rd_station = 0x1D;
}

struct Command {
  const char* name;
  std::uint8_t code;
};
const Command kCommands[] = {
    {"read_counters", cmd::rd_counter},   {"read_flags", cmd::rd_flag},          {"read_inputs", cmd::rd_input},
    {"read_clock", cmd::rd_rtc},          {"read_outputs", cmd::rd_output},      {"read_registers", cmd::rd_register},
    {"read_timers", cmd::rd_timer},       {"write_counters", cmd::wr_counter},   {"write_flags", cmd::wr_flag},
    {"write_clock", cmd::wr_rtc},         {"write_outputs", cmd::wr_output},     {"write_registers", cmd::wr_register},
    {"write_timers", cmd::wr_timer},      {"read_status", cmd::rd_status_own},   {"read_station", cmd::rd_station},
};

std::string hex2(std::uint32_t v) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "%02X", v & 0xFF);
  return buf;
}

std::string command_text(std::uint32_t code) {
  for (const auto& c : kCommands) {
    if (c.code == code) return c.name;
  }
  if (code >= cmd::rd_status_cpu0 && code <= cmd::rd_status_own) return "read_status";
  return hex2(code);
}

std::string nak_text(std::uint32_t code) {
  switch (code) {
    case 1: return tr("NAK: no reason given");
    case 2: return tr("NAK: a password is needed");
    case 3: return tr("NAK: the PGU port is in reduced protocol");
    case 4: return tr("NAK: the PGU port is in use");
    default: return tr("NAK code {0}", code);
  }
}

std::uint16_t crc16(const Bytes& b, std::size_t n) {
  std::uint16_t crc = 0;
  for (std::size_t i = 0; i < n; ++i) {
    crc = static_cast<std::uint16_t>(crc ^ (b[i] << 8));
    for (int k = 0; k < 8; ++k) crc = static_cast<std::uint16_t>(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
  }
  return crc;
}

// The areas: what each command reads or writes.
struct Area {
  const char* name;
  bool bit;
  std::uint8_t read, write;  // 0xFF: none
};
const std::vector<Area>& area_list() {
  static const std::vector<Area> list = {
      {"F", true, cmd::rd_flag, cmd::wr_flag},           {"I", true, cmd::rd_input, 0xFF},
      {"O", true, cmd::rd_output, cmd::wr_output},       {"R", false, cmd::rd_register, cmd::wr_register},
      {"T", false, cmd::rd_timer, cmd::wr_timer},        {"C", false, cmd::rd_counter, cmd::wr_counter},
  };
  return list;
}
constexpr std::uint32_t kAreaSize = 65536;  // a 16-bit address

std::optional<std::size_t> area_of_command(std::uint8_t c, bool& write) {
  for (std::size_t i = 0; i < area_list().size(); ++i) {
    if (area_list()[i].read == c) {
      write = false;
      return i;
    }
    if (area_list()[i].write == c) {
      write = true;
      return i;
    }
  }
  return std::nullopt;
}

// ---------------------------------------------------------------------------------------------
// Framing

enum class Framing { Ether, Serial };

Bytes escape(const Bytes& frame) {
  Bytes out{frame[0]};
  for (std::size_t i = 1; i < frame.size(); ++i) {
    if (frame[i] == FS || frame[i] == ESC) {
      out.push_back(ESC);
      out.push_back(frame[i] == FS ? 0 : 1);
    } else {
      out.push_back(frame[i]);
    }
  }
  return out;
}

// The data-mode frame at the start of b, unescaped: up to the next unescaped B5h or the buffer's
// end. wire[i] is how many raw bytes give i + 1 unescaped bytes. ok is false on a bad escape.
struct Unescaped {
  Bytes bytes;
  std::vector<std::size_t> wire;
  bool next_frame = false;  // another B5h follows
  bool ok = true;
};
Unescaped unescape(const Bytes& b) {
  Unescaped u;
  u.bytes.push_back(b[0]);
  u.wire.push_back(1);
  for (std::size_t i = 1; i < b.size(); ++i) {
    if (b[i] == FS) {
      u.next_frame = true;
      break;
    }
    if (b[i] == ESC) {
      if (i + 1 >= b.size()) break;
      if (b[i + 1] > 1) {
        u.ok = false;
        break;
      }
      u.bytes.push_back(b[i + 1] == 0 ? FS : ESC);
      ++i;
    } else {
      u.bytes.push_back(b[i]);
    }
    u.wire.push_back(i + 1);
  }
  return u;
}

// The length of a request's data mode frame from its first bytes (B5 attr station command ...), or
// 0 when it cannot be known yet; unknown commands run to the next B5h.
std::size_t request_length(const Bytes& u) {
  if (u.size() < 4) return 0;
  const std::uint8_t c = u[3];
  bool write = false;
  if (auto a = area_of_command(c, write)) {
    if (!write) return 4 + 3 + 2;
    if (u.size() < 5) return 0;
    return 4 + 1 + (u[4] + 1u) + 2;
  }
  if (c == cmd::rd_rtc || c == cmd::rd_station || (c >= cmd::rd_status_cpu0 && c <= cmd::rd_status_own)) return 4 + 2;
  if (c == cmd::wr_rtc) return 4 + 8 + 2;
  return 0;
}

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::optional<std::uint32_t> station;  // unset: answer any
};

struct SessionState {
  Bytes buf;
};

struct Answer {
  std::optional<Bytes> data;  // a response; otherwise an ACK / NAK
  std::uint16_t code = 0;     // ACK 0, NAK 1..
  FaultRequest fault;
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) cfg_ = *o;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    if (s->channel->is_datagram()) {
      if (!data.empty()) on_frame(s, data, data[0] == FS ? Framing::Serial : Framing::Ether, true);
      return;
    }
    s->buf.insert(s->buf.end(), data.begin(), data.end());
    while (!s->buf.empty()) {
      Bytes& b = s->buf;
      if (b[0] == FS) {
        Unescaped u = unescape(b);
        const std::size_t need = u.ok ? request_length(u.bytes) : 0;
        if (need && u.bytes.size() >= need) {
          const std::size_t wire = u.wire[need - 1];
          Bytes f(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(wire));
          b.erase(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(wire));
          on_frame(s, f, Framing::Serial, false);
          continue;
        }
        if (!u.ok || u.next_frame) {  // broken, or cut short by the next frame
          const std::size_t wire = u.wire.back() + (u.ok ? 0 : 1);
          if (need == 0 && u.ok) {
            Bytes f(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(wire));
            b.erase(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(wire));
            on_frame(s, f, Framing::Serial, false);  // an unknown command: what came
            continue;
          }
          info(s, tr("{0} bytes that are not a {1} frame; discarded", wire, "S-Bus"));
          b.erase(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(std::min(wire, b.size())));
          continue;
        }
        if (b.size() > kMaxFrame) {
          info(s, tr("{0} bytes that are not a {1} frame; discarded", b.size(), "S-Bus"));
          b.clear();
        }
        return;
      }
      if (b.size() < 4) return;
      const std::uint32_t length = get_be32(b, 0);
      if (length < 13 || length > kMaxFrame) {
        std::size_t i = 1;
        while (i < b.size() && b[i] != FS && b[i] != 0) ++i;
        info(s, tr("{0} bytes that are not a {1} frame; discarded", i, "S-Bus"));
        b.erase(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(i));
        continue;
      }
      if (b.size() < length) return;
      Bytes f(b.begin(), b.begin() + length);
      b.erase(b.begin(), b.begin() + length);
      on_frame(s, f, Framing::Ether, false);
    }
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& wire, Framing framing, bool datagram) {
    Bytes f;
    std::size_t at = 0;  // the attribute
    if (framing == Framing::Serial) {
      Unescaped u = unescape(wire);
      if (!u.ok || u.next_frame) {
        info(s, tr("{0} bytes that are not a {1} frame; discarded", wire.size(), "S-Bus"));
        return;
      }
      f = std::move(u.bytes);
      at = 1;
      if (f.size() < 6) {
        info(s, tr("a frame too short for {0}; no response", "S-Bus"));
        return;
      }
    } else {
      f = wire;
      at = 8;
      if (f.size() < 13 || (datagram && get_be32(f, 0) != f.size())) {
        info(s, tr("a frame too short for {0}; no response", "S-Bus"));
        return;
      }
    }
    if (crc16(f, f.size() - 2) != get_be16(f, f.size() - 2)) {
      info(s, tr("the CRC does not match; no response"));
      return;
    }
    if (f[at] != kRequest) {
      info(s, tr("not a request (attribute {0}); no response", f[at]));
      return;
    }
    const std::uint32_t station = f[at + 1];
    const std::uint8_t command = f[at + 2];
    if (station == kBroadcast) {
      process(command, f, at + 3, f.size() - 2);
      info(s, tr("a broadcast (station 255); no response"));
      return;
    }
    if (cfg_.station && station != *cfg_.station) {
      info(s, tr("station {0} is not ours, no response", station));
      return;
    }
    Answer a = process(command, f, at + 3, f.size() - 2);
    a.fault.function = command;
    a.fault.unit = station;
    auto rule = select_fault(s, a.fault);
    std::uint16_t sequence = framing == Framing::Ether ? get_be16(f, 6) : 0;
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      a.data.reset();
      a.code = static_cast<std::uint16_t>(c == 0 ? 1 : c);
    };
    faults.wrong_transaction_id = [&] { sequence = static_cast<std::uint16_t>(sequence + 1); };
    faults.bad_checksum = [](Bytes& out) { out.back() = static_cast<std::uint8_t>(out.back() ^ 0x01); };
    faults.edit(rule);
    Bytes out;
    if (framing == Framing::Ether) {
      put_be32(out, 0);  // the length, below
      out.push_back(f[4]);
      out.push_back(f[5]);
      put_be16(out, sequence);
    } else {
      out.push_back(FS);
    }
    if (a.data) {
      out.push_back(kResponse);
      out.insert(out.end(), a.data->begin(), a.data->end());
    } else {
      out.push_back(kAckNak);
      put_be16(out, a.code);
    }
    if (framing == Framing::Ether) {
      const auto n = static_cast<std::uint32_t>(out.size() + 2);
      out[0] = static_cast<std::uint8_t>(n >> 24);
      out[1] = static_cast<std::uint8_t>(n >> 16);
      out[2] = static_cast<std::uint8_t>(n >> 8);
      out[3] = static_cast<std::uint8_t>(n);
    }
    put_be16(out, crc16(out, out.size()));
    faults.finish(rule, out);
    if (framing == Framing::Serial) out = escape(out);
    reply(s, std::move(out), rule);
  }

  Answer process(std::uint8_t command, const Bytes& f, std::size_t at, std::size_t end) {
    Answer a;
    auto nak = [&] {
      a.data.reset();
      a.code = 1;
      return a;
    };
    const std::size_t n = end - at;
    bool write = false;
    auto& m = memory();
    std::lock_guard lock(m.mutex());
    if (auto area = area_of_command(command, write)) {
      const Area& ar = area_list()[*area];
      a.fault.area = ar.name;
      if (!write) {
        if (n != 3) return nak();
        const std::uint32_t count = f[at] + 1u;
        const std::uint32_t address = get_be16(f, at + 1);
        a.fault.address = address;
        a.fault.count = count;
        if (count > (ar.bit ? kMaxBits : kMaxValues) || address + count > kAreaSize) return nak();
        Bytes d;
        if (ar.bit) {
          d.assign((count + 7) / 8, 0);
          for (std::uint32_t i = 0; i < count; ++i) {
            if (m.get(*area, address + i) != 0) d[i / 8] = static_cast<std::uint8_t>(d[i / 8] | (1u << (i % 8)));
          }
        } else {
          for (std::uint32_t i = 0; i < count; ++i) put_be32(d, static_cast<std::uint32_t>(m.get(*area, address + i)));
        }
        a.data = std::move(d);
        return a;
      }
      if (n < 3 || f[at] + 1u != n - 1) return nak();
      const std::uint32_t address = get_be16(f, at + 1);
      a.fault.address = address;
      if (ar.bit) {
        if (n < 4) return nak();
        const std::uint32_t count = f[at + 3] + 1u;
        a.fault.count = count;
        if ((count + 7) / 8 != n - 4 || count > kMaxBits || address + count > kAreaSize) return nak();
        for (std::uint32_t i = 0; i < count; ++i) m.set(*area, address + i, (f[at + 4 + i / 8] >> (i % 8)) & 1);
        return a;
      }
      if ((n - 3) % 4 != 0 || n == 3) return nak();
      const auto count = static_cast<std::uint32_t>((n - 3) / 4);
      a.fault.count = count;
      if (count > kMaxValues || address + count > kAreaSize) return nak();
      for (std::uint32_t i = 0; i < count; ++i) m.set(*area, address + i, static_cast<std::int32_t>(get_be32(f, at + 3 + 4 * i)));
      return a;
    }
    if (command >= cmd::rd_status_cpu0 && command <= cmd::rd_status_own) {
      if (n != 0) return nak();
      a.data = Bytes{'R'};
      return a;
    }
    if (command == cmd::rd_station) {
      if (n != 0) return nak();
      a.data = Bytes{static_cast<std::uint8_t>(f[f[0] == FS ? 2 : 9])};
      return a;
    }
    if (command == cmd::rd_rtc) {
      if (n != 0) return nak();
      a.data = clock_bytes();
      return a;
    }
    if (command == cmd::wr_rtc) {
      if (n != 8) return nak();
      auto t = from_clock(f, at);
      if (!t) return nak();
      offset_ = *t - std::time(nullptr);
      return a;
    }
    return nak();
  }

  static std::uint8_t bcd(int v) { return static_cast<std::uint8_t>(((v / 10) % 10) << 4 | (v % 10)); }
  static int from_bcd(std::uint8_t b) { return (b >> 4) * 10 + (b & 0xF); }

  Bytes clock_bytes() const {
    std::time_t now = std::time(nullptr) + offset_;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char week[4];
    std::strftime(week, sizeof week, "%V", &tm);
    const int weekday = tm.tm_wday == 0 ? 7 : tm.tm_wday;
    return Bytes{bcd(std::atoi(week)), bcd(weekday), bcd(tm.tm_year % 100), bcd(tm.tm_mon + 1),
                 bcd(tm.tm_mday),       bcd(tm.tm_hour), bcd(tm.tm_min), bcd(tm.tm_sec)};
  }

  static std::optional<std::time_t> from_clock(const Bytes& f, std::size_t at) {
    std::tm tm{};
    tm.tm_year = 100 + from_bcd(f[at + 2]);
    tm.tm_mon = from_bcd(f[at + 3]) - 1;
    tm.tm_mday = from_bcd(f[at + 4]);
    tm.tm_hour = from_bcd(f[at + 5]);
    tm.tm_min = from_bcd(f[at + 6]);
    tm.tm_sec = from_bcd(f[at + 7]);
    tm.tm_isdst = -1;
    if (tm.tm_mon < 0 || tm.tm_mon > 11 || tm.tm_mday < 1 || tm.tm_mday > 31 || tm.tm_hour > 23 || tm.tm_min > 59 || tm.tm_sec > 59)
      return std::nullopt;
    std::time_t t = std::mktime(&tm);
    if (t == static_cast<std::time_t>(-1)) return std::nullopt;
    return t;
  }

  ServerConfig cfg_;
  std::time_t offset_ = 0;  // the clock, as written
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  std::uint32_t station = 1;
  Framing framing = Framing::Ether;
};

struct Step : protocol::Request {
  std::uint8_t command = cmd::rd_register;
  Bytes data;
  enum class Reads { Nothing, Values, Bits, Clock, Status, Byte, Raw } reads = Reads::Nothing;
  std::uint32_t count = 0;
  bool raw = false;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg) {}

 protected:
  void reset() override { buf_.clear(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "S-Bus");
      return std::nullopt;
    }
    buf_.clear();
    Bytes out;
    if (cfg_.framing == Framing::Ether) {
      sequence_ = static_cast<std::uint16_t>(sequence_ + 1);
      put_be32(out, 11 + step->data.size() + 2);
      out.push_back(1);  // version
      out.push_back(0);  // protocol type
      put_be16(out, sequence_);
    } else {
      out.push_back(FS);
    }
    out.push_back(kRequest);
    out.push_back(static_cast<std::uint8_t>(cfg_.station));
    out.push_back(step->command);
    out.insert(out.end(), step->data.begin(), step->data.end());
    put_be16(out, crc16(out, out.size()));
    return cfg_.framing == Framing::Serial ? escape(out) : out;
  }

  void on_data(const Bytes& data) override {
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    if (channel_->is_datagram()) buf_.clear();
    buf_.insert(buf_.end(), data.begin(), data.end());
    const Step& step = dynamic_cast<const Step&>(*current().request);
    Bytes f;
    std::size_t wire = 0;
    std::size_t at = 0;
    if (cfg_.framing == Framing::Ether) {
      if (buf_.size() < 4) return;
      const std::uint32_t length = get_be32(buf_, 0);
      if (length < 11 || length > kMaxFrame) return fail(tr("not a {0} answer", "S-Bus"));
      if (buf_.size() < length) return;
      f.assign(buf_.begin(), buf_.begin() + length);
      wire = length;
      at = 8;
    } else {
      if (buf_[0] != FS) return fail(tr("not a {0} answer", "S-Bus"));
      Unescaped u = unescape(buf_);
      if (!u.ok) return fail(tr("not a {0} answer", "S-Bus"));
      if (u.bytes.size() < 2) return;
      std::size_t need = u.bytes[1] == kAckNak ? 1 + 1 + 2 + 2 : 1 + 1 + expected(step) + 2;
      if (step.raw && u.bytes[1] == kResponse) {
        if (!u.next_frame && u.bytes.size() < 4) return;
        need = u.bytes.size();  // whatever came
      }
      if (u.bytes.size() < need) {
        if (u.next_frame) return fail(tr("not a {0} answer", "S-Bus"));
        return;
      }
      wire = u.wire[need - 1];
      f.assign(u.bytes.begin(), u.bytes.begin() + static_cast<std::ptrdiff_t>(need));
      at = 1;
    }
    protocol::Result r;
    r.response.assign(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(wire));
    buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(wire));
    if (f.size() < at + 3 || crc16(f, f.size() - 2) != get_be16(f, f.size() - 2)) {
      r.message = tr("the CRC does not match the answer");
      complete(std::move(r));
      return;
    }
    if (cfg_.framing == Framing::Ether && get_be16(f, 6) != sequence_) {
      log(LogKind::Info, {}, tr("an answer for sequence {0}, waiting for {1}; discarded", get_be16(f, 6), sequence_));
      return;
    }
    read(step, f, at, r);
    complete(std::move(r));
  }

 private:
  void fail(std::string message) {
    buf_.clear();
    protocol::Result r;
    r.message = std::move(message);
    complete(std::move(r));
  }

  static std::size_t expected(const Step& s) {
    switch (s.reads) {
      case Step::Reads::Values: return 4 * s.count;
      case Step::Reads::Bits: return (s.count + 7) / 8;
      case Step::Reads::Clock: return 8;
      case Step::Reads::Status:
      case Step::Reads::Byte: return 1;
      default: return 0;
    }
  }

  void read(const Step& step, const Bytes& f, std::size_t at, protocol::Result& r) {
    const std::uint8_t attribute = f[at];
    const std::size_t end = f.size() - 2;
    if (attribute == kAckNak) {
      if (end - at - 1 != 2) {
        r.message = tr("not a {0} answer", "S-Bus");
        return;
      }
      const std::uint16_t code = get_be16(f, at + 1);
      if (code != 0) {
        r.status = protocol::Status::Exception;
        r.exc_code = code;
        r.message = nak_text(code);
        return;
      }
      if (step.reads != Step::Reads::Nothing && !step.raw) {
        r.message = tr("an ACK where data was expected");
        return;
      }
      r.status = protocol::Status::Ok;
      return;
    }
    if (attribute != kResponse) {
      r.message = tr("not a {0} answer", "S-Bus");
      return;
    }
    Bytes d(f.begin() + static_cast<std::ptrdiff_t>(at + 1), f.begin() + static_cast<std::ptrdiff_t>(end));
    if (step.raw) {
      r.status = protocol::Status::Ok;
      for (auto b : d) r.values.push_back(b);
      return;
    }
    if (step.reads == Step::Reads::Nothing || d.size() != expected(step)) {
      r.message = tr("the answer has {0} data bytes, expected {1}", d.size(), expected(step));
      return;
    }
    r.status = protocol::Status::Ok;
    switch (step.reads) {
      case Step::Reads::Values:
        for (std::uint32_t i = 0; i < step.count; ++i) r.values.push_back(static_cast<std::int32_t>(get_be32(d, 4 * i)));
        break;
      case Step::Reads::Bits:
        for (std::uint32_t i = 0; i < step.count; ++i) r.values.push_back((d[i / 8] >> (i % 8)) & 1);
        break;
      case Step::Reads::Clock: {
        char buf[64];
        std::snprintf(buf, sizeof buf, "20%02X-%02X-%02X %02X:%02X:%02X (week %02X, day %X)", d[2], d[3], d[4], d[5], d[6], d[7], d[0], d[1]);
        r.message = buf;
        for (auto b : d) r.values.push_back(b);
        break;
      }
      case Step::Reads::Status:
        r.message = std::string(1, static_cast<char>(d[0]));
        r.values.push_back(d[0]);
        break;
      case Step::Reads::Byte:
        r.values.push_back(d[0]);
        break;
      default: break;
    }
  }

  ClientConfig cfg_;
  Bytes buf_;
  std::uint16_t sequence_ = 0;
};

// ---------------------------------------------------------------------------------------------
// The protocol

struct Target {
  std::size_t area;
  std::uint32_t address;
};

Target target_of(const YAML::Node& n, const std::string& what) {
  const std::string t = text(n, what);
  std::size_t i = 0;
  while (i < t.size() && std::isalpha(static_cast<unsigned char>(t[i]))) ++i;
  std::string letters = t.substr(0, i);
  for (auto& c : letters) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  const std::string digits = t.substr(i);
  bool ok = !digits.empty() && digits.size() <= 5;
  std::uint32_t v = 0;
  for (char c : digits) {
    if (!std::isdigit(static_cast<unsigned char>(c))) ok = false;
    else v = v * 10 + static_cast<std::uint32_t>(c - '0');
  }
  if (ok && v < kAreaSize) {
    for (std::size_t a = 0; a < area_list().size(); ++a) {
      if (letters == area_list()[a].name) return {a, v};
    }
  }
  fail(n, "\"{0}\" is not an S-Bus element (R100, F0, I8, O16, T3, C5)", t);
  return {0, 0};
}

class SBusProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "saia-sbus"; }
  std::string title() const override { return "SAIA S-Bus"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"udp", "tcp", "serial"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"station", "framing"}; }
  std::vector<std::string> server_keys() const override { return {"station"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("station", tr("Station"), 0, 255, "1"),
      protocol::choice_field("framing", tr("Framing"), {{"ether", "Ether-S-Bus"}, {"serial", tr("Serial")}})};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("station", tr("Station"), 0, 254, tr("any"))};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["station"]) o->station = static_cast<std::uint32_t>(integer_in(root["station"], "station", 0, 255));
    if (root["framing"]) {
      std::string f = text(root["framing"], "framing");
      if (f != "ether" && f != "serial") fail(root["framing"], "framing is ether or serial");
      o->framing = f == "serial" ? Framing::Serial : Framing::Ether;
    }
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap() && node["station"]) o->station = static_cast<std::uint32_t>(integer_in(node["station"], "station", 0, 254));
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "F") return tr("Flags");
    if (n == "I") return tr("Inputs");
    if (n == "O") return tr("Outputs");
    if (n == "R") return tr("Registers");
    if (n == "T") return tr("Timers");
    if (n == "C") return tr("Counters");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "read_counters") return tr("Read counters");
    if (n == "read_flags") return tr("Read flags");
    if (n == "read_inputs") return tr("Read inputs");
    if (n == "read_clock") return tr("Read the clock");
    if (n == "read_outputs") return tr("Read outputs");
    if (n == "read_registers") return tr("Read registers");
    if (n == "read_timers") return tr("Read timers");
    if (n == "write_counters") return tr("Write counters");
    if (n == "write_flags") return tr("Write flags");
    if (n == "write_clock") return tr("Write the clock");
    if (n == "write_outputs") return tr("Write outputs");
    if (n == "write_registers") return tr("Write registers");
    if (n == "write_timers") return tr("Write timers");
    if (n == "read_status") return tr("Read the status");
    if (n == "read_station") return tr("Read the station number");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override {
    std::vector<protocol::AreaInfo> out;
    for (const auto& a : area_list()) out.push_back({a.name, a.bit ? protocol::ValueType::Bool : protocol::ValueType::DInt, kAreaSize});
    return out;
  }

  // { read: R100, count: 3 } | { read: F0, count: 16 } | { write: R100, values: [...] } |
  // { write: O0, values: [1, 0, 1] } | { command: status | station | clock } |
  // { write_clock: "2026-12-17 10:20:30" } | { raw: "06 02 00 64" } (command and data; the answer's data as values)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    static const char* kKinds = "read, write, command, write_clock, raw";
    if (!n.IsMap()) fail(n, "request must be a map: {0}", kKinds);
    check_keys(n, {"read", "write", "count", "value", "values", "command", "write_clock", "raw"});
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      auto bytes = parse_hex(text(n["raw"], "raw"));
      if (!bytes || bytes->empty()) fail(n["raw"], "raw is the command and data in hex (\"06 02 00 64\")");
      step->command = (*bytes)[0];
      step->data.assign(bytes->begin() + 1, bytes->end());
      step->raw = true;
      step->reads = Step::Reads::Raw;
      return step;
    }
    if (n["command"]) {
      std::string c = text(n["command"], "command");
      if (c == "status") step->command = cmd::rd_status_own, step->reads = Step::Reads::Status;
      else if (c == "station") step->command = cmd::rd_station, step->reads = Step::Reads::Byte;
      else if (c == "clock") step->command = cmd::rd_rtc, step->reads = Step::Reads::Clock;
      else fail(n["command"], "command is status, station or clock");
      return step;
    }
    if (n["write_clock"]) {
      std::string t = text(n["write_clock"], "write_clock");
      int y, mo, d, h, mi, s;
      if (std::sscanf(t.c_str(), "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6 || y < 2000 || y > 2099 || mo < 1 ||
          mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59 || h < 0 || mi < 0 || s < 0)
        fail(n["write_clock"], "write_clock is a time: \"2026-12-17 10:20:30\" (2000..2099)");
      std::tm tm{};
      tm.tm_year = y - 1900, tm.tm_mon = mo - 1, tm.tm_mday = d, tm.tm_hour = 12, tm.tm_isdst = -1;
      std::mktime(&tm);
      char week[4];
      std::strftime(week, sizeof week, "%V", &tm);
      auto bcd = [](int v) { return static_cast<std::uint8_t>(((v / 10) % 10) << 4 | (v % 10)); };
      step->command = cmd::wr_rtc;
      step->data = {bcd(std::atoi(week)), bcd(tm.tm_wday == 0 ? 7 : tm.tm_wday), bcd(y % 100), bcd(mo), bcd(d), bcd(h), bcd(mi), bcd(s)};
      return step;
    }
    const bool rd = static_cast<bool>(n["read"]);
    const char* what = rd ? "read" : "write";
    if (!n[what]) fail(n, "request must be a map: {0}", kKinds);
    const Target t = target_of(n[what], what);
    const Area& ar = area_list()[t.area];
    const std::uint32_t max = ar.bit ? kMaxBits : kMaxValues;
    if (rd) {
      const auto count = static_cast<std::uint32_t>(n["count"] ? integer_in(n["count"], "count", 1, max) : 1);
      if (t.address + count > kAreaSize) fail(n[what], "\"{0}\" and {1} after it do not fit in the device", text(n[what], what), count - 1);
      step->command = ar.read;
      step->data = {static_cast<std::uint8_t>(count - 1)};
      put_be16(step->data, t.address);
      step->reads = ar.bit ? Step::Reads::Bits : Step::Reads::Values;
      step->count = count;
      return step;
    }
    if (ar.write == 0xFF) fail(n[what], "inputs (I) cannot be written");
    YAML::Node vnode = n["values"] ? n["values"] : n["value"];
    if (!vnode) fail(n, "write needs value or values");
    auto vals = number_list(vnode);
    if (vals.empty() || vals.size() > max) fail(vnode, "a write takes 1..{0} values", max);
    if (t.address + vals.size() > kAreaSize)
      fail(n[what], "\"{0}\" and {1} after it do not fit in the device", text(n[what], what), vals.size() - 1);
    step->command = ar.write;
    if (ar.bit) {
      const auto bytes = (vals.size() + 7) / 8;
      step->data = {static_cast<std::uint8_t>(bytes + 2)};
      put_be16(step->data, t.address);
      step->data.push_back(static_cast<std::uint8_t>(vals.size() - 1));
      step->data.resize(step->data.size() + bytes, 0);
      for (std::size_t i = 0; i < vals.size(); ++i) {
        if (!vals[i].is_number_integer() || vals[i].get<long long>() < 0 || vals[i].get<long long>() > 1)
          fail(vnode, "{0} must be {1}..{2}", "value", 0, 1);
        if (vals[i].get<long long>() == 1) step->data[4 + i / 8] = static_cast<std::uint8_t>(step->data[4 + i / 8] | (1u << (i % 8)));
      }
      return step;
    }
    step->data = {static_cast<std::uint8_t>(4 * vals.size() + 1)};
    put_be16(step->data, t.address);
    for (const auto& x : vals) {
      if (!x.is_number_integer() || x.get<long long>() < -2147483648LL || x.get<long long>() > 4294967295LL)
        fail(vnode, "{0} must be {1}..{2}", "value", -2147483648LL, 4294967295LL);
      put_be32(step->data, static_cast<std::uint32_t>(x.get<long long>()));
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
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongTransactionId, FaultAction::BadChecksum});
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<SBusProtocol>(); }

}  // namespace sekimori::saia_sbus
