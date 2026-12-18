// Panasonic MEWTOCOL-COM: ASCII command frames over TCP, UDP or a serial line, built on the
// protocol SDK (protocol/server_base.hpp, protocol/frame_cutter.hpp, protocol/request_client.hpp).
//
//   command:  "%" station(2) "#" text BCC(2) CR       e.g. "%01#RDD0040000401" BCC CR
//   answer:   "%" station(2) "$" code(2) data BCC CR   e.g. "%01$RD64000000" BCC CR
//   error:    "%" station(2) "!" error(2) BCC CR
//
// BCC is the XOR of every character from the header to the end of the text, as two hex digits;
// a command may send "**" instead. Station 01..99, "EE" (any) or "FF" (everyone; no answer). The
// header may also be "<" (longer frames); the answer uses the command's. Words are 4 hex digits,
// the low byte first (0x0064 is "6400").
//
// Commands: RCS / RCP / RCC (read one contact, up to 8 contacts, contact words), WCS / WCP / WCC
// (write them), RD / WD (data areas DT, LD, FL), RT (the PLC's status). Contacts X, Y, R, L are
// numbered word (3 decimal digits) and bit (1 hex digit): R010F; T and C are 4 decimal digits.
// Data addresses are 5 decimal digits. Not done: multi-frame answers ("&"), the index registers,
// timer / counter set and elapsed values (RS, WS, RK, WK), monitoring (MC, MD, MG), system registers.
#include "protocol.hpp"

#include <cstdio>

#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::mewtocol {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 9094;
constexpr std::size_t kMaxFrame = 2048;
constexpr std::uint32_t kMaxWords = 1000;  // RD / WD / RCC / WCC in one command
constexpr std::uint32_t kMaxPoints = 8;    // RCP / WCP

// Commands, numbered for fault rules' `function:`.
struct Command {
  const char* name;
  std::uint32_t code;
};
const Command kCommands[] = {{"RCS", 1}, {"RCP", 2}, {"RCC", 3}, {"WCS", 4}, {"WCP", 5},
                             {"WCC", 6}, {"RD", 7},  {"WD", 8},  {"RT", 9}};

std::optional<std::uint32_t> command_code(const std::string& name) {
  for (const auto& c : kCommands) {
    if (name == c.name) return c.code;
  }
  return std::nullopt;
}

namespace err {
constexpr std::uint32_t bcc = 0x40;
constexpr std::uint32_t format = 0x41;
constexpr std::uint32_t not_supported = 0x42;
constexpr std::uint32_t data = 0x61;  // a number past its area, a wrong code letter or digit
}  // namespace err

// ---------------------------------------------------------------------------------------------
// Areas

enum class Kind { Contact, Timer, Data };

struct Device {
  const char* area;  // the area's name ("DT")
  char code;         // the letter on the wire ('D')
  Kind kind;
  std::uint32_t size;  // points (contacts) or words
};

// The largest numbers the commands can write: contacts 999F, timers / counters 9999, data 99999.
const std::vector<Device>& devices() {
  static const std::vector<Device> list = {
      {"X", 'X', Kind::Contact, 1000 * 16}, {"Y", 'Y', Kind::Contact, 1000 * 16},
      {"R", 'R', Kind::Contact, 1000 * 16}, {"L", 'L', Kind::Contact, 1000 * 16},
      {"T", 'T', Kind::Timer, 10000},       {"C", 'C', Kind::Timer, 10000},
      {"DT", 'D', Kind::Data, 100000},      {"LD", 'L', Kind::Data, 100000},
      {"FL", 'F', Kind::Data, 100000},
  };
  return list;
}

std::vector<protocol::AreaInfo> memory_areas() {
  std::vector<protocol::AreaInfo> out;
  for (const auto& d : devices()) {
    out.push_back({d.area, d.kind == Kind::Data ? protocol::ValueType::UInt : protocol::ValueType::Bool, d.size});
  }
  return out;
}

// The device of a code letter: contacts (X Y R L T C) or data (D L F).
std::optional<std::size_t> device_of_code(char code, bool data) {
  const auto& devs = devices();
  for (std::size_t i = 0; i < devs.size(); ++i) {
    if (devs[i].code == code && (devs[i].kind == Kind::Data) == data) return i;
  }
  return std::nullopt;
}

std::optional<std::uint32_t> decimal(const std::string& s) {
  if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
  return static_cast<std::uint32_t>(std::stoul(s));
}

int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// A contact number on the wire: "010F" (X Y R L: word and bit) or "0005" (T, C).
std::optional<std::uint32_t> wire_contact(const Device& d, const std::string& s) {
  if (s.size() != 4) return std::nullopt;
  if (d.kind == Kind::Timer) return decimal(s);
  auto word = decimal(s.substr(0, 3));
  int bit = hex_digit(s[3]);
  if (!word || bit < 0) return std::nullopt;
  return *word * 16 + static_cast<std::uint32_t>(bit);
}

std::string contact_wire(const Device& d, std::uint32_t index) {
  char buf[16];
  if (d.kind == Kind::Timer) std::snprintf(buf, sizeof buf, "%04u", index);
  else std::snprintf(buf, sizeof buf, "%03u%X", index / 16, index % 16);
  return buf;
}

std::string word_hex(std::uint16_t w) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "%02X%02X", w & 0xFF, w >> 8);  // the low byte first
  return buf;
}

std::optional<std::uint16_t> hex_word(const std::string& s, std::size_t at) {
  if (at + 4 > s.size()) return std::nullopt;
  int d[4];
  for (int i = 0; i < 4; ++i) {
    d[i] = hex_digit(s[at + i]);
    if (d[i] < 0) return std::nullopt;
  }
  return static_cast<std::uint16_t>((d[0] << 4 | d[1]) | (d[2] << 4 | d[3]) << 8);
}

std::string bcc(const std::string& s) {
  unsigned x = 0;
  for (unsigned char c : s) x ^= c;
  char buf[4];
  std::snprintf(buf, sizeof buf, "%02X", x & 0xFF);
  return buf;
}

// A frame is a line up to CR.
protocol::FrameCutter make_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    for (std::size_t i = 0; i < b.size(); ++i) {
      if (b[i] == '\r') return protocol::Measured::frame(i + 1);
    }
    if (b.size() > kMaxFrame) return protocol::Measured::bad(tr("a line of {0} bytes without an end; discarded", b.size()));
    return protocol::Measured::need_more();
  });
}

std::string line_text(const Bytes& frame) {
  std::string s(frame.begin(), frame.end());
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
  // Bytes before the header (a LF after the last answer, noise) are not part of the frame.
  auto h = s.find_last_of("%<");
  return h == std::string::npos ? s : s.substr(h);
}

std::optional<std::uint32_t> station_number(const std::string& st) {
  if (st == "EE") return 0xEE;
  if (st == "FF") return 0xFF;
  return decimal(st);
}

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::optional<std::uint32_t> unit;  // the station number (unset: answer any)
  std::string model_code = "20";      // the RT answer's first field
};

struct Answer {
  std::string code;   // "RD"; empty for an error
  std::string data;   // after the code
  std::uint32_t error = 0;
  FaultRequest fault;
};

// The text after "#". Reads and changes m.
Answer process(protocol::Memory& m, const ServerConfig& cfg, const std::string& t) {
  Answer ans;
  auto fail_with = [&](std::uint32_t e) {
    ans.error = e;
    ans.code.clear();
    ans.data.clear();
    return ans;
  };
  std::string name = t.substr(0, t.rfind("RT", 0) == 0 || t.rfind("RD", 0) == 0 || t.rfind("WD", 0) == 0 ? 2 : 3);
  auto code = command_code(name);
  if (!code) return fail_with(err::not_supported);
  ans.fault.function = *code;
  ans.code = name.substr(0, 2);
  const std::string rest = t.substr(name.size());
  const auto& devs = devices();
  std::lock_guard lock(m.mutex());

  if (name == "RT") {
    if (!rest.empty()) return fail_with(err::format);
    // model, version, program capacity, mode (R9020.. : RUN), link, error flags, self-diagnosis
    ans.data = cfg.model_code + "15" + "32" + "01" + "00" + "00" + "0000";
    return ans;
  }
  if (name == "RCS" || name == "WCS") {
    const std::size_t want = name == "RCS" ? 5 : 6;
    if (rest.size() != want) return fail_with(err::format);
    auto d = device_of_code(rest[0], false);
    if (!d) return fail_with(err::data);
    auto n = wire_contact(devs[*d], rest.substr(1, 4));
    if (!n || *n >= devs[*d].size) return fail_with(err::data);
    ans.fault.area = devs[*d].area;
    ans.fault.address = *n;
    if (name == "RCS") {
      ans.data = m.get(*d, *n) ? "1" : "0";
    } else {
      if (rest[5] != '0' && rest[5] != '1') return fail_with(err::data);
      m.set(*d, *n, rest[5] == '1' ? 1 : 0);
    }
    return ans;
  }
  if (name == "RCP" || name == "WCP") {
    const std::size_t item = name == "RCP" ? 5 : 6;
    if (rest.empty()) return fail_with(err::format);
    auto count = decimal(rest.substr(0, 1));
    if (!count || *count == 0 || *count > kMaxPoints) return fail_with(err::data);
    if (rest.size() != 1 + *count * item) return fail_with(err::format);
    std::vector<std::pair<std::size_t, std::uint32_t>> points;
    for (std::uint32_t i = 0; i < *count; ++i) {
      std::string p = rest.substr(1 + i * item, item);
      auto d = device_of_code(p[0], false);
      if (!d) return fail_with(err::data);
      auto n = wire_contact(devs[*d], p.substr(1, 4));
      if (!n || *n >= devs[*d].size) return fail_with(err::data);
      if (name == "WCP" && p[5] != '0' && p[5] != '1') return fail_with(err::data);
      points.emplace_back(*d, *n);
    }
    ans.fault.area = devs[points[0].first].area;
    ans.fault.address = points[0].second;
    ans.fault.count = *count;
    for (std::uint32_t i = 0; i < *count; ++i) {
      if (name == "RCP") ans.data += m.get(points[i].first, points[i].second) ? '1' : '0';
      else m.set(points[i].first, points[i].second, rest[1 + i * item + 5] == '1' ? 1 : 0);
    }
    return ans;
  }
  // RCC / WCC (contact words), RD / WD (data words)
  const bool data = name == "RD" || name == "WD";
  const std::size_t digits = data ? 5 : 4;
  if (rest.size() < 1 + 2 * digits) return fail_with(err::format);
  auto d = device_of_code(rest[0], data);
  if (!d || devs[*d].kind == Kind::Timer) return fail_with(err::data);
  auto first = decimal(rest.substr(1, digits));
  auto last = decimal(rest.substr(1 + digits, digits));
  if (!first || !last || *last < *first) return fail_with(err::data);
  const std::uint32_t count = *last - *first + 1;
  const std::uint32_t step = data ? 1 : 16;
  if (count > kMaxWords || static_cast<std::uint64_t>(*last + 1) * step > devs[*d].size) return fail_with(err::data);
  ans.fault.area = devs[*d].area;
  ans.fault.address = *first * step;
  ans.fault.count = count * step;
  auto get_word = [&](std::uint32_t w) -> std::uint16_t {
    if (data) return static_cast<std::uint16_t>(m.get(*d, w));
    std::uint16_t v = 0;
    for (std::uint32_t b = 0; b < 16; ++b) v |= static_cast<std::uint16_t>((m.get(*d, w * 16 + b) & 1) << b);
    return v;
  };
  auto set_word = [&](std::uint32_t w, std::uint16_t v) {
    if (data) {
      m.set(*d, w, v);
      return;
    }
    for (std::uint32_t b = 0; b < 16; ++b) m.set(*d, w * 16 + b, (v >> b) & 1);
  };
  const std::size_t values_at = 1 + 2 * digits;
  if (name[0] == 'R') {
    if (rest.size() != values_at) return fail_with(err::format);
    for (std::uint32_t i = 0; i < count; ++i) ans.data += word_hex(get_word(*first + i));
    return ans;
  }
  if (rest.size() != values_at + 4 * count) return fail_with(err::format);
  std::vector<std::uint16_t> values;
  for (std::uint32_t i = 0; i < count; ++i) {
    auto v = hex_word(rest, values_at + 4 * i);
    if (!v) return fail_with(err::data);
    values.push_back(*v);
  }
  for (std::uint32_t i = 0; i < count; ++i) set_word(*first + i, values[i]);
  return ans;
}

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
    for (auto& frame : frames(s, s->cutter, data)) on_frame(s, frame);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& frame) {
    std::string line = line_text(frame);
    if (line.empty()) return;
    if (line.size() < 4 || (line[0] != '%' && line[0] != '<')) {
      info(s, tr("not a MEWTOCOL command; discarded"));
      return;
    }
    const std::string header(1, line[0]);
    std::string station = line.substr(1, 2);
    auto number = station_number(station);
    if (!number) {
      info(s, tr("station \"{0}\" is not a number; discarded", station));
      return;
    }
    if (cfg_.unit && *number != *cfg_.unit && *number != 0xEE && *number != 0xFF) {
      info(s, tr("unit {0} is not ours, no response", *number));
      return;
    }
    Answer ans;
    if (line.size() < 6 || line[3] != '#') {
      ans.error = err::format;
    } else {
      std::string body = line.substr(0, line.size() - 2);
      std::string check = line.substr(line.size() - 2);
      if (check != "**" && check != bcc(body)) {
        ans.error = err::bcc;
      } else {
        ans = process(memory(), cfg_, body.substr(4));
      }
    }
    ans.fault.unit = *number;
    auto rule = select_fault(s, ans.fault);
    if (*number == 0xFF) return;  // a message to every station gets no answer

    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      ans.error = c & 0xFF;
      ans.code.clear();
      ans.data.clear();
    };
    faults.wrong_unit = [&] {
      char buf[4];
      std::snprintf(buf, sizeof buf, "%02u", (*number == 0xEE ? 1 : *number + 1) % 100);
      station = buf;
    };
    faults.wrong_function = [&] {
      if (!ans.code.empty()) ans.code[0] = ans.code[0] == 'R' ? 'W' : 'R';
    };
    faults.edit(rule);
    std::string text = header + station;
    if (ans.error || ans.code.empty()) {
      char buf[4];
      std::snprintf(buf, sizeof buf, "%02X", ans.error & 0xFF);
      text += std::string("!") + buf;
    } else {
      text += "$" + ans.code + ans.data;
    }
    text += bcc(text);
    Bytes out(text.begin(), text.end());
    out.push_back('\r');
    faults.bad_checksum = [](Bytes& b) {
      // the second BCC digit, one off
      char& c = reinterpret_cast<char&>(b[b.size() - 2]);
      c = c == '0' ? '1' : '0';
    };
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  ServerConfig cfg_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  std::uint32_t unit = 1;
};

struct Step : protocol::Request {
  std::string text;  // after the station: "#RDD0000000001"; raw: the whole frame without CR
  bool raw = false;
  enum class Reads { Ok, Words, Contacts, Status } reads = Reads::Ok;
  std::string code;  // the answer's code ("RD")
  std::uint32_t count = 0;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg) {
    char buf[4];
    std::snprintf(buf, sizeof buf, "%02u", cfg_.unit);
    station_ = cfg_.unit == 0xEE ? "EE" : buf;
  }

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "MEWTOCOL");
      return std::nullopt;
    }
    std::string text = step->raw ? step->text : "%" + station_ + step->text;
    if (!step->raw) text += bcc(text);
    text += "\r";
    return Bytes(text.begin(), text.end());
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
    std::string text = line_text(frame);
    if (text.empty()) return;
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;
    r.response = frame;
    r.message = check(step, text, r);
    complete(std::move(r));
  }

  // Fills r from the answer; returns the message.
  std::string check(const Step& step, const std::string& text, protocol::Result& r) {
    if (text.size() < 6 || (text[0] != '%' && text[0] != '<')) return tr("not a MEWTOCOL answer: \"{0}\"", text);
    const std::string body = text.substr(0, text.size() - 2);
    if (text.substr(text.size() - 2) != bcc(body)) return tr("the BCC {0} does not match the answer ({1})", text.substr(text.size() - 2), bcc(body));
    const std::string station = text.substr(1, 2);
    if (!step.raw && station_ != "EE" && station != station_) return tr("the answer is from station {0}, expected {1}", station, station_);
    if (body.back() == '&') return tr("answers in several frames are not supported");
    if (text[3] == '!') {
      auto e = hex_word(body.substr(4, 2) + "00", 0);
      if (body.size() != 6 || !e) return tr("not a MEWTOCOL answer: \"{0}\"", text);
      r.status = protocol::Status::Exception;
      r.exc_code = *e;
      return error_text(r.exc_code);
    }
    if (text[3] != '$') return tr("not a MEWTOCOL answer: \"{0}\"", text);
    if (step.raw) {
      r.status = protocol::Status::Ok;
      return body.substr(4);
    }
    if (body.substr(4, 2) != step.code) return tr("the answer is for {0}, expected {1}", body.substr(4, 2), step.code);
    const std::string data = body.substr(6);
    switch (step.reads) {
      case Step::Reads::Ok:
        if (!data.empty()) return tr("unexpected data after {0}: \"{1}\"", step.code, data);
        break;
      case Step::Reads::Contacts:
        if (data.size() != step.count || data.find_first_not_of("01") != std::string::npos) {
          return tr("the answer has \"{0}\", expected {1} contacts (0 or 1)", data, step.count);
        }
        for (char c : data) r.values.push_back(c - '0');
        break;
      case Step::Reads::Words:
        if (data.size() != 4 * step.count) return tr("the answer has {0} characters of data, expected {1}", data.size(), 4 * step.count);
        for (std::uint32_t i = 0; i < step.count; ++i) {
          auto w = hex_word(data, 4 * i);
          if (!w) return tr("\"{0}\" is not a hex word", data.substr(4 * i, 4));
          r.values.push_back(*w);
        }
        break;
      case Step::Reads::Status: {
        // model, version, program capacity, mode, link, error flags (2 each), self-diagnosis (4)
        if (data.size() != 16) return tr("the answer has {0} characters of data, expected {1}", data.size(), 16);
        for (std::size_t i = 0; i < 12; i += 2) {
          int hi = hex_digit(data[i]), lo = hex_digit(data[i + 1]);
          if (hi < 0 || lo < 0) return tr("\"{0}\" is not a hex word", data.substr(i, 2));
          // model, version and capacity are decimal: their digits read as written
          r.values.push_back(i < 6 ? hi * 10 + lo : hi * 16 + lo);
        }
        auto diag = hex_word(data, 12);  // the low byte first, like data
        if (!diag) return tr("\"{0}\" is not a hex word", data.substr(12, 4));
        r.values.push_back(*diag);
        break;
      }
    }
    r.status = protocol::Status::Ok;
    return {};
  }

  static std::string error_text(std::uint32_t code) {
    switch (code) {
      case 0x40: return tr("error 40: BCC error");
      case 0x41: return tr("error 41: format error");
      case 0x42: return tr("error 42: command not supported");
      case 0x60: return tr("error 60: parameter error");
      case 0x61: return tr("error 61: data error");
      case 0x63: return tr("error 63: mode error");
      default: return tr("error {0}", hex_byte(code));
    }
  }
  static std::string hex_byte(std::uint32_t v) {
    char buf[4];
    std::snprintf(buf, sizeof buf, "%02X", v & 0xFF);
    return buf;
  }

  ClientConfig cfg_;
  std::string station_;
  protocol::FrameCutter cutter_ = make_cutter();
};

// ---------------------------------------------------------------------------------------------
// The protocol

std::string upper(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

// A name in YAML: "DT100", "R10F", "X1F", "T5", or a contact word "WR10".
struct Name {
  std::size_t device = 0;
  std::uint32_t number = 0;  // the point, the word of contacts (W..), or the data word
  bool word = false;         // WX / WY / WR / WL
};

std::optional<Name> parse_name(const std::string& input) {
  std::string s = upper(input);
  const auto& devs = devices();
  Name n;
  if (s.size() > 2 && s[0] == 'W' && std::string("XYRL").find(s[1]) != std::string::npos) {
    n.word = true;
    s.erase(0, 1);
  }
  std::optional<std::size_t> best;
  for (std::size_t i = 0; i < devs.size(); ++i) {
    std::string a = devs[i].area;
    if (s.rfind(a, 0) != 0 || s.size() == a.size()) continue;
    if (best && std::string(devs[*best].area).size() >= a.size()) continue;
    best = i;
  }
  if (!best) return std::nullopt;
  const Device& d = devs[*best];
  std::string num = s.substr(std::string(d.area).size());
  if (num.size() > 6) return std::nullopt;
  if (n.word && d.kind != Kind::Contact) return std::nullopt;
  if (d.kind == Kind::Contact && !n.word) {
    int bit = hex_digit(num.back());
    std::string w = num.substr(0, num.size() - 1);
    auto word = w.empty() ? std::optional<std::uint32_t>(0) : decimal(w);
    if (bit < 0 || !word) return std::nullopt;
    n.number = *word * 16 + static_cast<std::uint32_t>(bit);
  } else {
    auto v = decimal(num);
    if (!v) return std::nullopt;
    n.number = *v;
  }
  const std::uint32_t limit = n.word ? d.size / 16 : d.size;
  if (n.number >= limit) return std::nullopt;
  n.device = *best;
  return n;
}

Name name_of(const YAML::Node& n, const std::string& what) {
  auto x = parse_name(text(n, what));
  if (!x) fail(n, "\"{0}\" is not a MEWTOCOL device (DT100, R10F, X1F, T5, WR10, ...)", n.Scalar());
  return *x;
}

std::string number_text(std::uint32_t v, int digits) {
  char buf[12];
  std::snprintf(buf, sizeof buf, "%0*u", digits, v);
  return buf;
}

class MewtocolProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "mewtocol"; }
  std::string title() const override { return "Panasonic MEWTOCOL"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"tcp", "udp", "serial"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"unit"}; }
  std::vector<std::string> server_keys() const override { return {"unit", "model_code"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("unit", tr("Station"), 1, 99, "1")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("unit", tr("Station"), 1, 99, tr("any")),
      protocol::text_field("model_code", tr("Model code"), "20")};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["unit"]) o->unit = static_cast<std::uint32_t>(integer_in(root["unit"], "unit", 1, 99));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (!node || !node.IsMap()) return o;
    if (node["unit"]) o->unit = static_cast<std::uint32_t>(integer_in(node["unit"], "unit", 1, 99));
    if (node["model_code"]) {
      o->model_code = text(node["model_code"], "model_code");
      if (o->model_code.size() != 2 || !decimal(o->model_code)) fail(node["model_code"], "model_code is 2 decimal digits (\"20\")");
    }
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "X") return tr("External input");
    if (n == "Y") return tr("External output");
    if (n == "R") return tr("Internal relay");
    if (n == "L") return tr("Link relay");
    if (n == "T") return tr("Timer contact");
    if (n == "C") return tr("Counter contact");
    if (n == "DT") return tr("Data register");
    if (n == "LD") return tr("Link register");
    if (n == "FL") return tr("File register");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "RCS") return tr("Read a contact");
    if (n == "RCP") return tr("Read contacts (several)");
    if (n == "RCC") return tr("Read contacts (words)");
    if (n == "WCS") return tr("Write a contact");
    if (n == "WCP") return tr("Write contacts (several)");
    if (n == "WCC") return tr("Write contacts (words)");
    if (n == "RD") return tr("Read data area");
    if (n == "WD") return tr("Write data area");
    if (n == "RT") return tr("Read the PLC status");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  // request: { read: DT100, count: 3 } | { read: R10F } | { read: [R0, X1F, T5] } | { read: WR10, count: 2 }
  //        | { write: DT100, values: [1, 2] } | { write: R10F, value: 1 } | { write: { R0: 1, Y5: 0 } }
  //        | { write: WR10, values: [0x00FF] } | { command: status } | { raw: "%01#RT**" }
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: {0}", "read, write, command, raw");
    check_keys(n, {"read", "write", "count", "value", "values", "command", "raw"});
    auto step = std::make_shared<Step>();
    const auto& devs = devices();
    if (n["raw"]) {
      step->text = text(n["raw"], "raw");
      if (step->text.empty() || (step->text[0] != '%' && step->text[0] != '<')) {
        fail(n["raw"], "raw is the whole frame without CR (\"%01#RT**\")");
      }
      step->raw = true;
      return step;
    }
    if (n["command"]) {
      if (text(n["command"], "command") != "status") fail(n["command"], "command is status");
      step->text = "#RT";
      step->code = "RT";
      step->reads = Step::Reads::Status;
      return step;
    }
    const bool has_count = static_cast<bool>(n["count"]);
    const std::uint32_t count = has_count ? static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, kMaxWords)) : 1;
    if (n["read"] && n["read"].IsSequence()) {
      const auto& list = n["read"];
      if (list.size() == 0 || list.size() > kMaxPoints) fail(list, "{0} must be {1}..{2}", "read", 1, kMaxPoints);
      step->text = "#RCP" + std::to_string(list.size());
      for (const auto& x : list) {
        Name a = name_of(x, "read");
        if (a.word || devs[a.device].kind == Kind::Data) fail(x, "a list reads contacts (R0, X1F, T5)");
        step->text += devs[a.device].code + contact_wire(devs[a.device], a.number);
      }
      step->code = "RC";
      step->reads = Step::Reads::Contacts;
      step->count = static_cast<std::uint32_t>(list.size());
      return step;
    }
    if (n["write"] && n["write"].IsMap()) {
      const auto& map = n["write"];
      if (map.size() == 0 || map.size() > kMaxPoints) fail(map, "{0} must be {1}..{2}", "write", 1, kMaxPoints);
      step->text = "#WCP" + std::to_string(map.size());
      for (const auto& kv : map) {
        Name a = name_of(kv.first, "write");
        if (a.word || devs[a.device].kind == Kind::Data) fail(kv.first, "a map writes contacts (R0: 1)");
        auto v = integer_in(kv.second, "value", 0, 1);
        step->text += devs[a.device].code + contact_wire(devs[a.device], a.number) + (v ? "1" : "0");
      }
      step->code = "WC";
      return step;
    }
    if (n["read"] || n["write"]) {
      const bool read = static_cast<bool>(n["read"]);
      Name a = name_of(read ? n["read"] : n["write"], read ? "read" : "write");
      const Device& d = devs[a.device];
      std::vector<std::uint16_t> values;
      if (!read) {
        const YAML::Node v = n["values"] ? n["values"] : n["value"];
        if (!v) fail(n, "write needs value or values");
        if (d.kind != Kind::Data && !a.word) {
          if (v.IsSequence()) fail(v, "a contact takes one value (0 or 1); use a map for several");
          step->text = std::string("#WCS") + d.code + contact_wire(d, a.number) + (integer_in(v, "value", 0, 1) ? "1" : "0");
          step->code = "WC";
          return step;
        }
        if (v.IsSequence()) {
          for (const auto& x : v) values.push_back(word_value(x));
        } else {
          values.push_back(word_value(v));
        }
        if (values.empty() || values.size() > kMaxWords) fail(v, "{0} must be {1}..{2}", "values", 1, kMaxWords);
      } else if (d.kind != Kind::Data && !a.word) {
        if (has_count) fail(n["count"], "count reads words: WR10 reads the contacts R100..R10F");
        step->text = std::string("#RCS") + d.code + contact_wire(d, a.number);
        step->code = "RC";
        step->reads = Step::Reads::Contacts;
        step->count = 1;
        return step;
      }
      const std::uint32_t words = read ? count : static_cast<std::uint32_t>(values.size());
      const std::uint32_t limit = a.word ? d.size / 16 : d.size;
      if (static_cast<std::uint64_t>(a.number) + words > limit) fail(n, "{0} words from {1} go past the end", words, text(read ? n["read"] : n["write"], "device"));
      const int digits = a.word ? 4 : 5;
      std::string cmd = a.word ? (read ? "#RCC" : "#WCC") : (read ? "#RD" : "#WD");
      step->text = cmd + d.code + number_text(a.number, digits) + number_text(a.number + words - 1, digits);
      for (auto w : values) step->text += word_hex(w);
      step->code = cmd.substr(1, 2);
      step->reads = read ? Step::Reads::Words : Step::Reads::Ok;
      step->count = words;
      return step;
    }
    fail(n, "request must be a map: {0}", "read, write, command, raw");
  }

  std::optional<std::uint32_t> parse_function(const std::string& t) const override { return command_code(upper(t)); }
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
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongUnit, FaultAction::WrongFunction,
                                        FaultAction::BadChecksum});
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<MewtocolProtocol>(); }

}  // namespace sekimori::mewtocol
