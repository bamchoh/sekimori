// KEYENCE KV host link (上位リンク): text commands over TCP or UDP (port 8501), built on the
// protocol SDK (protocol/server_base.hpp, protocol/frame_cutter.hpp, protocol/request_client.hpp).
//
//   request:  "RD DM100.S" CR          response: "+00100" CR LF
//             "RDS DM100 3" CR                   "00100 00200 00300" CR LF
//             "WR DM100 5" CR / "WRS DM100 2 5 6" CR / "ST R000" CR / "RS R000" CR ...   "OK" CR LF
//   errors:   "E0" (device number), "E1" (command), "E4" (write protected) CR LF
//
// Devices: relays R, MR, LR, CR are written channel + bit (R1015 = channel 10, bit 15); B, VB, W
// are hex; DM, EM, FM, ZF, TM, CM, VM, Z are decimal. Data formats: .U (16-bit unsigned, 5
// digits), .S (16-bit signed, +/- and 5 digits), .D (32-bit unsigned, 10 digits), .L (32-bit
// signed), .H (16-bit hex, 4 digits); a bit device without a format is one bit (0 / 1).
#include "protocol.hpp"

#include <cstdio>

#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::keyence_kv {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 8501;
constexpr std::size_t kMaxLine = 8192;
constexpr std::uint32_t kMaxWords = 1000;  // RDS / WRS, 16-bit formats (32-bit: half)

// Commands, numbered for fault rules' `function:`.
struct Command {
  const char* name;
  std::uint32_t code;
};
const Command kCommands[] = {{"RD", 1},  {"RDS", 2}, {"WR", 3}, {"WRS", 4},  {"ST", 5},  {"RS", 6},
                             {"STS", 7}, {"RSS", 8}, {"?K", 9}, {"?M", 10}, {"?E", 11}, {"ER", 12}};

std::optional<std::uint32_t> command_code(const std::string& name) {
  for (const auto& c : kCommands) {
    if (name == c.name) return c.code;
  }
  return std::nullopt;
}

// ---------------------------------------------------------------------------------------------
// Devices

enum class Numbering { Relay, Decimal, Hex };

struct Device {
  const char* name;
  bool bit;
  Numbering numbering;
  std::uint32_t first;  // the first number (Z starts at 1)
  std::uint32_t size;   // points (a relay device: channels * 16)
};

// KV-8000 / 7000 ranges.
const std::vector<Device>& devices() {
  static const std::vector<Device> list = {
      {"R", true, Numbering::Relay, 0, 2000 * 16},   {"B", true, Numbering::Hex, 0, 0x8000},
      {"MR", true, Numbering::Relay, 0, 4000 * 16},  {"LR", true, Numbering::Relay, 0, 1000 * 16},
      {"CR", true, Numbering::Relay, 0, 80 * 16},    {"VB", true, Numbering::Hex, 0, 0xFA00},
      {"DM", false, Numbering::Decimal, 0, 65535},   {"EM", false, Numbering::Decimal, 0, 65535},
      {"FM", false, Numbering::Decimal, 0, 32768},   {"ZF", false, Numbering::Decimal, 0, 524288},
      {"W", false, Numbering::Hex, 0, 0x8000},       {"TM", false, Numbering::Decimal, 0, 512},
      {"CM", false, Numbering::Decimal, 0, 7600},    {"VM", false, Numbering::Decimal, 0, 589824},
      {"Z", false, Numbering::Decimal, 1, 12},
  };
  return list;
}

std::vector<protocol::AreaInfo> memory_areas() {
  std::vector<protocol::AreaInfo> out;
  for (const auto& d : devices()) out.push_back({d.name, d.bit ? protocol::ValueType::Bool : protocol::ValueType::UInt, d.size});
  return out;
}

enum class Format { None, U, S, D, L, H };

struct Address {
  std::size_t device = 0;
  std::uint32_t index = 0;  // in the area (Z1 is 0; R1015 is 10 * 16 + 15)
  Format format = Format::None;
};

std::string upper(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

// "DM100.S", "R1015", "W1F.H". nullopt when it is not a device of ours.
std::optional<Address> parse_address(const std::string& input) {
  std::string s = upper(input);
  Address a;
  auto dot = s.find('.');
  if (dot != std::string::npos) {
    std::string f = s.substr(dot + 1);
    s.resize(dot);
    if (f == "U") a.format = Format::U;
    else if (f == "S") a.format = Format::S;
    else if (f == "D") a.format = Format::D;
    else if (f == "L") a.format = Format::L;
    else if (f == "H") a.format = Format::H;
    else return std::nullopt;
  }
  const auto& devs = devices();
  std::optional<std::size_t> best;
  for (std::size_t i = 0; i < devs.size(); ++i) {
    std::string name = devs[i].name;
    if (s.rfind(name, 0) != 0 || s.size() == name.size()) continue;
    if (best && std::string(devs[*best].name).size() >= name.size()) continue;
    best = i;
  }
  if (!best) return std::nullopt;
  const Device& d = devs[*best];
  std::string num = s.substr(std::string(d.name).size());
  const char* digits = d.numbering == Numbering::Hex ? "0123456789ABCDEF" : "0123456789";
  if (num.empty() || num.size() > 7 || num.find_first_not_of(digits) != std::string::npos) return std::nullopt;
  std::uint32_t n = static_cast<std::uint32_t>(std::stoul(num, nullptr, d.numbering == Numbering::Hex ? 16 : 10));
  if (d.numbering == Numbering::Relay) {
    if (n % 100 > 15) return std::nullopt;
    n = n / 100 * 16 + n % 100;
  }
  if (n < d.first || n - d.first >= d.size) return std::nullopt;
  a.device = *best;
  a.index = n - d.first;
  return a;
}

std::string format_address(const Address& a) {
  const Device& d = devices()[a.device];
  char buf[16];
  switch (d.numbering) {
    case Numbering::Relay: std::snprintf(buf, sizeof buf, "%u%02u", a.index / 16, a.index % 16); break;
    case Numbering::Hex: std::snprintf(buf, sizeof buf, "%X", a.index); break;
    case Numbering::Decimal: std::snprintf(buf, sizeof buf, "%u", a.index + d.first); break;
  }
  std::string out = std::string(d.name) + buf;
  // Relay numbers below channel 1 still read well without the leading channel: R015 -> "R15".
  return out;
}

const char* format_suffix(Format f) {
  switch (f) {
    case Format::U: return ".U";
    case Format::S: return ".S";
    case Format::D: return ".D";
    case Format::L: return ".L";
    case Format::H: return ".H";
    default: return "";
  }
}

// The format a read uses: a bit device without one reads bits; a word device reads .U.
Format effective(const Address& a) {
  if (a.format != Format::None) return a.format;
  return devices()[a.device].bit ? Format::None : Format::U;
}
bool is_double(Format f) { return f == Format::D || f == Format::L; }
// Points one value of this format takes in the area.
std::uint32_t points_of(const Address& a, Format f) {
  std::uint32_t words = is_double(f) ? 2 : 1;
  if (f == Format::None) return 1;
  return devices()[a.device].bit ? words * 16 : words;
}

std::string format_value(Format f, std::uint64_t v) {
  char buf[24];
  switch (f) {
    case Format::None: std::snprintf(buf, sizeof buf, "%u", static_cast<unsigned>(v & 1)); break;
    case Format::U: std::snprintf(buf, sizeof buf, "%05u", static_cast<unsigned>(v & 0xFFFF)); break;
    case Format::S: {
      auto s = static_cast<std::int16_t>(v & 0xFFFF);
      std::snprintf(buf, sizeof buf, "%c%05d", s < 0 ? '-' : '+', s < 0 ? -static_cast<int>(s) : static_cast<int>(s));
      break;
    }
    case Format::D: std::snprintf(buf, sizeof buf, "%010lu", static_cast<unsigned long>(v & 0xFFFFFFFF)); break;
    case Format::L: {
      auto s = static_cast<std::int32_t>(v & 0xFFFFFFFF);
      long long m = s < 0 ? -static_cast<long long>(s) : s;
      std::snprintf(buf, sizeof buf, "%c%010lld", s < 0 ? '-' : '+', m);
      break;
    }
    case Format::H: std::snprintf(buf, sizeof buf, "%04X", static_cast<unsigned>(v & 0xFFFF)); break;
  }
  return buf;
}

// A value in a command or a response, in its format. nullopt when it does not read or fit.
std::optional<std::uint64_t> parse_value(Format f, const std::string& t) {
  if (t.empty()) return std::nullopt;
  try {
    std::size_t used = 0;
    if (f == Format::H) {
      unsigned long v = std::stoul(t, &used, 16);
      if (used != t.size() || t[0] == '-' || t[0] == '+' || v > 0xFFFF) return std::nullopt;
      return v;
    }
    long long v = std::stoll(t, &used, 10);
    if (used != t.size()) return std::nullopt;
    switch (f) {
      case Format::None: if (v != 0 && v != 1) return std::nullopt; return static_cast<std::uint64_t>(v);
      case Format::U: if (v < 0 || v > 65535) return std::nullopt; break;
      case Format::S: if (v < -32768 || v > 32767) return std::nullopt; break;
      case Format::D: if (v < 0 || v > 4294967295LL) return std::nullopt; break;
      case Format::L: if (v < -2147483648LL || v > 2147483647LL) return std::nullopt; break;
      default: break;
    }
    return static_cast<std::uint64_t>(v) & (is_double(f) ? 0xFFFFFFFFull : 0xFFFFull);
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::vector<std::string> split_words(const std::string& line) {
  std::vector<std::string> out;
  std::string w;
  for (char c : line) {
    if (c == ' ') {
      if (!w.empty()) out.push_back(w);
      w.clear();
    } else {
      w.push_back(c);
    }
  }
  if (!w.empty()) out.push_back(w);
  return out;
}

// A line of text: up to CR (requests) or CR LF (responses); a bare LF ends one too.
protocol::FrameCutter make_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    for (std::size_t i = 0; i < b.size(); ++i) {
      if (b[i] == '\n') return protocol::Measured::frame(i + 1);
      if (b[i] == '\r') {
        if (i + 1 < b.size() && b[i + 1] == '\n') return protocol::Measured::frame(i + 2);
        return protocol::Measured::frame(i + 1);
      }
    }
    if (b.size() > kMaxLine) return protocol::Measured::bad(tr("a line of {0} bytes without an end; discarded", b.size()));
    return protocol::Measured::need_more();
  });
}

std::string line_text(const Bytes& frame) {
  std::string s(frame.begin(), frame.end());
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
  return s;
}

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::string model_code = "55";
};

// The value of one point / word / double word at a (in its format).
std::uint64_t get_value(const protocol::Memory& m, const Address& a, Format f, std::uint32_t at) {
  const Device& d = devices()[a.device];
  auto word = [&](std::uint32_t i) -> std::uint64_t {
    if (!d.bit) return static_cast<std::uint64_t>(m.get(a.device, i)) & 0xFFFF;
    std::uint64_t w = 0;
    for (std::uint32_t b = 0; b < 16; ++b) w |= (static_cast<std::uint64_t>(m.get(a.device, i + b)) & 1) << b;
    return w;
  };
  if (f == Format::None) return static_cast<std::uint64_t>(m.get(a.device, at)) & 1;
  std::uint32_t step = d.bit ? 16 : 1;
  std::uint64_t v = word(at);
  if (is_double(f)) v |= word(at + step) << 16;
  return v;
}

void set_value(protocol::Memory& m, const Address& a, Format f, std::uint32_t at, std::uint64_t v) {
  const Device& d = devices()[a.device];
  auto word = [&](std::uint32_t i, std::uint64_t w) {
    if (!d.bit) {
      m.set(a.device, i, static_cast<std::int64_t>(w & 0xFFFF));
      return;
    }
    for (std::uint32_t b = 0; b < 16; ++b) m.set(a.device, i + b, static_cast<std::int64_t>((w >> b) & 1));
  };
  if (f == Format::None) {
    m.set(a.device, at, static_cast<std::int64_t>(v & 1));
    return;
  }
  std::uint32_t step = d.bit ? 16 : 1;
  word(at, v & 0xFFFF);
  if (is_double(f)) word(at + step, (v >> 16) & 0xFFFF);
}

struct Answer {
  std::string text;          // the response line without CR LF
  FaultRequest fault;        // what fault rules match against
};

Answer process(protocol::Memory& m, const ServerConfig& cfg, const std::string& line) {
  Answer ans;
  auto words = split_words(line);
  auto e0 = [&] { ans.text = "E0"; return ans; };
  auto e1 = [&] { ans.text = "E1"; return ans; };
  if (words.empty()) return e1();
  std::string name = upper(words[0]);
  auto code = command_code(name);
  if (!code) return e1();
  ans.fault.function = *code;
  if (name == "?K") return words.size() == 1 ? (ans.text = cfg.model_code, ans) : e1();
  if (name == "?M") return words.size() == 1 ? (ans.text = "1", ans) : e1();  // RUN
  if (name == "?E") return words.size() == 1 ? (ans.text = "000", ans) : e1();
  if (name == "ER") return words.size() == 1 ? (ans.text = "OK", ans) : e1();
  if (words.size() < 2) return e1();
  auto a = parse_address(words[1]);
  if (!a) return e0();
  const Device& d = devices()[a->device];
  Format f = effective(*a);
  ans.fault.area = d.name;
  ans.fault.address = a->index;
  // How many values, and where the values start in the words.
  std::uint32_t count = 1;
  std::size_t values_at = 2;
  bool consecutive = name == "RDS" || name == "WRS" || name == "STS" || name == "RSS";
  if (consecutive) {
    if (words.size() < 3) return e1();
    auto n = parse_value(Format::D, words[2]);
    std::uint32_t limit = is_double(f) ? kMaxWords / 2 : kMaxWords;
    if (!n || *n == 0 || *n > limit) return e0();
    count = static_cast<std::uint32_t>(*n);
    values_at = 3;
  }
  if (name == "ST" || name == "RS" || name == "STS" || name == "RSS") {
    if (!d.bit || a->format != Format::None) return e0();
    f = Format::None;
  }
  std::uint32_t step = points_of(*a, f);
  if (static_cast<std::uint64_t>(a->index) + static_cast<std::uint64_t>(count) * step > d.size) return e0();
  ans.fault.count = count * step;
  std::lock_guard lock(m.mutex());
  if (name == "RD" || name == "RDS") {
    if (words.size() != values_at) return e1();
    for (std::uint32_t i = 0; i < count; ++i) {
      if (i) ans.text += ' ';
      ans.text += format_value(f, get_value(m, *a, f, a->index + i * step));
    }
    return ans;
  }
  if (name == "WR" || name == "WRS") {
    if (words.size() != values_at + count) return e1();
    std::vector<std::uint64_t> values;
    for (std::uint32_t i = 0; i < count; ++i) {
      auto v = parse_value(f, words[values_at + i]);
      if (!v) return e1();
      values.push_back(*v);
    }
    for (std::uint32_t i = 0; i < count; ++i) set_value(m, *a, f, a->index + i * step, values[i]);
    ans.text = "OK";
    return ans;
  }
  // ST / RS / STS / RSS
  if (words.size() != values_at) return e1();
  for (std::uint32_t i = 0; i < count; ++i) m.set(a->device, a->index + i, name[0] == 'S' ? 1 : 0);
  ans.text = "OK";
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
    if (line.empty()) return;  // the LF after a CR that came in its own packet
    Answer ans = process(memory(), cfg_, line);
    auto rule = select_fault(s, ans.fault);
    protocol::ResponseFaults faults;
    // Any error the PLC can give: E0..E9.
    faults.exception = [&](std::uint32_t c) { ans.text = "E" + std::to_string(c % 10); };
    faults.edit(rule);
    std::string text = ans.text + "\r\n";
    reply(s, Bytes(text.begin(), text.end()), rule);
  }

  ServerConfig cfg_;
};

// ---------------------------------------------------------------------------------------------
// Client

// A step's `request:` as the line to send, and how to read its answer.
struct Step : protocol::Request {
  std::string line;
  enum class Reads { Ok, Values, Text } reads = Reads::Ok;
  Format format = Format::None;
  std::uint32_t count = 1;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms) : RequestClient(io, std::move(ch), timeout_ms) {}

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "KEYENCE KV");
      return std::nullopt;
    }
    std::string text = step->line + "\r";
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
    if (text.size() == 2 && text[0] == 'E' && std::isdigit(static_cast<unsigned char>(text[1]))) {
      r.status = protocol::Status::Exception;
      r.exc_code = static_cast<std::uint32_t>(text[1] - '0');
      r.message = error_text(r.exc_code);
      complete(std::move(r));
      return;
    }
    switch (step.reads) {
      case Step::Reads::Ok:
        if (text == "OK") r.status = protocol::Status::Ok;
        else r.message = tr("expected OK, got \"{0}\"", text);
        break;
      case Step::Reads::Text:
        r.status = protocol::Status::Ok;
        r.message = text;
        if (auto v = parse_value(Format::D, text)) r.values.push_back(*v);
        break;
      case Step::Reads::Values: {
        auto words = split_words(text);
        if (words.size() != step.count) {
          r.message = tr("the response has {0} values, expected {1}", words.size(), step.count);
          break;
        }
        bool good = true;
        for (const auto& w : words) {
          auto v = parse_value(step.format, w);
          if (!v) {
            good = false;
            r.message = tr("\"{0}\" is not a value of the requested format", w);
            break;
          }
          if (step.format == Format::S) r.values.push_back(static_cast<std::int16_t>(*v));
          else if (step.format == Format::L) r.values.push_back(static_cast<std::int32_t>(*v));
          else r.values.push_back(*v);
        }
        if (good) r.status = protocol::Status::Ok;
        break;
      }
    }
    complete(std::move(r));
  }

  static std::string error_text(std::uint32_t code) {
    switch (code) {
      case 0: return tr("E0 device number error");
      case 1: return tr("E1 command error");
      case 4: return tr("E4 write protected");
      default: return tr("error E{0}", code);
    }
  }

  protocol::FrameCutter cutter_ = make_cutter();
};

// ---------------------------------------------------------------------------------------------
// The protocol

Format parse_format(const YAML::Node& n) {
  std::string f = upper(text(n, "format"));
  if (!f.empty() && f[0] == '.') f.erase(0, 1);
  if (f == "U") return Format::U;
  if (f == "S") return Format::S;
  if (f == "D") return Format::D;
  if (f == "L") return Format::L;
  if (f == "H") return Format::H;
  fail(n, "format must be U, S, D, L or H");
}

Address device_of(const YAML::Node& n, const char* key) {
  auto a = parse_address(text(n, key));
  if (!a || a->format != Format::None) fail(n, "\"{0}\" is not a KV device (DM100, R1015, W1F, ...); give the format with format:", n.Scalar());
  return *a;
}

class KeyenceKvProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "keyence-kv"; }
  std::string title() const override { return "KEYENCE KV"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {}; }
  std::vector<std::string> server_keys() const override { return {"model_code"}; }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::text_field("model_code", tr("Model code"), "55")};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node&) const override { return std::make_shared<protocol::Options>(); }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap() && node["model_code"]) {
      o->model_code = text(node["model_code"], "model_code");
      if (o->model_code.empty() || o->model_code.size() > 8) fail(node["model_code"], "model_code is 1..8 characters (\"55\")");
    }
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "R") return tr("Relay");
    if (n == "B") return tr("Link relay");
    if (n == "MR") return tr("Internal auxiliary relay");
    if (n == "LR") return tr("Latch relay");
    if (n == "CR") return tr("Control relay");
    if (n == "VB") return tr("Work relay");
    if (n == "DM") return tr("Data memory");
    if (n == "EM") return tr("Extended data memory");
    if (n == "FM") return tr("File register");
    if (n == "ZF") return tr("File register (serial numbers)");
    if (n == "W") return tr("Link register");
    if (n == "TM") return tr("Temporary data memory");
    if (n == "CM") return tr("Control memory");
    if (n == "VM") return tr("Work memory");
    if (n == "Z") return tr("Index register");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "RD") return tr("Read");
    if (n == "RDS") return tr("Read consecutive");
    if (n == "WR") return tr("Write");
    if (n == "WRS") return tr("Write consecutive");
    if (n == "ST") return tr("Set");
    if (n == "RS") return tr("Reset");
    if (n == "STS") return tr("Set consecutive");
    if (n == "RSS") return tr("Reset consecutive");
    if (n == "?K") return tr("Read the model");
    if (n == "?M") return tr("Read the operating mode");
    if (n == "?E") return tr("Read the error number");
    if (n == "ER") return tr("Clear the error");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  // request: { read: DM100, count: 3, format: S } | { write: DM100, values: [1, 2], format: U }
  //        | { set: R1000, count: 2 } | { reset: R1000 } | { command: "?K" } | { raw: "RD DM0" }
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: {0}", "read, write, set, reset, command, raw");
    check_keys(n, {"read", "write", "set", "reset", "count", "format", "value", "values", "command", "raw"});
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      step->line = text(n["raw"], "raw");
      if (step->line.empty()) fail(n["raw"], "raw is the command line to send (\"RD DM0\")");
      step->reads = Step::Reads::Text;
      return step;
    }
    if (n["command"]) {
      std::string c = upper(text(n["command"], "command"));
      if (c != "?K" && c != "?M" && c != "?E" && c != "ER") fail(n["command"], "command is ?K, ?M, ?E or ER");
      step->line = c;
      step->reads = c == "ER" ? Step::Reads::Ok : Step::Reads::Text;
      return step;
    }
    std::uint32_t count = 1;
    bool has_count = static_cast<bool>(n["count"]);
    if (has_count) count = static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, kMaxWords));
    if (n["read"] || n["write"]) {
      const bool read = static_cast<bool>(n["read"]);
      Address a = device_of(read ? n["read"] : n["write"], read ? "read" : "write");
      if (n["format"]) a.format = parse_format(n["format"]);
      Format f = effective(a);
      std::string dev = format_address(a) + format_suffix(a.format);
      if (read) {
        step->format = f;
        step->count = count;
        step->reads = Step::Reads::Values;
        step->line = count > 1 || has_count ? "RDS " + dev + " " + std::to_string(count) : "RD " + dev;
        return step;
      }
      const YAML::Node v = n["values"] ? n["values"] : n["value"];
      if (!v) fail(n, "write needs value or values");
      std::vector<std::string> values;
      auto add = [&](const YAML::Node& x) {
        std::string t = text(x, "value");
        if (!parse_value(f, t)) fail(x, "{0} is not a value for format {1}", t, std::string(format_suffix(f)).empty() ? "bit" : format_suffix(f));
        values.push_back(t);
      };
      if (v.IsSequence()) {
        for (const auto& x : v) add(x);
      } else {
        add(v);
      }
      if (values.empty() || values.size() > kMaxWords) fail(v, "{0} must be {1}..{2}", "values", 1, kMaxWords);
      if (values.size() == 1 && !n["values"]) {
        step->line = "WR " + dev + " " + values[0];
      } else {
        step->line = "WRS " + dev + " " + std::to_string(values.size());
        for (const auto& x : values) step->line += " " + x;
      }
      return step;
    }
    if (n["set"] || n["reset"]) {
      const bool set = static_cast<bool>(n["set"]);
      Address a = device_of(set ? n["set"] : n["reset"], set ? "set" : "reset");
      std::string dev = format_address(a);
      step->line = count > 1 || has_count ? std::string(set ? "STS " : "RSS ") + dev + " " + std::to_string(count)
                                          : std::string(set ? "ST " : "RS ") + dev;
      return step;
    }
    fail(n, "request must be a map: {0}", "read, write, set, reset, command, raw");
  }

  std::optional<std::uint32_t> parse_function(const std::string& text) const override { return command_code(upper(text)); }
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
  bool supports(FaultAction a) const override { return protocol::supports_fault(a, {FaultAction::Exception}); }

  std::shared_ptr<protocol::Server> create_server(asio::io_context& io, protocol::ServerSettings s) const override {
    return std::make_shared<Server>(io, std::move(s));
  }
  std::shared_ptr<protocol::Client> create_client(asio::io_context& io, transport::ChannelPtr main,
                                                  protocol::ClientSettings s) const override {
    auto c = std::make_shared<Client>(io, std::move(main), s.timeout_ms);
    c->start();
    return c;
  }
};

}  // namespace

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<KeyenceKvProtocol>(); }

}  // namespace sekimori::keyence_kv
