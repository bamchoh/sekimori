// FATEK FBs / FBe / B1 communication protocol on serial lines, or TCP / UDP (an Ethernet module,
// port 500), built on the protocol SDK. The server plays the PLC. From FATEK's "FATEK
// Communication Protocol" (the FBs manual, appendix 2).
//
// ASCII frames, numbers as hex text (high digit first):
//   command:  STX station(2) command(2) data checksum(2) ETX
//   response: STX station(2) command(2) error(1) data checksum(2) ETX
// The checksum is the sum of every byte from STX to the end of the data, its low byte. Station 1..FE;
// 0 is every station (no response). Error codes: 0 none, 2 illegal value, 4 illegal format or a
// command that cannot run, A illegal address.
//
// Components ("X0010" discrete: 5 characters; 16-bit registers: 6; 32-bit: 7):
//   discretes  X Y M S T C           X0000..X9999
//   16-bit     WX WY WM WS WT WC     16 discretes from the one named (WM0008: M8..M23, M8 the low bit)
//              RT RC (timer, counter registers: RT0000)  R D (data registers: R00000, D00000)
//   32-bit     DWX.. DWC, DRT DRC, DR DD: two words, the low word first (DR00010: R10 low, R11 high)
// Commands:
//   40 status:              -> status 1 (B0 RUN) status 2 status 3
//   41 RUN / STOP:          control(1: 1 run, 0 stop)
//   42 single discrete:     action(1: 1 disable, 2 enable, 3 set, 4 reset) discrete
//   43 read enable/disable: N(2, 00 = 256) start discrete -> N characters (1 disabled)
//   44 read discretes:      N start -> N characters (1 on)
//   45 write discretes:     N start, N characters
//   46 read registers:      N(1..64 words) start register -> N values (4 or 8 characters)
//   47 write registers:     N start, N values
//   48 mixed read:          N(1..64 words) components -> their values (1, 4 or 8 characters)
//   49 mixed write:         N(1..32 words), component and value for each
//   4E loopback:            data -> the same data
//   53 detailed status:     -> status 1..64 (only status 1 is filled here)
#include "protocol.hpp"

#include <cctype>
#include <cstdio>
#include <set>

#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::fatek {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 500;
constexpr std::uint8_t STX = 0x02, ETX = 0x03;
constexpr std::size_t kMaxFrame = 1024;
constexpr std::uint32_t kMaxWords = 64;
constexpr std::uint32_t kMaxWriteWords = 32;

namespace err {
constexpr std::uint8_t value = 0x2;
constexpr std::uint8_t format = 0x4;
constexpr std::uint8_t address = 0xA;
}  // namespace err

struct Command {
  const char* name;
  std::uint32_t code;
};
const Command kCommands[] = {{"status", 0x40},          {"run_stop", 0x41},       {"control", 0x42},
                             {"read_enable", 0x43},     {"read_discretes", 0x44}, {"write_discretes", 0x45},
                             {"read_registers", 0x46},  {"write_registers", 0x47}, {"mixed_read", 0x48},
                             {"mixed_write", 0x49},     {"loopback", 0x4E},       {"detail_status", 0x53}};

std::string hex_text(std::uint64_t v, int chars) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%0*llX", chars, static_cast<unsigned long long>(v));
  std::string s = buf;
  return s.substr(s.size() - static_cast<std::size_t>(chars));
}

std::string command_text(std::uint32_t code) {
  for (const auto& c : kCommands) {
    if (c.code == code) return c.name;
  }
  return hex_text(code, 2);
}

std::string error_text(std::uint32_t code) {
  switch (code) {
    case err::value: return tr("error 2: illegal value");
    case err::format: return tr("error 4: illegal format, or the command cannot run");
    case 0x5: return tr("error 5: cannot run (ladder checksum)");
    case 0x6: return tr("error 6: cannot run (PLC ID differs from the ladder's)");
    case 0x7: return tr("error 7: cannot run (syntax check)");
    case 0x9: return tr("error 9: cannot run (function not supported)");
    case err::address: return tr("error A: illegal address");
    default: return tr("error {0}", hex_text(code, 1));
  }
}

int hex_digit(std::uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

std::string checksum(const Bytes& b, std::size_t n) {
  unsigned sum = 0;
  for (std::size_t i = 0; i < n; ++i) sum += b[i];
  return hex_text(sum & 0xFF, 2);
}

// ---------------------------------------------------------------------------------------------
// Components

struct Area {
  const char* name;
  bool bit;
  std::uint32_t size;
};
// The address space FATEK's protocol can name (a real PLC has less: X/Y 0..255 on an FBs).
const std::vector<Area>& area_list() {
  static const std::vector<Area> list = {
      {"X", true, 10000},   {"Y", true, 10000},  {"M", true, 10000},  {"S", true, 10000},  {"T", true, 10000},
      {"C", true, 10000},   {"RT", false, 10000}, {"RC", false, 10000}, {"R", false, 65536}, {"D", false, 65536},
  };
  return list;
}

enum class Width { Bit, Word, DWord };

struct Component {
  std::size_t area = 0;
  std::uint32_t index = 0;
  Width width = Width::Word;
  bool grouped = false;  // W.. / DW..: 16 or 32 discretes as a register
};

std::optional<std::size_t> area_named(const std::string& n) {
  for (std::size_t i = 0; i < area_list().size(); ++i) {
    if (n == area_list()[i].name) return i;
  }
  return std::nullopt;
}

// The points a component takes in its area.
std::uint32_t points(const Component& c) {
  if (c.width == Width::Bit) return 1;
  if (c.grouped) return c.width == Width::Word ? 16 : 32;
  return c.width == Width::Word ? 1 : 2;
}
std::uint32_t words(const Component& c) { return c.width == Width::DWord ? 2 : 1; }
std::size_t value_chars(const Component& c) { return c.width == Width::Bit ? 1 : c.width == Width::Word ? 4 : 8; }

// "X0010", "WM0008", "R00012", "DR00010"; `wire` wants the exact widths, otherwise any number of
// digits (the client's "R12"). nullopt: not a component; fits is false when out of range.
std::optional<Component> parse_component(std::string s, bool wire, bool& fits) {
  fits = true;
  for (auto& ch : s) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  Component c;
  std::size_t at = 0;
  if (s.rfind("DW", 0) == 0) {
    c.width = Width::DWord, c.grouped = true, at = 2;
  } else if (s.rfind("DRT", 0) == 0 || s.rfind("DRC", 0) == 0 || s.rfind("DR", 0) == 0 || s.rfind("DD", 0) == 0) {
    c.width = Width::DWord, at = 1;
  } else if (s.rfind("W", 0) == 0) {
    c.width = Width::Word, c.grouped = true, at = 1;
  }
  std::string rest = s.substr(at);
  std::string name;
  if (rest.rfind("RT", 0) == 0 || rest.rfind("RC", 0) == 0) name = rest.substr(0, 2);
  else if (!rest.empty()) name = rest.substr(0, 1);
  auto area = area_named(name);
  if (!area) return std::nullopt;
  c.area = *area;
  const bool bit = area_list()[c.area].bit;
  if (!bit && c.grouped) return std::nullopt;  // WR.. is not a component
  if (bit && !c.grouped) {
    if (c.width == Width::DWord) return std::nullopt;  // DX..: not a component
    c.width = Width::Bit;
  }
  std::string num = rest.substr(name.size());
  const std::size_t digits = (name == "R" || name == "D") ? 5 : 4;
  if (num.empty() || num.size() > digits || num.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
  if (wire && num.size() != digits) return std::nullopt;
  c.index = static_cast<std::uint32_t>(std::stoul(num));
  if (static_cast<std::uint64_t>(c.index) + points(c) > area_list()[c.area].size) fits = false;
  return c;
}

std::string format_component(const Component& c) {
  const Area& a = area_list()[c.area];
  std::string out;
  if (c.width == Width::DWord) out = c.grouped ? "DW" : "D";
  else if (c.grouped) out = "W";
  out += a.name;
  char buf[8];
  std::snprintf(buf, sizeof buf, "%0*u", (std::string(a.name) == "R" || std::string(a.name) == "D") ? 5 : 4, c.index);
  return out + buf;
}

// Hold the memory's mutex; c must fit.
std::uint64_t read_component(const protocol::Memory& m, const Component& c) {
  if (c.grouped) {
    std::uint64_t v = 0;
    for (std::uint32_t i = 0; i < points(c); ++i) v |= static_cast<std::uint64_t>(m.get(c.area, c.index + i) & 1) << i;
    return v;
  }
  if (c.width == Width::Bit) return static_cast<std::uint64_t>(m.get(c.area, c.index)) & 1;
  std::uint64_t v = static_cast<std::uint16_t>(m.get(c.area, c.index));
  if (c.width == Width::DWord) v |= static_cast<std::uint64_t>(static_cast<std::uint16_t>(m.get(c.area, c.index + 1))) << 16;
  return v;
}

void write_component(protocol::Memory& m, const Component& c, std::uint64_t v) {
  if (c.grouped) {
    for (std::uint32_t i = 0; i < points(c); ++i) m.set(c.area, c.index + i, static_cast<std::int64_t>((v >> i) & 1));
    return;
  }
  if (c.width == Width::Bit) {
    m.set(c.area, c.index, static_cast<std::int64_t>(v & 1));
    return;
  }
  m.set(c.area, c.index, static_cast<std::int64_t>(v & 0xFFFF));
  if (c.width == Width::DWord) m.set(c.area, c.index + 1, static_cast<std::int64_t>((v >> 16) & 0xFFFF));
}

// The next component of a continuous run.
Component next(Component c) {
  c.index += points(c);
  return c;
}

// The length of a component's name at the start of text (5, 6 or 7), from its first letters.
std::size_t component_length(const std::string& s) {
  if (s.rfind("DW", 0) == 0 || s.rfind("DRT", 0) == 0 || s.rfind("DRC", 0) == 0 || s.rfind("DR", 0) == 0 || s.rfind("DD", 0) == 0) return 7;
  if (s.rfind("W", 0) == 0 || s.rfind("RT", 0) == 0 || s.rfind("RC", 0) == 0 || s.rfind("R", 0) == 0 || s.rfind("D", 0) == 0) return 6;
  return 5;
}

struct Reader {
  const Bytes& b;
  std::size_t at;
  std::size_t end;
  bool short_ = false;
  bool bad = false;
  std::uint64_t hex(std::size_t chars) {
    if (at + chars > end) {
      short_ = true;
      return 0;
    }
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < chars; ++i) {
      int d = hex_digit(b[at + i]);
      if (d < 0) bad = true;
      v = v * 16 + static_cast<std::uint64_t>(d < 0 ? 0 : d);
    }
    at += chars;
    return v;
  }
  std::string text(std::size_t n) {
    if (at + n > end) {
      short_ = true;
      return {};
    }
    std::string s(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(at + n));
    at += n;
    return s;
  }
  std::string rest() const { return at < end ? std::string(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(end)) : std::string(); }
};

// Cuts STX .. ETX; bytes before an STX are a junk frame.
protocol::FrameCutter make_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    if (b.empty()) return protocol::Measured::need_more();
    if (b[0] != STX) {
      std::size_t i = 1;
      while (i < b.size() && b[i] != STX) ++i;
      return protocol::Measured::frame(i);
    }
    for (std::size_t i = 1; i < b.size(); ++i) {
      if (b[i] == ETX) return protocol::Measured::frame(i + 1);
    }
    if (b.size() > kMaxFrame) return protocol::Measured::bad(tr("no end of the frame in {0} bytes", b.size()));
    return protocol::Measured::need_more();
  });
}

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::optional<std::uint32_t> station;  // unset: answer any
};

struct Answer {
  std::uint8_t error = 0;
  std::string data;
  FaultRequest fault;
};

struct SessionState {
  protocol::FrameCutter cutter = make_cutter();
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) cfg_ = *o;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    for (auto& f : frames(s, s->cutter, data)) on_frame(s, f);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& f) {
    if (f[0] != STX) {
      info(s, tr("{0} bytes that are not a {1} frame; discarded", f.size(), "FATEK"));
      return;
    }
    const std::size_t etx = f.size() - 1;
    if (etx < 7) {
      info(s, tr("a frame too short for {0}; no response", "FATEK"));
      return;
    }
    if (checksum(f, etx - 2) != std::string(f.begin() + static_cast<std::ptrdiff_t>(etx - 2), f.begin() + static_cast<std::ptrdiff_t>(etx))) {
      info(s, tr("the checksum does not match; no response"));
      return;
    }
    Reader head{f, 1, etx - 2};
    auto station = static_cast<std::uint32_t>(head.hex(2));
    auto command = static_cast<std::uint32_t>(head.hex(2));
    if (head.bad) {
      info(s, tr("a frame too short for {0}; no response", "FATEK"));
      return;
    }
    if (cfg_.station && station != *cfg_.station && station != 0) {
      info(s, tr("station {0} is not ours, no response", station));
      return;
    }
    Answer a = process(command, head);
    a.fault.function = command;
    a.fault.unit = station;
    if (station == 0) {
      info(s, tr("a command to every station (0); no response"));
      return;
    }
    auto rule = select_fault(s, a.fault);
    std::uint32_t out_command = command;
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      a.error = static_cast<std::uint8_t>(c & 0xF);
      a.data.clear();
    };
    faults.wrong_unit = [&] { station = (station + 1) & 0xFF; };
    faults.wrong_function = [&] { out_command = (out_command + 1) & 0xFF; };
    faults.bad_checksum = [](Bytes& out) { out[out.size() - 2] = static_cast<std::uint8_t>(out[out.size() - 2] == '0' ? '1' : '0'); };
    faults.edit(rule);
    std::string body = hex_text(station, 2) + hex_text(out_command, 2);
    if (command == 0x4E && a.error == 0) {
      body += a.data;  // loopback: the data as they came, no error code
    } else {
      body += hex_text(a.error, 1);
      if (a.error == 0) body += a.data;
    }
    Bytes out{STX};
    out.insert(out.end(), body.begin(), body.end());
    std::string sum = checksum(out, out.size());
    out.insert(out.end(), sum.begin(), sum.end());
    out.push_back(ETX);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  Answer process(std::uint32_t command, Reader& r) {
    Answer a;
    auto fail = [&](std::uint8_t e) {
      a.error = e;
      a.data.clear();
      return a;
    };
    auto component = [&](Component& c, std::uint8_t& e) -> bool {
      std::string s = r.rest();
      std::size_t n = component_length(s);
      std::string t = r.text(n);
      if (r.short_) {
        e = err::format;
        return false;
      }
      bool fits = true;
      auto p = parse_component(t, true, fits);
      if (!p || !fits) {
        e = err::address;
        return false;
      }
      c = *p;
      if (a.fault.area.empty()) {
        a.fault.area = area_list()[c.area].name;
        a.fault.address = c.index;
      }
      return true;
    };
    auto count = [&](std::uint32_t max) -> std::optional<std::uint32_t> {
      std::uint64_t n = r.hex(2);
      if (r.short_ || r.bad) return std::nullopt;
      if (max == 256 && n == 0) n = 256;
      if (n == 0 || n > max) return std::nullopt;
      a.fault.count = static_cast<std::uint32_t>(n);
      return static_cast<std::uint32_t>(n);
    };
    auto& m = memory();
    std::lock_guard lock(m.mutex());
    switch (command) {
      case 0x40: {
        if (r.at != r.end) return fail(err::format);
        a.data = hex_text(run_ ? 0x01 : 0x00, 2) + "0000";
        return a;
      }
      case 0x53: {
        if (r.at != r.end) return fail(err::format);
        a.data = hex_text(run_ ? 0x01 : 0x00, 2) + std::string(126, '0');
        return a;
      }
      case 0x41: {
        std::uint64_t v = r.hex(1);
        if (r.short_ || r.bad || v > 1 || r.at != r.end) return fail(err::value);
        run_ = v == 1;
        return a;
      }
      case 0x42: {
        std::uint64_t action = r.hex(1);
        if (r.short_ || r.bad || action < 1 || action > 4) return fail(err::value);
        Component c;
        std::uint8_t e = 0;
        if (!component(c, e)) return fail(e);
        if (c.width != Width::Bit || r.at != r.end) return fail(err::format);
        const auto key = std::make_pair(c.area, c.index);
        switch (action) {
          case 1: disabled_.insert(key); break;
          case 2: disabled_.erase(key); break;
          case 3: m.set(c.area, c.index, 1); break;
          case 4: m.set(c.area, c.index, 0); break;
        }
        return a;
      }
      case 0x43:
      case 0x44:
      case 0x45: {
        auto n = count(256);
        if (!n) return fail(err::format);
        Component c;
        std::uint8_t e = 0;
        if (!component(c, e)) return fail(e);
        if (c.width != Width::Bit) return fail(err::format);
        if (c.index + *n > area_list()[c.area].size) return fail(err::address);
        if (command == 0x45) {
          std::string v = r.text(*n);
          if (r.short_ || r.at != r.end) return fail(err::format);
          for (char ch : v) {
            if (ch != '0' && ch != '1') return fail(err::value);
          }
          for (std::uint32_t i = 0; i < *n; ++i) m.set(c.area, c.index + i, v[i] == '1' ? 1 : 0);
          return a;
        }
        if (r.at != r.end) return fail(err::format);
        for (std::uint32_t i = 0; i < *n; ++i) {
          bool on = command == 0x43 ? disabled_.count({c.area, c.index + i}) > 0 : (m.get(c.area, c.index + i) & 1) != 0;
          a.data.push_back(on ? '1' : '0');
        }
        return a;
      }
      case 0x46:
      case 0x47: {
        auto n = count(kMaxWords);
        if (!n) return fail(err::format);
        Component c;
        std::uint8_t e = 0;
        if (!component(c, e)) return fail(e);
        if (c.width == Width::Bit) return fail(err::format);
        if (*n * words(c) > kMaxWords) return fail(err::format);
        std::vector<Component> run{c};
        for (std::uint32_t i = 1; i < *n; ++i) run.push_back(next(run.back()));
        if (static_cast<std::uint64_t>(run.back().index) + points(c) > area_list()[c.area].size) return fail(err::address);
        if (command == 0x47) {
          std::vector<std::uint64_t> values;
          for (std::size_t i = 0; i < run.size(); ++i) values.push_back(r.hex(value_chars(c)));
          if (r.short_ || r.at != r.end) return fail(err::format);
          if (r.bad) return fail(err::value);
          for (std::size_t i = 0; i < run.size(); ++i) write_component(m, run[i], values[i]);
          return a;
        }
        if (r.at != r.end) return fail(err::format);
        for (const auto& x : run) a.data += hex_text(read_component(m, x), static_cast<int>(value_chars(x)));
        return a;
      }
      case 0x48:
      case 0x49: {
        const bool write = command == 0x49;
        auto n = count(write ? kMaxWriteWords : kMaxWords);
        if (!n) return fail(err::format);
        std::vector<Component> list;
        std::vector<std::uint64_t> values;
        std::uint32_t total = 0;
        for (std::uint32_t i = 0; i < *n; ++i) {
          Component c;
          std::uint8_t e = 0;
          if (!component(c, e)) return fail(e);
          total += words(c);
          if (write) {
            std::uint64_t v = r.hex(value_chars(c));
            if (r.short_) return fail(err::format);
            if (r.bad || (c.width == Width::Bit && v > 1)) return fail(err::value);
            values.push_back(v);
          }
          list.push_back(c);
        }
        if (r.at != r.end || total > (write ? kMaxWriteWords : kMaxWords)) return fail(err::format);
        for (std::size_t i = 0; i < list.size(); ++i) {
          if (write) write_component(m, list[i], values[i]);
          else a.data += hex_text(read_component(m, list[i]), static_cast<int>(value_chars(list[i])));
        }
        return a;
      }
      case 0x4E:
        a.data = r.rest();
        return a;
      default:
        return fail(err::format);
    }
  }

  ServerConfig cfg_;
  bool run_ = true;
  std::set<std::pair<std::size_t, std::uint32_t>> disabled_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  std::uint32_t station = 1;
};

struct Step : protocol::Request {
  std::uint32_t command = 0x46;
  std::string data;
  // what the answer's data hold: a value of each width, in order
  std::vector<Width> reads;
  bool raw = false;
  bool text = false;  // the data as the message (loopback, status)
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg), cutter_(make_cutter()) {}

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "FATEK");
      return std::nullopt;
    }
    std::string body = hex_text(cfg_.station, 2) + hex_text(step->command, 2) + step->data;
    Bytes out{STX};
    out.insert(out.end(), body.begin(), body.end());
    std::string sum = checksum(out, out.size());
    out.insert(out.end(), sum.begin(), sum.end());
    out.push_back(ETX);
    return out;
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
  void on_frame(const Bytes& f) {
    if (f[0] != STX) {
      log(LogKind::Info, {}, tr("{0} bytes that are not a {1} frame; discarded", f.size(), "FATEK"));
      return;
    }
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
    const std::size_t etx = f.size() - 1;
    if (etx < 7) {
      r.message = tr("not a {0} answer", "FATEK");
      return;
    }
    if (checksum(f, etx - 2) != std::string(f.begin() + static_cast<std::ptrdiff_t>(etx - 2), f.begin() + static_cast<std::ptrdiff_t>(etx))) {
      r.message = tr("the checksum does not match the answer");
      return;
    }
    Reader rd{f, 1, etx - 2};
    auto station = static_cast<std::uint32_t>(rd.hex(2));
    auto command = static_cast<std::uint32_t>(rd.hex(2));
    if (station != cfg_.station) {
      r.message = tr("the answer is from station {0}, expected {1}", station, cfg_.station);
      return;
    }
    if (command != step.command) {
      r.message = tr("the answer is for {0}, expected {1}", hex_text(command, 2), hex_text(step.command, 2));
      return;
    }
    if (step.command == 0x4E) {
      r.status = protocol::Status::Ok;
      r.message = rd.rest();
      return;
    }
    auto error = static_cast<std::uint32_t>(rd.hex(1));
    if (rd.short_ || rd.bad) {
      r.message = tr("not a {0} answer", "FATEK");
      return;
    }
    if (error != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = error;
      r.message = error_text(error);
      return;
    }
    r.status = protocol::Status::Ok;
    if (step.raw || step.text) {
      r.message = rd.rest();
      return;
    }
    for (Width w : step.reads) r.values.push_back(rd.hex(w == Width::Bit ? 1 : w == Width::Word ? 4 : 8));
    if (rd.short_ || rd.bad || rd.at != rd.end) {
      r.status = protocol::Status::Error;
      r.values = nlohmann::json::array();
      r.message = tr("not a {0} answer", "FATEK");
    }
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_;
};

// ---------------------------------------------------------------------------------------------
// The protocol

Component component_of(const YAML::Node& n, const std::string& what) {
  std::string t = text(n, what);
  bool fits = true;
  auto c = parse_component(t, false, fits);
  if (!c || !fits) fail(n, "\"{0}\" is not a FATEK component (X10, Y0, M100, R12, D100, WM8, DR10, RT5)", t);
  return *c;
}

std::uint64_t value_of(const nlohmann::json& x, Width w, const YAML::Node& n) {
  if (!x.is_number_integer() && !x.is_number_unsigned()) fail(n, "{0} must be a whole number", "value");
  const long long v = x.get<long long>();
  long long lo = 0, hi = 1;
  if (w == Width::Word) lo = -32768, hi = 65535;
  if (w == Width::DWord) lo = -2147483648LL, hi = 4294967295LL;
  if (v < lo || v > hi) fail(n, "{0} must be {1}..{2}", "value", lo, hi);
  return static_cast<std::uint64_t>(v) & (w == Width::DWord ? 0xFFFFFFFFull : w == Width::Word ? 0xFFFFull : 1ull);
}

class FatekProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "fatek"; }
  std::string title() const override { return "FATEK FBs"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"serial", "tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"station"}; }
  std::vector<std::string> server_keys() const override { return {"station"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("station", tr("Station"), 0, 254, "1")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("station", tr("Station"), 1, 254, tr("any"))};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["station"]) o->station = static_cast<std::uint32_t>(integer_in(root["station"], "station", 0, 254));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap() && node["station"]) o->station = static_cast<std::uint32_t>(integer_in(node["station"], "station", 1, 254));
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "X") return tr("Input relay");
    if (n == "Y") return tr("Output relay");
    if (n == "M") return tr("Internal relay");
    if (n == "S") return tr("Step relay");
    if (n == "T") return tr("Timer contact");
    if (n == "C") return tr("Counter contact");
    if (n == "RT") return tr("Timer current value");
    if (n == "RC") return tr("Counter current value");
    if (n == "R") return tr("Data register");
    if (n == "D") return tr("Data register (D)");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "status") return tr("Read the PLC status");
    if (n == "run_stop") return tr("Run / stop");
    if (n == "control") return tr("Control a discrete");
    if (n == "read_enable") return tr("Read enable / disable");
    if (n == "read_discretes") return tr("Read discretes");
    if (n == "write_discretes") return tr("Write discretes");
    if (n == "read_registers") return tr("Read registers");
    if (n == "write_registers") return tr("Write registers");
    if (n == "mixed_read") return tr("Mixed read");
    if (n == "mixed_write") return tr("Mixed write");
    if (n == "loopback") return tr("Loopback test");
    if (n == "detail_status") return tr("Read the detailed status");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override {
    std::vector<protocol::AreaInfo> out;
    for (const auto& a : area_list()) out.push_back({a.name, a.bit ? protocol::ValueType::Bool : protocol::ValueType::UInt, a.size});
    return out;
  }

  // { read: R12, count: 3 } | { read: X10, count: 6 } (discretes) | { read: [R1, Y9, DWM0] } (mixed) |
  // { write: Y0, values: [1, 0, 0, 1] } | { write: R12, values: [...] } | { write: [Y0, WM8], values: [1, 0x5555] } |
  // { control: X16, action: disable | enable | set | reset } | { read_enable: Y10, count: 7 } |
  // { command: status | run | stop | detail_status } | { loopback: "ABCDEFG" } |
  // { raw: "4603R00012" } (command and data as text; the answer's data is the message)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    static const char* kKinds = "read, write, control, read_enable, command, loopback, raw";
    if (!n.IsMap()) fail(n, "request must be a map: {0}", kKinds);
    check_keys(n, {"read", "write", "count", "value", "values", "control", "action", "read_enable", "command", "loopback", "raw"});
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      std::string t = text(n["raw"], "raw");
      if (t.size() < 2 || hex_digit(static_cast<std::uint8_t>(t[0])) < 0 || hex_digit(static_cast<std::uint8_t>(t[1])) < 0)
        fail(n["raw"], "raw is the command and data as text (\"4603R00012\")");
      step->command = static_cast<std::uint32_t>(std::stoul(t.substr(0, 2), nullptr, 16));
      step->data = t.substr(2);
      step->raw = true;
      return step;
    }
    if (n["loopback"]) {
      step->command = 0x4E;
      step->data = text(n["loopback"], "loopback");
      return step;
    }
    if (n["command"]) {
      std::string c = text(n["command"], "command");
      if (c == "status") step->command = 0x40, step->text = true;
      else if (c == "detail_status") step->command = 0x53, step->text = true;
      else if (c == "run") step->command = 0x41, step->data = "1";
      else if (c == "stop") step->command = 0x41, step->data = "0";
      else fail(n["command"], "command is status, detail_status, run or stop");
      return step;
    }
    if (n["control"]) {
      Component c = component_of(n["control"], "control");
      if (c.width != Width::Bit) fail(n["control"], "{0} takes a discrete (X16)", "control");
      if (!n["action"]) fail(n, "control needs action: disable, enable, set or reset");
      std::string a = text(n["action"], "action");
      const char* code = a == "disable" ? "1" : a == "enable" ? "2" : a == "set" ? "3" : a == "reset" ? "4" : nullptr;
      if (!code) fail(n["action"], "action is disable, enable, set or reset");
      step->command = 0x42;
      step->data = std::string(code) + format_component(c);
      return step;
    }
    auto count_of = [&](std::uint32_t max) {
      return static_cast<std::uint32_t>(n["count"] ? integer_in(n["count"], "count", 1, max) : 1);
    };
    if (n["read_enable"]) {
      Component c = component_of(n["read_enable"], "read_enable");
      if (c.width != Width::Bit) fail(n["read_enable"], "{0} takes a discrete (X16)", "read_enable");
      std::uint32_t k = count_of(256);
      step->command = 0x43;
      step->data = hex_text(k & 0xFF, 2) + format_component(c);
      step->reads.assign(k, Width::Bit);
      return step;
    }
    const bool rd = static_cast<bool>(n["read"]);
    const char* what = rd ? "read" : "write";
    const YAML::Node target = n[what];
    if (!target) fail(n, "request must be a map: {0}", kKinds);
    std::vector<nlohmann::json> vals;
    YAML::Node vnode;
    if (!rd) {
      vnode = n["values"] ? n["values"] : n["value"];
      if (!vnode) fail(n, "write needs value or values");
      vals = number_list(vnode);
    }
    if (target.IsSequence()) {  // mixed
      if (n["count"]) fail(n["count"], "count is used with one component");
      std::vector<Component> list;
      std::uint32_t total = 0;
      for (const auto& x : target) {
        list.push_back(component_of(x, what));
        total += words(list.back());
      }
      const std::uint32_t max = rd ? kMaxWords : kMaxWriteWords;
      if (list.empty() || total > max) fail(target, "a mixed request takes 1..{0} words", max);
      step->command = rd ? 0x48 : 0x49;
      step->data = hex_text(list.size(), 2);
      if (!rd && vals.size() != list.size()) fail(vnode, "write has {0} components and {1} values", list.size(), vals.size());
      for (std::size_t i = 0; i < list.size(); ++i) {
        step->data += format_component(list[i]);
        if (rd) step->reads.push_back(list[i].width);
        else step->data += hex_text(value_of(vals[i], list[i].width, vnode), static_cast<int>(value_chars(list[i])));
      }
      return step;
    }
    Component c = component_of(target, what);
    if (c.width == Width::Bit) {
      std::uint32_t k = rd ? count_of(256) : static_cast<std::uint32_t>(vals.size());
      if (k == 0 || k > 256) fail(rd ? target : vnode, "a request takes 1..{0} discretes", 256);
      if (c.index + k > area_list()[c.area].size) fail(target, "\"{0}\" and {1} after it do not fit in the device", format_component(c), k - 1);
      step->command = rd ? 0x44 : 0x45;
      step->data = hex_text(k & 0xFF, 2) + format_component(c);
      if (rd) {
        step->reads.assign(k, Width::Bit);
      } else {
        for (const auto& x : vals) step->data += value_of(x, Width::Bit, vnode) ? "1" : "0";
      }
      return step;
    }
    const std::uint32_t max = kMaxWords / words(c);
    std::uint32_t k = rd ? count_of(max) : static_cast<std::uint32_t>(vals.size());
    if (k == 0 || k > max) fail(rd ? target : vnode, "a request takes 1..{0} registers", max);
    Component last = c;
    for (std::uint32_t i = 1; i < k; ++i) last = next(last);
    if (static_cast<std::uint64_t>(last.index) + points(c) > area_list()[c.area].size)
      fail(target, "\"{0}\" and {1} after it do not fit in the device", format_component(c), k - 1);
    step->command = rd ? 0x46 : 0x47;
    step->data = hex_text(k, 2) + format_component(c);
    if (rd) {
      step->reads.assign(k, c.width);
    } else {
      for (const auto& x : vals) step->data += hex_text(value_of(x, c.width, vnode), static_cast<int>(value_chars(c)));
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<FatekProtocol>(); }

}  // namespace sekimori::fatek
