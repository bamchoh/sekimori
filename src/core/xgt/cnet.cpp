// LS ELECTRIC XGT dedicated protocol on serial lines (Cnet: XGL-C22A, XGB built-in ports), or TCP /
// UDP through a serial gateway, built on the protocol SDK. Variables are xgt/device.hpp's.
//
// ASCII frames; numbers are hex text, high digit first:
//   request:  ENQ station(2) command(1) type(2) data EOT [BCC(2)]
//   response: ACK station command type data ETX [BCC]   /   NAK station command type code(4) ETX [BCC]
// Commands: R read, W write; a lowercase command (r, w) adds the BCC: the sum of every byte from
// ENQ / ACK / NAK to EOT / ETX, its low byte as 2 characters. Types: SS individual, SB continuous.
//   SS read:   blocks(2), per block name length(2) and name ("%MW100"); up to 16 of one size
//     answer:  blocks(2), per block data length(2, bytes) and the value (bit 2 chars, word 4, ...)
//   SS write:  blocks(2), per block name length, name and value;  answer: nothing
//   SB read:   name length, name, count(2) of variables;  answer: bytes(2) and the values
//              (bits: the count, one 00 / 01 each)
//   SB write:  name length, name, count, the values;  answer: nothing
// NAK codes: 0003 more than 16 blocks, 0004 a name of the wrong length, 0007 the size letter, 0011
// data error, 1132 no such device, 1232 too much data, 1234 extra data, 1332 names of different
// sizes, 1432 a value is not hex, 7132 out of the device's range.
#include <cctype>
#include <cstdio>

#include "device.hpp"
#include "i18n.hpp"
#include "protocol.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::xgt {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 10001;  // a serial gateway
constexpr std::uint8_t ENQ = 0x05, EOT = 0x04, ACK = 0x06, NAK = 0x15, ETX = 0x03;
constexpr std::size_t kMaxFrame = 1024;
constexpr std::uint32_t kMaxBlocks = 16;
constexpr std::uint32_t kMaxBytes = 120;  // the data of a continuous access

namespace nak {
constexpr std::uint16_t blocks = 0x0003;
constexpr std::uint16_t name_length = 0x0004;
constexpr std::uint16_t size = 0x0007;
constexpr std::uint16_t data = 0x0011;
constexpr std::uint16_t device = 0x1132;
constexpr std::uint16_t too_long = 0x1232;
constexpr std::uint16_t extra = 0x1234;
constexpr std::uint16_t sizes_differ = 0x1332;
constexpr std::uint16_t not_hex = 0x1432;
constexpr std::uint16_t range = 0x7132;
}  // namespace nak

struct Command {
  const char* name;
  std::uint32_t code;
};
const Command kCommands[] = {{"read", 'R'}, {"write", 'W'}};

std::string hex_text(std::uint64_t v, int chars) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%0*llX", chars, static_cast<unsigned long long>(v));
  std::string s = buf;
  return s.substr(s.size() - static_cast<std::size_t>(chars));
}

std::string nak_text(std::uint32_t code) {
  switch (code) {
    case nak::blocks: return tr("NAK 0003: more than 16 blocks");
    case nak::name_length: return tr("NAK 0004: a variable name of the wrong length");
    case nak::size: return tr("NAK 0007: the size letter is wrong");
    case nak::data: return tr("NAK 0011: the data are wrong");
    case nak::device: return tr("NAK 1132: no such device");
    case nak::too_long: return tr("NAK 1232: too much data");
    case nak::extra: return tr("NAK 1234: extra data in the frame");
    case nak::sizes_differ: return tr("NAK 1332: the variables are of different sizes");
    case nak::not_hex: return tr("NAK 1432: a value is not hex");
    case nak::range: return tr("NAK 7132: out of the device's range");
    default: return tr("NAK {0}", hex_text(code, 4));
  }
}

std::uint16_t nak_of(NameError e) {
  switch (e) {
    case NameError::None: return 0;
    case NameError::Size: return nak::size;
    case NameError::Range: return nak::range;
    case NameError::Device: return nak::device;
    case NameError::Format: return nak::data;
  }
  return nak::data;
}

int hex_digit(std::uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

std::string bcc_of(const Bytes& b, std::size_t n) {
  unsigned sum = 0;
  for (std::size_t i = 0; i < n; ++i) sum += b[i];
  return hex_text(sum & 0xFF, 2);
}

bool has_bcc(std::uint8_t command) { return command >= 'a' && command <= 'z'; }

// Cuts ENQ .. EOT [BCC] (or ACK / NAK .. ETX [BCC]); bytes before the start are a junk frame.
protocol::FrameCutter make_cutter(bool answers) {
  return protocol::FrameCutter([answers](const Bytes& b) {
    auto starts = [&](std::uint8_t c) { return answers ? (c == ACK || c == NAK) : c == ENQ; };
    if (b.empty()) return protocol::Measured::need_more();
    if (!starts(b[0])) {
      std::size_t i = 1;
      while (i < b.size() && !starts(b[i])) ++i;
      return protocol::Measured::frame(i);
    }
    const std::uint8_t end = answers ? ETX : EOT;
    for (std::size_t i = 1; i < b.size(); ++i) {
      if (b[i] != end) continue;
      std::size_t n = i + 1;
      if (b.size() > 3 && i > 3 && has_bcc(b[3])) n += 2;
      return protocol::Measured::frame(n);
    }
    if (b.size() > kMaxFrame) return protocol::Measured::bad(tr("no end of the frame in {0} bytes", b.size()));
    return protocol::Measured::need_more();
  });
}

// Reads hex text fields.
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
};

std::size_t value_chars(Size s) { return s == Size::Bit ? 2 : size_bytes(s) * 2; }

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::optional<std::uint32_t> station;  // unset: answer any
  bool hex_bits = false;
};

struct Answer {
  std::uint16_t nak = 0;
  std::string data;
  FaultRequest fault;
};

Answer process(const ServerConfig& cfg, protocol::Memory& m, char command, const std::string& type, Reader& r) {
  Answer a;
  auto fail = [&](std::uint16_t code) {
    a.nak = code;
    a.data.clear();
    return a;
  };
  if (type != "SS" && type != "SB") return fail(nak::data);
  const bool write = command == 'W';
  auto name = [&](Variable& v) -> std::uint16_t {
    std::uint64_t n = r.hex(2);
    if (r.short_ || r.bad) return nak::data;
    if (n < 4 || n > 16) return nak::name_length;
    std::string t = r.text(n);
    if (r.short_) return nak::data;
    NameError e = parse_variable(t, cfg.hex_bits, v);
    if (e != NameError::None) return nak_of(e);
    if (a.fault.area.empty()) {
      a.fault.area = std::string(1, devices()[v.device].letter);
      a.fault.address = word_of(v);
    }
    return 0;
  };
  auto value = [&](Size s, std::uint64_t& out) -> std::uint16_t {
    out = r.hex(value_chars(s));
    if (r.short_) return nak::data;
    if (r.bad || (s == Size::Bit && out > 1)) return nak::not_hex;
    return 0;
  };
  std::lock_guard lock(m.mutex());
  if (type == "SB") {
    Variable v;
    if (auto e = name(v)) return fail(e);
    std::uint64_t count = r.hex(2);
    if (r.short_ || r.bad || count == 0) return fail(nak::data);
    a.fault.count = static_cast<std::uint32_t>(count);
    if (count * size_bytes(v.size) > kMaxBytes) return fail(nak::too_long);
    Variable last = v;
    last.index += static_cast<std::uint32_t>(count - 1);
    if (parse_variable(format_variable(last, false), false, last) != NameError::None) return fail(nak::range);
    std::vector<std::uint64_t> values;
    if (write) {
      for (std::uint64_t i = 0; i < count; ++i) {
        std::uint64_t x;
        if (auto e = value(v.size, x)) return fail(e);
        values.push_back(x);
      }
    }
    if (r.at != r.end) return fail(nak::extra);
    for (std::uint64_t i = 0; i < count; ++i) {
      Variable e = v;
      e.index += static_cast<std::uint32_t>(i);
      if (write) {
        write_value(m, e, values[i]);
      } else {
        a.data += hex_text(read_value(m, e), static_cast<int>(value_chars(v.size)));
      }
    }
    if (!write) a.data = hex_text(v.size == Size::Bit ? count : count * size_bytes(v.size), 2) + a.data;
    return a;
  }
  std::uint64_t blocks = r.hex(2);
  if (r.short_ || r.bad) return fail(nak::data);
  a.fault.count = static_cast<std::uint32_t>(blocks);
  if (blocks == 0 || blocks > kMaxBlocks) return fail(nak::blocks);
  std::vector<Variable> vars;
  std::vector<std::uint64_t> values;
  for (std::uint64_t i = 0; i < blocks; ++i) {
    Variable v;
    if (auto e = name(v)) return fail(e);
    if (!vars.empty() && v.size != vars.front().size) return fail(nak::sizes_differ);
    vars.push_back(v);
    if (write) {
      std::uint64_t x;
      if (auto e = value(v.size, x)) return fail(e);
      values.push_back(x);
    }
  }
  if (r.at != r.end) return fail(nak::extra);
  if (write) {
    for (std::size_t i = 0; i < vars.size(); ++i) write_value(m, vars[i], values[i]);
    return a;
  }
  a.data = hex_text(blocks, 2);
  for (const auto& v : vars) {
    a.data += hex_text(size_bytes(v.size), 2);
    a.data += hex_text(read_value(m, v), static_cast<int>(value_chars(v.size)));
  }
  return a;
}

struct SessionState {
  protocol::FrameCutter cutter = make_cutter(false);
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
    if (f[0] != ENQ) {
      info(s, tr("{0} bytes that are not a {1} frame; discarded", f.size(), "Cnet"));
      return;
    }
    std::size_t eot = 1;
    while (f[eot] != EOT) ++eot;
    if (eot < 6) {
      info(s, tr("a frame too short for {0}; no response", "Cnet"));
      return;
    }
    Reader head{f, 1, eot};
    auto station = static_cast<std::uint32_t>(head.hex(2));
    const std::uint8_t letter = f[3];
    const bool bcc = has_bcc(letter);
    if (head.bad) {
      info(s, tr("a frame too short for {0}; no response", "Cnet"));
      return;
    }
    if (cfg_.station && station != *cfg_.station) {
      info(s, tr("station {0} is not ours, no response", station));
      return;
    }
    if (bcc && (f.size() != eot + 3 || bcc_of(f, eot + 1) != std::string(f.begin() + static_cast<std::ptrdiff_t>(eot + 1), f.end()))) {
      info(s, tr("the BCC does not match; no response"));
      return;
    }
    const char command = static_cast<char>(std::toupper(letter));
    if (command != 'R' && command != 'W') {
      info(s, tr("command {0} is not supported; no response", std::string(1, static_cast<char>(letter))));
      return;
    }
    const std::string type(f.begin() + 4, f.begin() + 6);
    Reader r{f, 6, eot};
    Answer a = process(cfg_, memory(), command, type, r);
    a.fault.function = static_cast<std::uint32_t>(command);
    a.fault.unit = station;
    auto rule = select_fault(s, a.fault);
    std::uint8_t out_letter = letter;
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      a.nak = static_cast<std::uint16_t>(c);
      a.data.clear();
    };
    faults.wrong_unit = [&] { station = (station + 1) & 0xFF; };
    faults.wrong_function = [&] { out_letter = static_cast<std::uint8_t>(out_letter + 1); };
    faults.bad_checksum = [](Bytes& out) { out.back() = static_cast<std::uint8_t>(out.back() == '0' ? '1' : '0'); };
    faults.edit(rule);
    std::string body = hex_text(station, 2);
    body.push_back(static_cast<char>(out_letter));
    body += type;
    body += a.nak ? hex_text(a.nak, 4) : a.data;
    Bytes out{a.nak ? NAK : ACK};
    out.insert(out.end(), body.begin(), body.end());
    out.push_back(ETX);
    if (bcc) {
      std::string c = bcc_of(out, out.size());
      out.insert(out.end(), c.begin(), c.end());
    }
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  ServerConfig cfg_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  std::uint32_t station = 0;
  bool sum = true;
  bool hex_bits = false;
};

struct Step : protocol::Request {
  char command = 'R';
  std::string type = "SS";
  std::string data;
  Size size = Size::Word;  // what is read
  enum class Reads { Nothing, Individual, Continuous, Raw } reads = Reads::Nothing;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg), cutter_(make_cutter(true)) {}

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "Cnet");
      return std::nullopt;
    }
    std::string body = hex_text(cfg_.station, 2);
    body.push_back(cfg_.sum ? static_cast<char>(std::tolower(step->command)) : step->command);
    body += step->type;
    body += step->data;
    Bytes out{ENQ};
    out.insert(out.end(), body.begin(), body.end());
    out.push_back(EOT);
    if (cfg_.sum) {
      std::string c = bcc_of(out, out.size());
      out.insert(out.end(), c.begin(), c.end());
    }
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
    if (f[0] != ACK && f[0] != NAK) {
      log(LogKind::Info, {}, tr("{0} bytes that are not a {1} frame; discarded", f.size(), "Cnet"));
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
    std::size_t etx = 1;
    while (etx < f.size() && f[etx] != ETX) ++etx;
    if (etx < 6) {
      r.message = tr("not a {0} answer", "Cnet");
      return;
    }
    if (has_bcc(f[3]) && (f.size() != etx + 3 || bcc_of(f, etx + 1) != std::string(f.begin() + static_cast<std::ptrdiff_t>(etx + 1), f.end()))) {
      r.message = tr("the BCC does not match the answer");
      return;
    }
    Reader rd{f, 1, etx};
    auto station = static_cast<std::uint32_t>(rd.hex(2));
    if (station != cfg_.station) {
      r.message = tr("the answer is from station {0}, expected {1}", station, cfg_.station);
      return;
    }
    const char command = static_cast<char>(std::toupper(f[3]));
    std::string type(f.begin() + 4, f.begin() + 6);
    if (command != step.command || type != step.type) {
      r.message = tr("the answer is for {0}, expected {1}", std::string(1, command) + type, std::string(1, step.command) + step.type);
      return;
    }
    rd.at = 6;
    if (f[0] == NAK) {
      auto code = static_cast<std::uint32_t>(rd.hex(4));
      r.status = protocol::Status::Exception;
      r.exc_code = code;
      r.message = nak_text(code);
      return;
    }
    auto wrong = [&] {
      r.status = protocol::Status::Error;
      r.values = nlohmann::json::array();
      r.message = tr("not a {0} answer", "Cnet");
    };
    r.status = protocol::Status::Ok;
    switch (step.reads) {
      case Step::Reads::Nothing:
        if (rd.at != etx) return wrong();
        return;
      case Step::Reads::Raw:
        r.message = std::string(f.begin() + 6, f.begin() + static_cast<std::ptrdiff_t>(etx));
        return;
      case Step::Reads::Individual: {
        std::uint64_t blocks = rd.hex(2);
        for (std::uint64_t i = 0; i < blocks; ++i) {
          std::uint64_t n = rd.hex(2);
          if (n > 8) return wrong();
          std::uint64_t v = rd.hex(step.size == Size::Bit ? 2 : n * 2);
          r.values.push_back(v);
        }
        if (rd.short_ || rd.bad || rd.at != etx) return wrong();
        return;
      }
      case Step::Reads::Continuous: {
        std::uint64_t n = rd.hex(2);
        std::uint64_t count = step.size == Size::Bit ? n : n / size_bytes(step.size);
        for (std::uint64_t i = 0; i < count; ++i) r.values.push_back(rd.hex(value_chars(step.size)));
        if (rd.short_ || rd.bad || rd.at != etx) return wrong();
        return;
      }
    }
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_;
};

// ---------------------------------------------------------------------------------------------
// The protocol

bool on_off(const YAML::Node& n, const std::string& what) {
  std::string v = text(n, what);
  if (v == "on" || v == "true") return true;
  if (v == "off" || v == "false") return false;
  fail(n, "{0} must be on or off", what);
}

bool parse_hex_bits(const YAML::Node& n) {
  std::string t = text(n, "bit_index");
  if (t == "decimal") return false;
  if (t == "hex") return true;
  fail(n, "bit_index is decimal or hex");
}

Variable variable_of(const YAML::Node& n, const std::string& t, bool hex_bits) {
  Variable v;
  if (parse_variable(t, hex_bits, v) != NameError::None) fail(n, "\"{0}\" is not an XGT variable (%MW100, %DD10, %PX12, %MB200)", t);
  return v;
}

std::string name_field(const Variable& v, bool hex_bits) {
  std::string n = format_variable(v, hex_bits);
  return hex_text(n.size(), 2) + n;
}

std::uint64_t value_of(const nlohmann::json& x, Size s, const YAML::Node& n) {
  if (!x.is_number_integer() && !x.is_number_unsigned()) fail(n, "{0} must be a whole number", "value");
  if (s == Size::LWord) return x.is_number_unsigned() ? x.get<std::uint64_t>() : static_cast<std::uint64_t>(x.get<std::int64_t>());
  const long long v = x.get<long long>();
  long long lo = 0, hi = 1;
  switch (s) {
    case Size::Bit: break;
    case Size::Byte: lo = -128, hi = 255; break;
    case Size::Word: lo = -32768, hi = 65535; break;
    case Size::DWord: lo = -2147483648LL, hi = 4294967295LL; break;
    case Size::LWord: break;
  }
  if (v < lo || v > hi) fail(n, "{0} must be {1}..{2}", "value", lo, hi);
  const int bits = static_cast<int>(size_bytes(s) * 8);
  return static_cast<std::uint64_t>(v) & ((1ull << bits) - 1);
}

class CnetProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "ls-xgt-cnet"; }
  std::string title() const override { return "LS ELECTRIC XGT (Cnet)"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"serial", "tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"station", "sum_check", "bit_index"}; }
  std::vector<std::string> server_keys() const override { return {"station", "bit_index"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("station", tr("Station"), 0, 31, "0"),
      protocol::switch_field("sum_check", tr("Sum check"), true),
      protocol::choice_field("bit_index", tr("Bit index"), {{"decimal", tr("Decimal")}, {"hex", tr("Hexadecimal")}})};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("station", tr("Station"), 0, 31, tr("any")),
      protocol::choice_field("bit_index", tr("Bit index"), {{"decimal", tr("Decimal")}, {"hex", tr("Hexadecimal")}})};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["station"]) o->station = static_cast<std::uint32_t>(integer_in(root["station"], "station", 0, 31));
    if (root["sum_check"]) o->sum = on_off(root["sum_check"], "sum_check");
    if (root["bit_index"]) o->hex_bits = parse_hex_bits(root["bit_index"]);
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (!node || !node.IsMap()) return o;
    if (node["station"]) o->station = static_cast<std::uint32_t>(integer_in(node["station"], "station", 0, 31));
    if (node["bit_index"]) o->hex_bits = parse_hex_bits(node["bit_index"]);
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "P") return tr("I/O relay");
    if (n == "M") return tr("Auxiliary relay");
    if (n == "K") return tr("Keep relay");
    if (n == "F") return tr("Special relay");
    if (n == "T") return tr("Timer");
    if (n == "C") return tr("Counter");
    if (n == "L") return tr("Link relay");
    if (n == "N") return tr("Communication data register");
    if (n == "D") return tr("Data register");
    if (n == "R") return tr("File register");
    if (n == "Z") return tr("Index register");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "read") return tr("Read");
    if (n == "write") return tr("Write");
    if (n == "status") return tr("Read the PLC status");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  // { read: "%MW100", count: 3 } | { read: ["%MW100", "%MW200"] } |
  // { write: "%MW100", values: [1, 2] } | { write: ["%MX1600", "%MX1601"], values: [1, 0] } |
  // { read_continuous: "%MW100", count: 10 } | { write_continuous: "%MW100", values: [1, 2] } |
  // { raw: "RSS0106%MW100" } (command, type and data, as text; the answer's data is the message)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options& o) const override {
    static const char* kKinds = "read, write, read_continuous, write_continuous, raw";
    if (!n.IsMap()) fail(n, "request must be a map: {0}", kKinds);
    check_keys(n, {"read", "write", "count", "value", "values", "read_continuous", "write_continuous", "raw"});
    const auto* cfg = dynamic_cast<const ClientConfig*>(&o);
    const bool hex_bits = cfg && cfg->hex_bits;
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      std::string t = text(n["raw"], "raw");
      if (t.size() < 3 || (std::toupper(t[0]) != 'R' && std::toupper(t[0]) != 'W'))
        fail(n["raw"], "raw is the command, type and data as text (\"RSS0106%MW100\")");
      step->command = static_cast<char>(std::toupper(t[0]));
      step->type = t.substr(1, 2);
      step->data = t.substr(3);
      step->reads = Step::Reads::Raw;
      return step;
    }
    auto values = [&]() {
      const YAML::Node v = n["values"] ? n["values"] : n["value"];
      if (!v) fail(n, "write needs value or values");
      return std::make_pair(number_list(v), v);
    };
    if (n["read_continuous"] || n["write_continuous"]) {
      const bool rd = static_cast<bool>(n["read_continuous"]);
      const char* what = rd ? "read_continuous" : "write_continuous";
      Variable v = variable_of(n[what], text(n[what], what), hex_bits);
      const std::uint32_t max = kMaxBytes / size_bytes(v.size);
      step->type = "SB";
      step->size = v.size;
      step->data = name_field(v, hex_bits);
      if (rd) {
        auto count = static_cast<std::uint32_t>(n["count"] ? integer_in(n["count"], "count", 1, max) : 1);
        step->data += hex_text(count, 2);
        step->reads = Step::Reads::Continuous;
      } else {
        auto [list, node] = values();
        if (list.empty() || list.size() > max) fail(node, "a request takes 1..{0} variables", max);
        step->command = 'W';
        step->data += hex_text(list.size(), 2);
        for (const auto& x : list) step->data += hex_text(value_of(x, v.size, node), static_cast<int>(value_chars(v.size)));
      }
      return step;
    }
    const bool rd = static_cast<bool>(n["read"]);
    const char* what = rd ? "read" : "write";
    const YAML::Node target = n[what];
    if (!target) fail(n, "request must be a map: {0}", kKinds);
    std::vector<Variable> vars;
    if (target.IsSequence()) {
      for (const auto& x : target) vars.push_back(variable_of(target, text(x, what), hex_bits));
    } else {
      vars.push_back(variable_of(target, text(target, what), hex_bits));
    }
    std::uint32_t count = 1;
    std::optional<std::pair<std::vector<nlohmann::json>, YAML::Node>> vals;
    if (n["count"]) {
      if (!rd) fail(n["count"], "count is used with read");
      count = static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, kMaxBlocks));
    }
    if (!rd) {
      vals = values();
      if (!target.IsSequence()) count = static_cast<std::uint32_t>(vals->first.size());
    }
    if (count > 1) {
      if (vars.size() != 1) fail(n, "count is used with one variable");
      for (std::uint32_t i = 1; i < count; ++i) {
        Variable v = vars.front();
        v.index += i;
        if (parse_variable(format_variable(v, false), false, v) != NameError::None)
          fail(target, "\"{0}\" and {1} after it do not fit in the device", format_variable(vars.front(), hex_bits), count - 1);
        vars.push_back(v);
      }
    }
    if (vars.empty() || vars.size() > kMaxBlocks) fail(target, "a request takes 1..{0} variables", kMaxBlocks);
    for (const auto& v : vars) {
      if (v.size != vars.front().size) fail(target, "the variables of one request must be one size (X, B, W, D or L)");
    }
    step->size = vars.front().size;
    step->data = hex_text(vars.size(), 2);
    if (rd) {
      for (const auto& v : vars) step->data += name_field(v, hex_bits);
      step->reads = Step::Reads::Individual;
      return step;
    }
    step->command = 'W';
    if (vals->first.size() != vars.size()) fail(vals->second, "write has {0} variables and {1} values", vars.size(), vals->first.size());
    for (std::size_t i = 0; i < vars.size(); ++i) {
      step->data += name_field(vars[i], hex_bits);
      step->data += hex_text(value_of(vals->first[i], vars[i].size, vals->second), static_cast<int>(value_chars(vars[i].size)));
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
  std::string function_name(std::uint32_t code) const override {
    for (const auto& c : kCommands) {
      if (c.code == code) return c.name;
    }
    return std::string(1, static_cast<char>(code));
  }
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

std::shared_ptr<const protocol::Protocol> make_cnet_protocol() { return std::make_shared<CnetProtocol>(); }

}  // namespace sekimori::xgt
