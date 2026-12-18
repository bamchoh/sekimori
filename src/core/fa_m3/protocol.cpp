// Yokogawa FA-M3 personal computer link commands (ASCII), built on the protocol SDK
// (protocol/server_base.hpp, protocol/frame_cutter.hpp, protocol/request_client.hpp).
//
// Ethernet (TCP or UDP, port 12289):
//   command:  "0" cpu  command params CR LF        e.g. "01WRDD00001,02" CR LF
//   answer:   "1" cpu  "OK" data CR LF             e.g. "11OK00640000" CR LF
//   error:    "1" cpu  "ER" EC1 EC2 CR LF
// Serial (the CPU's port or a personal computer link module):
//   command:  STX station(2) cpu(2) wait(1) command params [sum(2)] ETX [CR]
//   answer:   STX station(2) cpu(2) "OK" data [sum(2)] ETX [CR];  error: ... "ER" EC1 EC2 ...
//   The sum is the low byte of the sum of the characters from the station to the last parameter,
//   as 2 hex digits ("0101ABRDX00201,16" -> B9); the sum and the CR are on or off by setting.
//
// Commands: BRD / BWR (bits from a device), BRR / BRW (random bits), WRD / WWR (words),
// WRR / WRW (random words). Devices are a name and a number, 6 characters (D00001, TP0001); a word
// command on a bit device takes 16 bits from the number. Words are 4 hex digits.
#include "protocol.hpp"

#include <cstdio>

#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::fa_m3 {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 12289;
constexpr std::size_t kMaxLine = 4096;
constexpr char kStx = 0x02;
constexpr char kEtx = 0x03;

struct Command {
  const char* name;
  std::uint32_t code;    // for fault rules' `function:` (the binary command codes)
  bool words;            // WRD...: words; BRD...: bits
  bool write;
  bool random;
  std::uint32_t max;     // points or words in one command
};
const Command kCommands[] = {
    {"BRD", 0x01, false, false, false, 256}, {"BWR", 0x02, false, true, false, 256},
    {"BRR", 0x03, false, false, true, 32},   {"BRW", 0x04, false, true, true, 32},
    {"WRD", 0x11, true, false, false, 64},   {"WWR", 0x12, true, true, false, 64},
    {"WRR", 0x14, true, false, true, 32},    {"WRW", 0x15, true, true, true, 32},
};

const Command* find_command(const std::string& name) {
  for (const auto& c : kCommands) {
    if (name == c.name) return &c;
  }
  return nullptr;
}

namespace err {
constexpr std::uint32_t cpu = 0x01;
constexpr std::uint32_t command = 0x02;
constexpr std::uint32_t device = 0x03;
constexpr std::uint32_t value = 0x04;
constexpr std::uint32_t count = 0x05;
constexpr std::uint32_t checksum = 0x42;
}  // namespace err

// ---------------------------------------------------------------------------------------------
// Devices

struct Device {
  const char* name;
  bool bit;
  std::uint32_t last;  // numbers 1..last
};

// F3SP71 / 76 ranges (B: what 6 characters can write).
const std::vector<Device>& devices() {
  static const std::vector<Device> list = {
      {"X", true, 71664},   {"Y", true, 71664},   {"I", true, 65535},   {"E", true, 4096},
      {"L", true, 78192},   {"M", true, 9984},    {"TU", true, 3072},   {"CU", true, 3072},
      {"D", false, 65535},  {"B", false, 99999},  {"R", false, 4096},   {"W", false, 78192},
      {"Z", false, 1024},   {"V", false, 256},    {"TP", false, 3072},  {"TS", false, 3072},
      {"CP", false, 3072},  {"CS", false, 3072},
  };
  return list;
}

std::vector<protocol::AreaInfo> memory_areas() {
  std::vector<protocol::AreaInfo> out;
  for (const auto& d : devices()) out.push_back({d.name, d.bit ? protocol::ValueType::Bool : protocol::ValueType::UInt, d.last});
  return out;
}

std::string upper(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

struct Address {
  std::size_t device = 0;
  std::uint32_t index = 0;  // number - 1
};

// "D00001", "D1", "TP0001". nullopt when it is not a device of ours.
std::optional<Address> parse_device(const std::string& input) {
  std::string s = upper(input);
  const auto& devs = devices();
  std::optional<std::size_t> best;
  for (std::size_t i = 0; i < devs.size(); ++i) {
    std::string n = devs[i].name;
    if (s.rfind(n, 0) != 0 || s.size() == n.size()) continue;
    if (!std::isdigit(static_cast<unsigned char>(s[n.size()]))) continue;
    if (best && std::string(devs[*best].name).size() >= n.size()) continue;
    best = i;
  }
  if (!best) return std::nullopt;
  std::string num = s.substr(std::string(devs[*best].name).size());
  if (num.size() > 6 || num.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
  std::uint32_t n = static_cast<std::uint32_t>(std::stoul(num));
  if (n == 0 || n > devs[*best].last) return std::nullopt;
  return Address{*best, n - 1};
}

// 6 characters: the name and the number with leading zeros.
std::string device_text(const Address& a) {
  std::string name = devices()[a.device].name;
  char buf[16];
  std::snprintf(buf, sizeof buf, "%0*u", static_cast<int>(6 - name.size()), a.index + 1);
  return name + buf;
}

std::string hex4(std::uint16_t w) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "%04X", w);
  return buf;
}

std::optional<std::uint16_t> parse_hex4(const std::string& s) {
  if (s.size() != 4 || s.find_first_not_of("0123456789ABCDEF") != std::string::npos) return std::nullopt;
  return static_cast<std::uint16_t>(std::stoul(s, nullptr, 16));
}

std::optional<std::uint32_t> decimal(const std::string& s) {
  if (s.empty() || s.size() > 6 || s.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
  return static_cast<std::uint32_t>(std::stoul(s));
}

std::string sum_of(const std::string& s) {
  unsigned x = 0;
  for (unsigned char c : s) x += c;
  char buf[4];
  std::snprintf(buf, sizeof buf, "%02X", x & 0xFF);
  return buf;
}

// ---------------------------------------------------------------------------------------------
// Framing, shared by the server and the client

// How frames look, from the options both sides have.
struct Link : protocol::Options {
  bool serial = false;   // `frame: serial`
  bool checksum = false; // serial: the sum is sent and checked
  bool cr = true;        // serial: CR after ETX
  std::uint32_t station = 1;
  std::uint32_t cpu = 1;
};

// The server takes a line that ends in CR LF, LF or CR; the client waits for the LF of CR LF.
protocol::FrameCutter make_cutter(const Link& link, bool server) {
  if (!link.serial) {
    return protocol::FrameCutter([server](const Bytes& b) {
      for (std::size_t i = 0; i < b.size(); ++i) {
        if (b[i] == '\n') return protocol::Measured::frame(i + 1);
        if (b[i] == '\r' && server) {
          if (i + 1 < b.size() && b[i + 1] == '\n') return protocol::Measured::frame(i + 2);
          return protocol::Measured::frame(i + 1);
        }
      }
      if (b.size() > kMaxLine) return protocol::Measured::bad(tr("a line of {0} bytes without an end; discarded", b.size()));
      return protocol::Measured::need_more();
    });
  }
  const bool cr = link.cr;
  return protocol::FrameCutter([cr](const Bytes& b) {
    for (std::size_t i = 0; i < b.size(); ++i) {
      if (b[i] != kEtx) continue;
      if (!cr) return protocol::Measured::frame(i + 1);
      if (i + 1 >= b.size()) return protocol::Measured::need_more();
      return protocol::Measured::frame(b[i + 1] == '\r' ? i + 2 : i + 1);
    }
    if (b.size() > kMaxLine) return protocol::Measured::bad(tr("a frame of {0} bytes without ETX; discarded", b.size()));
    return protocol::Measured::need_more();
  });
}

// The text inside a frame: Ethernet without CR LF; serial between STX and ETX.
std::optional<std::string> frame_text(const Link& link, const Bytes& frame) {
  std::string s(frame.begin(), frame.end());
  if (!link.serial) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
    return s;
  }
  auto etx = s.rfind(kEtx);
  auto stx = s.rfind(kStx, etx);
  if (etx == std::string::npos || stx == std::string::npos) return std::nullopt;
  return s.substr(stx + 1, etx - stx - 1);
}

std::string two(std::uint32_t v) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "%02u", v % 100);
  return buf;
}

// ---------------------------------------------------------------------------------------------
// Server

struct Answer {
  std::string data;           // after OK
  std::uint32_t error = 0;    // EC1 (0: OK)
  FaultRequest fault;
};

std::vector<std::string> tokens(const std::string& s) {
  std::vector<std::string> out;
  std::string t;
  for (char c : s) {
    if (c == ',' || c == ' ') {
      out.push_back(t);
      t.clear();
    } else {
      t.push_back(c);
    }
  }
  out.push_back(t);
  return out;
}

std::uint16_t get_word(const protocol::Memory& m, const Address& a, std::uint32_t at) {
  if (!devices()[a.device].bit) return static_cast<std::uint16_t>(m.get(a.device, at));
  std::uint16_t w = 0;
  for (std::uint32_t b = 0; b < 16; ++b) w |= static_cast<std::uint16_t>((m.get(a.device, at + b) & 1) << b);
  return w;
}

void set_word(protocol::Memory& m, const Address& a, std::uint32_t at, std::uint16_t w) {
  if (!devices()[a.device].bit) {
    m.set(a.device, at, w);
    return;
  }
  for (std::uint32_t b = 0; b < 16; ++b) m.set(a.device, at + b, (w >> b) & 1);
}

// The command and its parameters ("WRDD00001,02"). Reads and changes m.
Answer process(protocol::Memory& m, const std::string& text) {
  Answer ans;
  auto fail_with = [&](std::uint32_t e) {
    ans.error = e;
    ans.data.clear();
    return ans;
  };
  const Command* c = text.size() >= 3 ? find_command(text.substr(0, 3)) : nullptr;
  if (!c) return fail_with(err::command);
  ans.fault.function = c->code;
  auto t = tokens(text.substr(3));
  const auto& devs = devices();
  std::lock_guard lock(m.mutex());

  if (!c->random) {
    // device,count[,data]
    if (t.size() < 2) return fail_with(err::command);
    auto a = parse_device(t[0]);
    if (!a || (!c->words && !devs[a->device].bit)) return fail_with(err::device);
    auto n = decimal(t[1]);
    if (!n || *n == 0 || *n > c->max) return fail_with(err::count);
    const std::uint32_t step = c->words && devs[a->device].bit ? 16 : 1;
    if (static_cast<std::uint64_t>(a->index) + static_cast<std::uint64_t>(*n) * step > devs[a->device].last) return fail_with(err::device);
    ans.fault.area = devs[a->device].name;
    ans.fault.address = a->index;
    ans.fault.count = *n * step;
    if (!c->write) {
      if (t.size() != 2) return fail_with(err::command);
      for (std::uint32_t i = 0; i < *n; ++i) {
        if (c->words) ans.data += hex4(get_word(m, *a, a->index + i * step));
        else ans.data += m.get(a->device, a->index + i) ? '1' : '0';
      }
      return ans;
    }
    std::string data;
    for (std::size_t i = 2; i < t.size(); ++i) data += t[i];
    if (data.size() != *n * (c->words ? 4 : 1)) return fail_with(err::value);
    std::vector<std::uint16_t> values;
    for (std::uint32_t i = 0; i < *n; ++i) {
      if (c->words) {
        auto v = parse_hex4(data.substr(4 * i, 4));
        if (!v) return fail_with(err::value);
        values.push_back(*v);
      } else {
        if (data[i] != '0' && data[i] != '1') return fail_with(err::value);
        values.push_back(data[i] == '1');
      }
    }
    for (std::uint32_t i = 0; i < *n; ++i) {
      if (c->words) set_word(m, *a, a->index + i * step, values[i]);
      else m.set(a->device, a->index + i, values[i]);
    }
    return ans;
  }

  // count(2) then devices (and data): "05X00217,Y00301", "02D00001,0001,D00002,0002"
  if (t.empty() || t[0].size() < 3) return fail_with(err::command);
  auto n = decimal(t[0].substr(0, 2));
  if (!n || *n == 0 || *n > c->max) return fail_with(err::count);
  t[0].erase(0, 2);
  const std::size_t per = c->write ? 2 : 1;
  if (t.size() != *n * per) return fail_with(err::command);
  std::vector<std::pair<Address, std::uint16_t>> items;
  for (std::uint32_t i = 0; i < *n; ++i) {
    auto a = parse_device(t[i * per]);
    if (!a || (!c->words && !devs[a->device].bit)) return fail_with(err::device);
    if (c->words && devs[a->device].bit && a->index + 16 > devs[a->device].last) return fail_with(err::device);
    std::uint16_t v = 0;
    if (c->write) {
      const std::string& d = t[i * per + 1];
      if (c->words) {
        auto w = parse_hex4(d);
        if (!w) return fail_with(err::value);
        v = *w;
      } else {
        if (d != "0" && d != "1") return fail_with(err::value);
        v = d == "1";
      }
    }
    items.emplace_back(*a, v);
  }
  ans.fault.area = devs[items[0].first.device].name;
  ans.fault.address = items[0].first.index;
  ans.fault.count = *n;
  for (const auto& [a, v] : items) {
    if (c->write) {
      if (c->words) set_word(m, a, a.index, v);
      else m.set(a.device, a.index, v);
    } else if (c->words) {
      ans.data += hex4(get_word(m, a, a.index));
    } else {
      ans.data += m.get(a.device, a.index) ? '1' : '0';
    }
  }
  return ans;
}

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
    if (!s->cutter) s->cutter = make_cutter(link_, true);
    for (auto& frame : frames(s, *s->cutter, data)) on_frame(s, frame);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& frame) {
    auto text = frame_text(link_, frame);
    if (!text) {
      info(s, tr("not a {0} command; discarded", "FA-M3"));
      return;
    }
    if (text->empty()) return;  // the LF after a CR that came in its own packet
    std::string station;  // serial
    std::uint32_t cpu = 0;
    std::string body;     // command and parameters
    Answer ans;
    if (link_.serial) {
      // station(2) cpu(2) wait(1) command(3) params [sum(2)]
      if (text->size() < 8) {
        info(s, tr("not a {0} command; discarded", "FA-M3"));
        return;
      }
      station = text->substr(0, 2);
      auto st = decimal(station);
      if (!st || *st != link_.station) {
        info(s, tr("unit {0} is not ours, no response", station));
        return;
      }
      cpu = decimal(text->substr(2, 2)).value_or(0);
      std::string rest = *text;
      if (link_.checksum) {
        std::string sum = rest.substr(rest.size() - 2);
        rest.resize(rest.size() - 2);
        if (sum != sum_of(rest)) ans.error = err::checksum;
      }
      body = rest.substr(5);
    } else {
      // "0" cpu command params
      if (text->size() < 2 || (*text)[0] != '0') {
        info(s, tr("not a {0} command; discarded", "FA-M3"));
        return;
      }
      cpu = static_cast<std::uint32_t>((*text)[1] - '0');
      body = text->substr(2);
    }
    if (!ans.error) {
      if (cpu < 1 || cpu > 4) ans.error = err::cpu;
      else ans = process(memory(), body);
    }
    ans.fault.unit = link_.serial ? link_.station : cpu;
    auto rule = select_fault(s, ans.fault);

    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t code) {
      ans.error = code & 0xFF;
      ans.data.clear();
    };
    faults.wrong_unit = [&] {
      if (link_.serial) station = two(link_.station + 1);
      else cpu = cpu % 9 + 1;
    };
    faults.edit(rule);
    std::string result = ans.error ? "ER" + hex2(ans.error) + "00" : "OK" + ans.data;
    std::string out;
    if (link_.serial) {
      std::string inner = station + two(cpu) + result;
      if (link_.checksum) inner += sum_of(inner);
      out = std::string(1, kStx) + inner + kEtx + (link_.cr ? "\r" : "");
    } else {
      out = "1" + std::to_string(cpu % 10) + result + "\r\n";
    }
    Bytes bytes(out.begin(), out.end());
    const bool checksum = link_.serial && link_.checksum;
    faults.bad_checksum = [checksum, this](Bytes& b) {
      // with a sum: the sum one off; without: the last character before the end dropped
      std::size_t end = b.size() - (link_.serial ? 1 + (link_.cr ? 1 : 0) : 2);
      if (checksum) {
        char& c = reinterpret_cast<char&>(b[end - 1]);
        c = c == '0' ? '1' : '0';
      } else if (end > 0) {
        b.erase(b.begin() + static_cast<std::ptrdiff_t>(end - 1));
      }
    };
    faults.finish(rule, bytes);
    reply(s, std::move(bytes), rule);
  }

  static std::string hex2(std::uint32_t v) {
    char buf[4];
    std::snprintf(buf, sizeof buf, "%02X", v & 0xFF);
    return buf;
  }

  Link link_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct Step : protocol::Request {
  std::string text;  // command and parameters
  enum class Reads { Ok, Bits, Words, Any } reads = Reads::Ok;
  std::uint32_t count = 0;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, Link link)
      : RequestClient(io, std::move(ch), timeout_ms), link_(link), cutter_(make_cutter(link_, false)) {}

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "FA-M3");
      return std::nullopt;
    }
    std::string out;
    if (link_.serial) {
      std::string inner = two(link_.station) + two(link_.cpu) + "0" + step->text;
      if (link_.checksum) inner += sum_of(inner);
      out = std::string(1, kStx) + inner + kEtx + (link_.cr ? "\r" : "");
    } else {
      out = "0" + std::to_string(link_.cpu) + step->text + "\r\n";
    }
    return Bytes(out.begin(), out.end());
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
    auto text = frame_text(link_, frame);
    if (text && text->empty()) return;
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;
    r.response = frame;
    r.message = text ? check(step, *text, r) : tr("not a {0} answer", "FA-M3");
    complete(std::move(r));
  }

  std::string check(const Step& step, std::string text, protocol::Result& r) {
    if (link_.serial) {
      if (link_.checksum) {
        if (text.size() < 2) return tr("not a {0} answer", "FA-M3");
        std::string sum = text.substr(text.size() - 2);
        text.resize(text.size() - 2);
        if (sum != sum_of(text)) return tr("the sum {0} does not match the answer ({1})", sum, sum_of(text));
      }
      if (text.size() < 6) return tr("not a {0} answer", "FA-M3");
      if (text.substr(0, 2) != two(link_.station)) return tr("the answer is from station {0}, expected {1}", text.substr(0, 2), two(link_.station));
      if (text.substr(2, 2) != two(link_.cpu)) return tr("the answer is from CPU {0}, expected {1}", text.substr(2, 2), two(link_.cpu));
      text.erase(0, 4);
    } else {
      if (text.size() < 4 || text[0] != '1') return tr("not a {0} answer", "FA-M3");
      if (text[1] != static_cast<char>('0' + link_.cpu)) return tr("the answer is from CPU {0}, expected {1}", text.substr(1, 1), link_.cpu);
      text.erase(0, 2);
    }
    if (text.rfind("ER", 0) == 0) {
      auto ec1 = text.size() >= 4 ? parse_hex4(text.substr(2, 2) + "00") : std::nullopt;
      if (!ec1) return tr("not a {0} answer", "FA-M3");
      r.status = protocol::Status::Exception;
      r.exc_code = static_cast<std::uint32_t>(*ec1 >> 8);
      return error_text(r.exc_code, text.substr(2));
    }
    if (text.rfind("OK", 0) != 0) return tr("not a {0} answer", "FA-M3");
    const std::string data = text.substr(2);
    switch (step.reads) {
      case Step::Reads::Any:
        r.status = protocol::Status::Ok;
        return data;
      case Step::Reads::Ok:
        if (!data.empty()) return tr("unexpected data after OK: \"{0}\"", data);
        break;
      case Step::Reads::Bits:
        if (data.size() != step.count || data.find_first_not_of("01") != std::string::npos) {
          return tr("the answer has \"{0}\", expected {1} bits (0 or 1)", data, step.count);
        }
        for (char c : data) r.values.push_back(c - '0');
        break;
      case Step::Reads::Words:
        if (data.size() != 4 * step.count) return tr("the answer has {0} characters of data, expected {1}", data.size(), 4 * step.count);
        for (std::uint32_t i = 0; i < step.count; ++i) {
          auto w = parse_hex4(data.substr(4 * i, 4));
          if (!w) return tr("\"{0}\" is not a hex word", data.substr(4 * i, 4));
          r.values.push_back(*w);
        }
        break;
    }
    r.status = protocol::Status::Ok;
    return {};
  }

  static std::string error_text(std::uint32_t ec1, const std::string& codes) {
    switch (ec1) {
      case 0x01: return tr("error {0}: CPU number error", codes);
      case 0x02: return tr("error {0}: command error", codes);
      case 0x03: return tr("error {0}: device specification error", codes);
      case 0x04: return tr("error {0}: value out of range", codes);
      case 0x05: return tr("error {0}: data count out of range", codes);
      case 0x42: return tr("error {0}: checksum error", codes);
      default: return tr("error {0}", codes);
    }
  }

  Link link_;
  protocol::FrameCutter cutter_;
};

// ---------------------------------------------------------------------------------------------
// The protocol

Address device_of(const YAML::Node& n, const std::string& what) {
  auto a = parse_device(text(n, what));
  if (!a) fail(n, "\"{0}\" is not an FA-M3 device (D00001, X00201, TP0001, ...)", n.Scalar());
  return *a;
}

void parse_link(const YAML::Node& node, Link& o, bool server) {
  if (!node || !node.IsMap()) return;
  if (node["frame"]) {
    std::string f = text(node["frame"], "frame");
    if (f != "ethernet" && f != "serial") fail(node["frame"], "frame is ethernet or serial");
    o.serial = f == "serial";
  }
  if (node["checksum"]) o.checksum = node["checksum"].as<bool>();
  if (node["cr"]) o.cr = node["cr"].as<bool>();
  if (node["station"]) o.station = static_cast<std::uint32_t>(integer_in(node["station"], "station", 1, 32));
  if (!server && node["cpu"]) o.cpu = static_cast<std::uint32_t>(integer_in(node["cpu"], "cpu", 1, 4));
}

class FaM3Protocol : public protocol::Protocol {
 public:
  std::string name() const override { return "fa-m3"; }
  std::string title() const override { return "Yokogawa FA-M3"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"tcp", "udp", "serial"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"frame", "station", "cpu", "checksum", "cr"}; }
  std::vector<std::string> server_keys() const override { return {"frame", "station", "checksum", "cr"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::choice_field("frame", tr("Frame"), {{"ethernet", "Ethernet"}, {"serial", tr("Serial")}}),
      protocol::number_field("station", tr("Station"), 1, 32, "1"),
      protocol::number_field("cpu", tr("CPU"), 1, 4, "1"),
      protocol::switch_field("checksum", tr("Checksum"), false),
      protocol::switch_field("cr", tr("CR at the end"), true)};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::choice_field("frame", tr("Frame"), {{"ethernet", "Ethernet"}, {"serial", tr("Serial")}}),
      protocol::number_field("station", tr("Station"), 1, 32, "1"),
      protocol::switch_field("checksum", tr("Checksum"), false),
      protocol::switch_field("cr", tr("CR at the end"), true)};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<Link>();
    parse_link(root, *o, false);
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<Link>();
    parse_link(node, *o, true);
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "X") return tr("Input relay");
    if (n == "Y") return tr("Output relay");
    if (n == "I") return tr("Internal relay");
    if (n == "E") return tr("Shared relay");
    if (n == "L") return tr("Link relay");
    if (n == "M") return tr("Special relay");
    if (n == "TU") return tr("Timer time-up relay");
    if (n == "CU") return tr("Counter count-up relay");
    if (n == "D") return tr("Data register");
    if (n == "B") return tr("File register");
    if (n == "R") return tr("Shared register");
    if (n == "W") return tr("Link register");
    if (n == "Z") return tr("Special register");
    if (n == "V") return tr("Index register");
    if (n == "TP") return tr("Timer current value");
    if (n == "TS") return tr("Timer set value");
    if (n == "CP") return tr("Counter current value");
    if (n == "CS") return tr("Counter set value");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "BRD") return tr("Read bits");
    if (n == "BWR") return tr("Write bits");
    if (n == "BRR") return tr("Read bits at random");
    if (n == "BRW") return tr("Write bits at random");
    if (n == "WRD") return tr("Read words");
    if (n == "WWR") return tr("Write words");
    if (n == "WRR") return tr("Read words at random");
    if (n == "WRW") return tr("Write words at random");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  // request: { read: D00001, count: 3 } | { read: X00201, count: 16 } | { read: [D00001, D00010] }
  //        | { write: D00001, values: [1, 2] } | { write: Y00301, values: [1, 0] }
  //        | { write: { D00001: 5, D00010: 6 } } | { raw: "WRDD00001,01" }
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: {0}", "read, write, raw");
    check_keys(n, {"read", "write", "count", "value", "values", "units", "raw"});
    auto step = std::make_shared<Step>();
    const auto& devs = devices();
    if (n["raw"]) {
      step->text = text(n["raw"], "raw");
      if (step->text.empty()) fail(n["raw"], "raw is the command and its parameters (\"WRDD00001,01\")");
      step->reads = Step::Reads::Any;
      return step;
    }
    // units: word reads a bit device as words; a word device is always words
    bool words_wanted = false;
    if (n["units"]) {
      std::string u = text(n["units"], "units");
      if (u != "word" && u != "bit") fail(n["units"], "units is bit or word");
      words_wanted = u == "word";
    }
    auto words_of = [&](const Address& a) { return words_wanted || !devs[a.device].bit; };
    const YAML::Node target = n["read"] ? n["read"] : n["write"];
    if (!target) fail(n, "request must be a map: {0}", "read, write, raw");
    const bool read = static_cast<bool>(n["read"]);

    if (target.IsSequence() || (!read && target.IsMap())) {
      // random: a list of devices to read, a map of device: value to write
      std::vector<std::pair<Address, YAML::Node>> items;
      if (target.IsSequence()) {
        if (!read) fail(target, "write takes a map for several devices ({ D00001: 5 })");
        for (const auto& x : target) items.emplace_back(device_of(x, "read"), YAML::Node());
      } else {
        for (const auto& kv : target) items.emplace_back(device_of(kv.first, "write"), kv.second);
      }
      if (items.empty() || items.size() > 32) fail(target, "{0} must be {1}..{2}", read ? "read" : "write", 1, 32);
      const bool words = words_of(items[0].first);
      for (const auto& [a, v] : items) {
        if (words_of(a) != words) fail(target, "bit and word devices cannot be mixed (units: word reads bit devices as words)");
      }
      step->text = std::string(words ? "W" : "B") + (read ? "RR" : "RW") + two(static_cast<std::uint32_t>(items.size()));
      for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) step->text += ",";
        step->text += device_text(items[i].first);
        if (read) continue;
        if (words) {
          step->text += "," + hex4(word_value(items[i].second));
        } else {
          step->text += integer_in(items[i].second, "value", 0, 1) ? ",1" : ",0";
        }
      }
      step->reads = read ? (words ? Step::Reads::Words : Step::Reads::Bits) : Step::Reads::Ok;
      step->count = static_cast<std::uint32_t>(items.size());
      return step;
    }

    Address a = device_of(target, read ? "read" : "write");
    const bool words = words_of(a);
    const std::uint32_t max = words ? 64 : 256;
    if (read) {
      const std::uint32_t count = n["count"] ? static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, max)) : 1;
      step->text = std::string(words ? "WRD" : "BRD") + device_text(a) + "," + (words ? two(count) : number3(count));
      step->reads = words ? Step::Reads::Words : Step::Reads::Bits;
      step->count = count;
      return step;
    }
    const YAML::Node v = n["values"] ? n["values"] : n["value"];
    if (!v) fail(n, "write needs value or values");
    std::string data;
    std::uint32_t count = 0;
    auto add = [&](const YAML::Node& x) {
      if (words) {
        data += hex4(word_value(x));
      } else {
        data += integer_in(x, "value", 0, 1) ? '1' : '0';
      }
      ++count;
    };
    if (v.IsSequence()) {
      for (const auto& x : v) add(x);
    } else {
      add(v);
    }
    if (count == 0 || count > max) fail(v, "{0} must be {1}..{2}", "values", 1, max);
    step->text = std::string(words ? "WWR" : "BWR") + device_text(a) + "," + (words ? two(count) : number3(count)) + "," + data;
    return step;
  }

  std::optional<std::uint32_t> parse_function(const std::string& t) const override {
    if (const auto* c = find_command(upper(t))) return c->code;
    return std::nullopt;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (const auto& c : kCommands) out.push_back(c.name);
    return out;
  }
  std::string function_name(std::uint32_t code) const override {
    for (const auto& c : kCommands) {
      if (c.code == code) return c.name;
    }
    return std::to_string(code);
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

 private:
  static std::string number3(std::uint32_t v) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "%03u", v % 1000);
    return buf;
  }
};

}  // namespace

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<FaM3Protocol>(); }

}  // namespace sekimori::fa_m3
