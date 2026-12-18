// Omron CompoWay/F: the protocol of Omron's components (temperature controllers E5CN / E5AN /
// E5EN, digital panel meters, timers ...), on a serial line (or TCP / UDP through a serial
// gateway), built on the protocol SDK. The server plays the component.
//
//   command:   STX node(2) sub-address(2) SID(1) MRC(2) SRC(2) data ETX BCC
//   response:  STX node(2) sub-address(2) end code(2) MRC(2) SRC(2) MRES(2) SRES(2) data ETX BCC
// Text is ASCII; numbers are hex, high digit first. The node is 2 decimal digits (00..99; "XX"
// broadcasts: no response). The BCC is the XOR of the bytes from the node to ETX. The end code is
// about the frame (00 normal, 0F FINS command error, 13 BCC, 14 format, 16 sub-address); a frame
// with an end code other than 00 has no MRC onwards. MRES SRES is about the command (0000 normal).
//
// Commands (MRC SRC):
//   01 01  read variable area:   type(2) address(4) bit position(2, "00") count(4) -> data
//   01 02  write variable area:  type(2) address(4) bit position(2) count(4) data
//   05 03  read controller attributes -> model(10) buffer size(4)
//   06 01  read controller status -> operating status(2) related information(2)
//   08 01  echoback test: data -> data
//   30 05  operation command: instruction(2) information(2)
// Variable types: C0 / C1 / C3 are double words (8 digits a value), 80 / 81 / 83 the same areas
// as words (4 digits, the low word). C0 is read-only.
#include "protocol.hpp"

#include <cstdio>

#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::compoway_f {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 2001;
constexpr std::uint8_t STX = 0x02, ETX = 0x03;
constexpr std::size_t kMaxFrame = 1024;
constexpr std::uint32_t kAreaSize = 0x10000;

namespace endc {
constexpr std::uint32_t ok = 0x00;
constexpr std::uint32_t fins = 0x0F;
constexpr std::uint32_t bcc = 0x13;
constexpr std::uint32_t format = 0x14;
}  // namespace endc

namespace res {
constexpr std::uint32_t ok = 0x0000;
constexpr std::uint32_t unsupported = 0x0401;
constexpr std::uint32_t too_long = 0x1001;
constexpr std::uint32_t too_short = 0x1002;
constexpr std::uint32_t count = 0x1003;
constexpr std::uint32_t parameter = 0x1100;
constexpr std::uint32_t area = 0x1101;
constexpr std::uint32_t start = 0x1103;
constexpr std::uint32_t end = 0x1104;
}  // namespace res

struct Command {
  const char* name;
  std::uint16_t code;
};
const Command kCommands[] = {{"read_variable", 0x0101},   {"write_variable", 0x0102}, {"read_attributes", 0x0503},
                             {"read_status", 0x0601},     {"echoback", 0x0801},       {"operation", 0x3005}};

std::string command_text(std::uint32_t code) {
  for (const auto& c : kCommands) {
    if (c.code == code) return c.name;
  }
  char buf[8];
  std::snprintf(buf, sizeof buf, "%04X", code & 0xFFFF);
  return buf;
}

std::optional<std::uint16_t> command_code(const std::string& t) {
  for (const auto& c : kCommands) {
    if (t == c.name) return c.code;
  }
  if (t.rfind("0x", 0) == 0 && t.size() > 2 && t.size() <= 6 && t.find_first_not_of("0123456789abcdefABCDEF", 2) == std::string::npos) {
    return static_cast<std::uint16_t>(std::stoul(t.substr(2), nullptr, 16));
  }
  return std::nullopt;
}

std::vector<protocol::AreaInfo> memory_areas() {
  return {{"C0", protocol::ValueType::DInt, kAreaSize}, {"C1", protocol::ValueType::DInt, kAreaSize}, {"C3", protocol::ValueType::DInt, kAreaSize}};
}

// A variable type: its area and whether it is double words.
struct VarType {
  std::size_t area;
  bool dword;
};
std::optional<VarType> var_type(std::uint32_t t) {
  switch (t) {
    case 0xC0: return VarType{0, true};
    case 0xC1: return VarType{1, true};
    case 0xC3: return VarType{2, true};
    case 0x80: return VarType{0, false};
    case 0x81: return VarType{1, false};
    case 0x83: return VarType{2, false};
    default: return std::nullopt;
  }
}

std::string hex(std::uint32_t v, int digits) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%0*X", digits, v);
  return std::string(buf).substr(std::string(buf).size() - static_cast<std::size_t>(digits));
}

std::optional<std::uint32_t> parse_hex(const std::string& s, std::size_t at, std::size_t n) {
  if (at + n > s.size()) return std::nullopt;
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < n; ++i) {
    char c = s[at + i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0) return std::nullopt;
    v = v * 16 + static_cast<std::uint32_t>(d);
  }
  return v;
}

std::uint8_t bcc(const std::string& s) {
  std::uint8_t x = 0;
  for (unsigned char c : s) x ^= c;
  return x;
}

// STX text ETX BCC, with the BCC over text and ETX.
Bytes frame_of(const std::string& text) {
  Bytes out{STX};
  out.insert(out.end(), text.begin(), text.end());
  out.push_back(ETX);
  out.push_back(static_cast<std::uint8_t>(bcc(text + static_cast<char>(ETX))));
  return out;
}

// From STX to the byte after ETX. Bytes before STX come out as a frame of their own (discarded).
protocol::FrameCutter make_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    if (b[0] != STX) {
      std::size_t k = 1;
      while (k < b.size() && b[k] != STX) ++k;
      return protocol::Measured::frame(k);
    }
    for (std::size_t i = 1; i < b.size(); ++i) {
      if (b[i] == STX) return protocol::Measured::frame(i);  // a frame cut short
      if (b[i] == ETX) return i + 1 < b.size() ? protocol::Measured::frame(i + 2) : protocol::Measured::need_more();
    }
    if (b.size() > kMaxFrame) return protocol::Measured::bad(tr("a frame of {0} bytes without an end; discarded", b.size()));
    return protocol::Measured::need_more();
  });
}

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::optional<std::uint32_t> node;  // unset: answer any
};

struct SessionState {
  protocol::FrameCutter cutter = make_cutter();
};

struct Answer {
  std::uint32_t res = res::ok;
  std::string data;
  FaultRequest fault;
};

Answer process(protocol::Memory& m, std::uint16_t command, const std::string& d) {
  Answer a;
  a.fault.function = command;
  auto fail = [&](std::uint32_t r) {
    a.res = r;
    a.data.clear();
    return a;
  };
  switch (command) {
    case 0x0101:
    case 0x0102: {
      const bool write = command == 0x0102;
      if (d.size() < 12) return fail(res::too_short);
      auto t = parse_hex(d, 0, 2);
      auto addr = parse_hex(d, 2, 4);
      auto bit = parse_hex(d, 6, 2);
      auto count = parse_hex(d, 8, 4);
      if (!t || !addr || !bit || !count) return fail(res::parameter);
      auto vt = var_type(*t);
      if (!vt) return fail(res::area);
      a.fault.area = memory_areas()[vt->area].name;
      a.fault.address = *addr;
      a.fault.count = *count;
      if (*bit != 0 || *count == 0) return fail(res::parameter);
      if (*addr + *count > kAreaSize) return fail(res::end);
      const std::size_t digits = vt->dword ? 8 : 4;
      std::lock_guard lock(m.mutex());
      if (!write) {
        if (d.size() > 12) return fail(res::too_long);
        for (std::uint32_t i = 0; i < *count; ++i) {
          auto v = static_cast<std::uint32_t>(m.get(vt->area, *addr + i));
          a.data += hex(vt->dword ? v : (v & 0xFFFF), static_cast<int>(digits));
        }
        return a;
      }
      if (vt->area == 0) return fail(res::parameter);  // C0 is read-only
      if (d.size() - 12 != *count * digits) return fail(res::count);
      std::vector<std::uint32_t> values;
      for (std::uint32_t i = 0; i < *count; ++i) {
        auto v = parse_hex(d, 12 + i * digits, digits);
        if (!v) return fail(res::parameter);
        values.push_back(*v);
      }
      for (std::uint32_t i = 0; i < *count; ++i) {
        std::int64_t v = vt->dword ? static_cast<std::int32_t>(values[i]) : static_cast<std::int16_t>(values[i]);
        m.set(vt->area, *addr + i, v);
      }
      return a;
    }
    case 0x0503:
      if (!d.empty()) return fail(res::too_long);
      a.data = "E5CN      00D9";
      return a;
    case 0x0601:
      if (!d.empty()) return fail(res::too_long);
      a.data = "0000";
      return a;
    case 0x0801:
      a.data = d;
      return a;
    case 0x3005:
      if (d.size() < 4) return fail(res::too_short);
      if (d.size() > 4) return fail(res::too_long);
      if (!parse_hex(d, 0, 4)) return fail(res::parameter);
      return a;
    default:
      return fail(res::unsupported);
  }
}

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
  void on_frame(const SessionPtr& s, const Bytes& frame) {
    if (frame.size() < 3 || frame[0] != STX || frame[frame.size() - 2] != ETX) {
      info(s, tr("{0} bytes that are not a {1} frame; discarded", frame.size(), "CompoWay/F"));
      return;
    }
    std::string text(frame.begin() + 1, frame.end() - 2);
    if (text.size() < 2) {
      info(s, tr("no node number; no response"));
      return;
    }
    std::string node = text.substr(0, 2);
    const bool broadcast = node == "XX";
    std::optional<std::uint32_t> n;
    if (!broadcast) {
      if (node.find_first_not_of("0123456789") != std::string::npos) {
        info(s, tr("no node number; no response"));
        return;
      }
      n = static_cast<std::uint32_t>(std::stoul(node));
      if (cfg_.node && *n != *cfg_.node) {
        info(s, tr("node {0} is not ours, no response", *n));
        return;
      }
    }
    std::string subaddr = text.size() >= 4 ? text.substr(2, 2) : "00";
    std::uint32_t end = endc::ok;
    std::uint16_t command = 0;
    Answer ans;
    if (frame.back() != bcc(text + static_cast<char>(ETX))) {
      end = endc::bcc;
    } else if (text.size() < 5 + 4) {
      end = endc::format;
    } else {
      auto c = parse_hex(text, 5, 4);
      if (!c) {
        end = endc::fins;
      } else {
        command = static_cast<std::uint16_t>(*c);
        ans = process(memory(), command, text.substr(9));
      }
    }
    if (broadcast) return;
    ans.fault.unit = *n;
    if (ans.fault.function == 0) ans.fault.function = command;
    auto rule = select_fault(s, ans.fault);
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      if (c <= 0xFF) {
        end = c;
      } else {
        ans.res = c & 0xFFFF;
      }
      ans.data.clear();
    };
    faults.wrong_unit = [&] {
      char buf[4];
      std::snprintf(buf, sizeof buf, "%02u", (*n + 1) % 100);
      node = buf;
    };
    faults.wrong_function = [&] { command = static_cast<std::uint16_t>((command & 0xFF00) | ((command + 1) & 0xFF)); };
    faults.bad_checksum = [](Bytes& out) { out.back() ^= 0x01; };
    faults.edit(rule);
    std::string out = node + subaddr + hex(end, 2);
    if (end == endc::ok) out += hex(command, 4) + hex(ans.res, 4) + (ans.res == res::ok ? ans.data : "");
    Bytes b = frame_of(out);
    faults.finish(rule, b);
    reply(s, std::move(b), rule);
  }

  ServerConfig cfg_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  std::uint32_t node = 1;
};

struct Step : protocol::Request {
  std::uint16_t command = 0;
  std::string data;  // after MRC SRC
  enum class Reads { Nothing, Values, Text } reads = Reads::Nothing;
  std::uint32_t count = 0;
  bool dword = true;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg) {
    char buf[4];
    std::snprintf(buf, sizeof buf, "%02u", cfg.node % 100);
    node_ = buf;
  }

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "CompoWay/F");
      return std::nullopt;
    }
    return frame_of(node_ + "00" + "0" + hex(step->command, 4) + step->data);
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
    if (frame.empty() || frame[0] != STX) {
      log(LogKind::Info, {}, tr("{0} bytes that are not a {1} frame; discarded", frame.size(), "CompoWay/F"));
      return;
    }
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;
    r.response = frame;
    read(step, frame, r);
    complete(std::move(r));
  }

  void read(const Step& step, const Bytes& frame, protocol::Result& r) {
    std::string text(frame.begin() + 1, frame.end() - 2);
    if (frame.back() != bcc(text + static_cast<char>(ETX))) {
      r.message = tr("the BCC does not match the answer");
      return;
    }
    if (text.size() < 6) {
      r.message = tr("not a {0} answer", "CompoWay/F");
      return;
    }
    if (text.substr(0, 2) != node_) {
      r.message = tr("the answer is from node {0}, expected {1}", text.substr(0, 2), node_);
      return;
    }
    auto end = parse_hex(text, 4, 2);
    if (!end) {
      r.message = tr("not a {0} answer", "CompoWay/F");
      return;
    }
    if (*end != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = *end;
      r.message = tr("end code {0}", hex(*end, 2));
      return;
    }
    auto command = parse_hex(text, 6, 4);
    auto res = parse_hex(text, 10, 4);
    if (!command || !res) {
      r.message = tr("not a {0} answer", "CompoWay/F");
      return;
    }
    if (*command != step.command) {
      r.message = tr("the answer is for {0}, expected {1}", command_text(*command), command_text(step.command));
      return;
    }
    if (*res != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = *res;
      r.message = response_text(*res);
      return;
    }
    std::string data = text.substr(14);
    r.status = protocol::Status::Ok;
    switch (step.reads) {
      case Step::Reads::Nothing:
        if (!data.empty()) r.message = data;
        break;
      case Step::Reads::Text:
        r.message = data;
        break;
      case Step::Reads::Values: {
        const std::size_t digits = step.dword ? 8 : 4;
        if (data.size() != step.count * digits) {
          r.status = protocol::Status::Error;
          r.message = tr("the answer has {0} characters of data, expected {1}", data.size(), step.count * digits);
          return;
        }
        for (std::uint32_t i = 0; i < step.count; ++i) {
          auto v = parse_hex(data, i * digits, digits);
          if (!v) {
            r.status = protocol::Status::Error;
            r.message = tr("not a {0} answer", "CompoWay/F");
            r.values = nlohmann::json::array();
            return;
          }
          r.values.push_back(step.dword ? static_cast<std::int64_t>(static_cast<std::int32_t>(*v))
                                        : static_cast<std::int64_t>(static_cast<std::int16_t>(*v)));
        }
        break;
      }
    }
  }

  static std::string response_text(std::uint32_t code) {
    switch (code) {
      case res::unsupported: return tr("response code 0401: unsupported command");
      case res::too_long: return tr("response code 1001: command too long");
      case res::too_short: return tr("response code 1002: command too short");
      case res::count: return tr("response code 1003: the count and the data do not match");
      case res::parameter: return tr("response code 1100: parameter error");
      case res::area: return tr("response code 1101: area type error");
      case res::start: return tr("response code 1103: start address out of range");
      case res::end: return tr("response code 1104: end address out of range");
      default: return tr("response code {0}", hex(code, 4));
    }
  }

  ClientConfig cfg_;
  std::string node_;
  protocol::FrameCutter cutter_ = make_cutter();
};

// ---------------------------------------------------------------------------------------------
// The protocol

// "C1:0003" -> variable type, address
std::pair<std::uint32_t, std::uint32_t> variable_of(const YAML::Node& n, const std::string& what) {
  std::string t = text(n, what);
  for (auto& c : t) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  auto colon = t.find(':');
  std::optional<std::uint32_t> type, addr;
  if (colon == 2 && t.size() > 3 && t.size() <= 7) {
    type = parse_hex(t, 0, 2);
    addr = parse_hex(t, 3, t.size() - 3);
  }
  if (!type || !addr || !var_type(*type)) fail(n, "\"{0}\" is not a variable (C1:0003: type C0, C1, C3, 80, 81 or 83, then the address in hex)", n.Scalar());
  return {*type, *addr};
}

class CompowayFProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "compoway-f"; }
  std::string title() const override { return "Omron CompoWay/F"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"serial", "tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"node"}; }
  std::vector<std::string> server_keys() const override { return {"node"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("node", tr("Node"), 0, 99, "1")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("node", tr("Node"), 0, 99, tr("any"))};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["node"]) o->node = static_cast<std::uint32_t>(integer_in(root["node"], "node", 0, 99));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap() && node["node"]) o->node = static_cast<std::uint32_t>(integer_in(node["node"], "node", 0, 99));
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "C0") return tr("Variable area C0 (32-bit)");
    if (n == "C1") return tr("Variable area C1 (32-bit)");
    if (n == "C3") return tr("Variable area C3 (32-bit)");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "read_variable") return tr("Read variable area");
    if (n == "write_variable") return tr("Write variable area");
    if (n == "read_attributes") return tr("Read machine attributes");
    if (n == "read_status") return tr("Read controller status");
    if (n == "echoback") return tr("Echoback test");
    if (n == "operation") return tr("Operation command");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  // { read: "C1:0003", count: 2 } | { write: "C1:0003", values: [250, -5] } | { command:
  // read_attributes | read_status } | { echoback: "TEXT" } | { operation: "0101" } | { raw:
  // "0101C00000000001" } (MRC SRC and the data, as sent)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: {0}", "read, write, command, echoback, operation, raw");
    check_keys(n, {"read", "write", "count", "value", "values", "command", "echoback", "operation", "raw"});
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      std::string t = text(n["raw"], "raw");
      auto c = parse_hex(t, 0, 4);
      if (!c) fail(n["raw"], "raw is MRC SRC and the data (\"0101C00000000001\")");
      step->command = static_cast<std::uint16_t>(*c);
      step->data = t.substr(4);
      step->reads = Step::Reads::Text;
      return step;
    }
    if (n["command"]) {
      auto c = command_code(text(n["command"], "command"));
      if (!c || (*c != 0x0503 && *c != 0x0601)) fail(n["command"], "command is read_attributes or read_status (use read, write, echoback, operation or raw for others)");
      step->command = *c;
      step->reads = Step::Reads::Text;
      return step;
    }
    if (n["echoback"]) {
      step->command = 0x0801;
      step->data = text(n["echoback"], "echoback");
      step->reads = Step::Reads::Text;
      return step;
    }
    if (n["operation"]) {
      std::string t = text(n["operation"], "operation");
      if (t.size() != 4 || !parse_hex(t, 0, 4)) fail(n["operation"], "operation is the instruction code and its information, 4 hex digits (\"0100\": run)");
      step->command = 0x3005;
      step->data = t;
      return step;
    }
    const bool read = static_cast<bool>(n["read"]);
    const YAML::Node target = read ? n["read"] : n["write"];
    if (!target) fail(n, "request must be a map: {0}", "read, write, command, echoback, operation, raw");
    auto [type, addr] = variable_of(target, read ? "read" : "write");
    const bool dword = var_type(type)->dword;
    std::string head = hex(type, 2) + hex(addr, 4) + "00";
    if (read) {
      const std::uint32_t count = n["count"] ? static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, 0xFFFF)) : 1;
      step->command = 0x0101;
      step->data = head + hex(count, 4);
      step->reads = Step::Reads::Values;
      step->count = count;
      step->dword = dword;
      return step;
    }
    const YAML::Node v = n["values"] ? n["values"] : n["value"];
    if (!v) fail(n, "write needs value or values");
    std::vector<std::int64_t> values;
    auto one = [&](const YAML::Node& x) {
      values.push_back(dword ? integer_in(x, "value", -2147483648LL, 4294967295LL) : integer_in(x, "value", -32768, 65535));
    };
    if (v.IsSequence()) {
      for (const auto& x : v) one(x);
    } else {
      one(v);
    }
    if (values.empty()) fail(v, "{0} must be {1}..{2}", "values", 1, 0xFFFF);
    step->command = 0x0102;
    step->data = head + hex(static_cast<std::uint32_t>(values.size()), 4);
    for (auto x : values) step->data += hex(static_cast<std::uint32_t>(x), dword ? 8 : 4);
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<CompowayFProtocol>(); }

}  // namespace sekimori::compoway_f
