// LS ELECTRIC XGT dedicated protocol over Ethernet (FEnet), TCP (2004) or UDP (2005), built on
// the protocol SDK. The server plays an XGK / XGI / XGR CPU; devices are in xgt/device.hpp.
//
// Header (20 bytes, numbers little-endian):
//   company ID(10, "LSIS-XGT" and two zeros; older units "LGIS-GLOFA")  PLC info(2)  CPU info(1)
//   source(1: 33h client, 11h server)  invoke ID(2)  length(2: of the instruction)
//   FEnet position(1: base << 4 | slot)  BCC(1: the sum of bytes 0..18; 0 = not checked)
// The server's PLC info is the CPU type (bits 0-5) and the system state (bits 8-12, 1 = RUN).
//
// Instruction:
//   request:  command(2: 54h read, 58h write, B0h status) data type(2) reserved(2) ...
//   response: command + 1, data type, reserved(2), error status(2: 0, or FFFFh and a NAK code(2))
// Data types: 0 bit, 1 byte, 2 word, 3 double word, 4 long word, 14h continuous.
//   individual read:   blocks(2), per block name length(2) and name ("%MW100"); up to 16 blocks
//     response:        blocks(2), per block data length(2) and data (a bit is one byte)
//   individual write:  blocks(2), every name (length and name), then every data length and data
//     response:        blocks(2)
//   continuous read:   blocks(2) = 1, a byte name ("%MB100"), count(2) of bytes (up to 1400)
//     response:        blocks(2) = 1, data length(2) and the bytes
//   continuous write:  blocks(2) = 1, a byte name, count(2), the bytes;  response: blocks(2)
//   status:            response: data length(2) = 24, slot info(4) CPU type(2) version(2)
//                      system state(4) PADT(2) errors(4) warnings(4) reserved(2)
// NAK codes: 1 too many blocks, 2 data type, 3 device, 4 out of range, 5 an individual value
// over 8 bytes, 6 continuous over 1400 bytes, 75h company ID, 76h length or BCC, 77h command.
#include "protocol.hpp"

#include <cstdio>
#include <cstring>

#include "byte_order.hpp"
#include "device.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::xgt {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 2004;
constexpr std::size_t kHeader = 20;
constexpr std::size_t kMaxInstruction = 2048;
constexpr std::uint32_t kMaxBlocks = 16;
constexpr std::uint32_t kMaxContinuous = 1400;
constexpr std::uint8_t kFromClient = 0x33, kFromServer = 0x11;
constexpr char kCompanyId[] = "LSIS-XGT";
constexpr char kOldCompanyId[] = "LGIS-GLOFA";

namespace cmd {
constexpr std::uint16_t read = 0x54;
constexpr std::uint16_t write = 0x58;
constexpr std::uint16_t status = 0xB0;
}  // namespace cmd
constexpr std::uint16_t kContinuous = 0x14;

namespace nak {
constexpr std::uint16_t blocks = 0x01;
constexpr std::uint16_t type = 0x02;
constexpr std::uint16_t device = 0x03;
constexpr std::uint16_t range = 0x04;
constexpr std::uint16_t individual = 0x05;
constexpr std::uint16_t continuous = 0x06;
constexpr std::uint16_t company = 0x75;
constexpr std::uint16_t length = 0x76;
constexpr std::uint16_t command = 0x77;
}  // namespace nak

struct Command {
  const char* name;
  std::uint16_t code;
};
const Command kCommands[] = {{"read", cmd::read}, {"write", cmd::write}, {"status", cmd::status}};

std::optional<std::uint32_t> command_code(const std::string& t) {
  for (const auto& c : kCommands) {
    if (t == c.name) return c.code;
  }
  return std::nullopt;
}

std::string hex4(std::uint32_t v) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "%04X", v & 0xFFFF);
  return buf;
}

std::string command_text(std::uint32_t code) {
  for (const auto& c : kCommands) {
    if (c.code == code) return c.name;
  }
  return "0x" + hex4(code);
}

std::string nak_text(std::uint32_t code) {
  switch (code) {
    case nak::blocks: return tr("NAK 0001: more than 16 blocks");
    case nak::type: return tr("NAK 0002: the data type is wrong");
    case nak::device: return tr("NAK 0003: no such device");
    case nak::range: return tr("NAK 0004: out of the device's range");
    case nak::individual: return tr("NAK 0005: an individual value over 8 bytes");
    case nak::continuous: return tr("NAK 0006: more than 1400 bytes");
    case nak::company: return tr("NAK 0075: the company ID is wrong");
    case nak::length: return tr("NAK 0076: the length or the BCC is wrong");
    case nak::command: return tr("NAK 0077: not a command");
    default: return tr("NAK {0}", hex4(code));
  }
}

std::uint16_t nak_of(NameError e) {
  switch (e) {
    case NameError::None: return 0;
    case NameError::Size: return nak::type;
    case NameError::Range: return nak::range;
    case NameError::Device:
    case NameError::Format: return nak::device;
  }
  return nak::device;
}

std::uint8_t bcc_of(const Bytes& b) {
  unsigned sum = 0;
  for (std::size_t i = 0; i < 19 && i < b.size(); ++i) sum += b[i];
  return static_cast<std::uint8_t>(sum);
}

bool company_prefix_ok(const Bytes& b) {
  for (const char* id : {kCompanyId, kOldCompanyId}) {
    const std::size_t n = std::min(b.size(), std::strlen(id));
    if (std::memcmp(b.data(), id, n) == 0) return true;
  }
  return false;
}

protocol::FrameCutter make_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    if (!b.empty() && !company_prefix_ok(b)) return protocol::Measured::bad(tr("not an XGT frame (no company ID)"));
    if (b.size() < kHeader) return protocol::Measured::need_more();
    std::size_t len = get_le16(b, 16);
    if (len > kMaxInstruction) return protocol::Measured::bad(tr("an XGT instruction of {0} bytes is too long", len));
    return protocol::Measured::frame(kHeader + len);
  });
}

// The header for an instruction; company ID from `id` (10 bytes).
Bytes header(const Bytes& id, std::uint16_t plc_info, std::uint8_t cpu_info, std::uint8_t source, std::uint16_t invoke,
             std::size_t length, std::uint8_t position) {
  Bytes h(id.begin(), id.begin() + 10);
  put_le16(h, plc_info);
  h.push_back(cpu_info);
  h.push_back(source);
  put_le16(h, invoke);
  put_le16(h, static_cast<std::uint16_t>(length));
  h.push_back(position);
  h.push_back(bcc_of(h));
  return h;
}

Bytes company_id() {
  Bytes id(kCompanyId, kCompanyId + std::strlen(kCompanyId));
  id.resize(10, 0);
  return id;
}

struct Reader {
  const Bytes& b;
  std::size_t at;
  bool short_ = false;
  std::uint32_t u16() {
    if (at + 2 > b.size()) {
      short_ = true;
      return 0;
    }
    std::uint32_t v = get_le16(b, at);
    at += 2;
    return v;
  }
  std::string text(std::size_t n) {
    if (at + n > b.size()) {
      short_ = true;
      return {};
    }
    std::string s(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(at + n));
    at += n;
    return s;
  }
  Bytes bytes(std::size_t n) {
    if (at + n > b.size()) {
      short_ = true;
      return {};
    }
    Bytes s(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(at + n));
    at += n;
    return s;
  }
};

// ---------------------------------------------------------------------------------------------
// Server

enum class Cpu { Xgk, Xgi, Xgr };

struct ServerConfig : protocol::Options {
  Cpu cpu = Cpu::Xgk;
  bool hex_bits = false;
};

std::uint8_t cpu_info_of(Cpu c) {
  switch (c) {
    case Cpu::Xgk: return 0xA0;
    case Cpu::Xgi: return 0xA4;
    case Cpu::Xgr: return 0xA8;
  }
  return 0xA0;
}
std::uint16_t cpu_type_of(Cpu c) {
  switch (c) {
    case Cpu::Xgk: return 0x01;  // XGK-CPUH
    case Cpu::Xgi: return 0x05;  // XGI-CPUU
    case Cpu::Xgr: return 0x00;
  }
  return 0x01;
}

struct Answer {
  std::uint16_t nak = 0;
  Bytes data;  // after the error status
  FaultRequest fault;
};

Answer process(const ServerConfig& cfg, protocol::Memory& m, std::uint16_t command, std::uint16_t type, const Bytes& ins) {
  Answer a;
  a.fault.function = command;
  auto fail = [&](std::uint16_t code) {
    a.nak = code;
    a.data.clear();
    return a;
  };
  Reader r{ins, 6};
  if (command == cmd::status) {
    put_le16(a.data, 24);
    put_le32(a.data, 0);                    // slot info
    put_le16(a.data, cpu_type_of(cfg.cpu));  // CPU type
    put_le16(a.data, 0x0100);               // version
    put_le32(a.data, 0x01);                 // RUN
    put_le16(a.data, 0);
    put_le32(a.data, 0);
    put_le32(a.data, 0);
    put_le16(a.data, 0);
    return a;
  }
  if (command != cmd::read && command != cmd::write) return fail(nak::command);
  const bool write = command == cmd::write;
  std::uint32_t blocks = r.u16();
  if (r.short_) return fail(nak::length);
  a.fault.count = blocks;
  if (blocks > kMaxBlocks) return fail(nak::blocks);
  auto name = [&](Variable& v) -> std::uint16_t {
    std::uint32_t n = r.u16();
    std::string t = r.text(n);
    if (r.short_) return nak::length;
    NameError e = parse_variable(t, cfg.hex_bits, v);
    if (e != NameError::None) return nak_of(e);
    if (a.fault.area.empty()) {
      a.fault.area = std::string(1, devices()[v.device].letter);
      a.fault.address = word_of(v);
    }
    return 0;
  };
  std::lock_guard lock(m.mutex());
  if (type == kContinuous) {
    if (blocks != 1) return fail(nak::blocks);
    Variable v;
    if (auto e = name(v)) return fail(e);
    if (v.size != Size::Byte) return fail(nak::type);
    std::uint32_t count = r.u16();
    if (r.short_) return fail(nak::length);
    a.fault.count = count;
    if (count > kMaxContinuous) return fail(nak::continuous);
    if (write) {
      Bytes d = r.bytes(count);
      if (r.short_ || r.at != ins.size()) return fail(nak::length);
      if (!write_bytes(m, v.device, v.index, d)) return fail(nak::range);
      put_le16(a.data, 1);
      return a;
    }
    if (r.at != ins.size()) return fail(nak::length);
    Bytes d;
    if (!read_bytes(m, v.device, v.index, count, d)) return fail(nak::range);
    put_le16(a.data, 1);
    put_le16(a.data, count);
    a.data.insert(a.data.end(), d.begin(), d.end());
    return a;
  }
  if (type > static_cast<std::uint16_t>(Size::LWord)) return fail(nak::type);
  const auto size = static_cast<Size>(type);
  std::vector<Variable> vars(blocks);
  for (auto& v : vars) {
    if (auto e = name(v)) return fail(e);
    if (v.size != size) return fail(nak::type);
  }
  if (!write) {
    if (r.at != ins.size()) return fail(nak::length);
    put_le16(a.data, blocks);
    for (const auto& v : vars) {
      const std::uint32_t n = size_bytes(v.size);
      std::uint64_t value = read_value(m, v);
      put_le16(a.data, n);
      for (std::uint32_t i = 0; i < n; ++i) a.data.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
    return a;
  }
  std::vector<std::uint64_t> values;
  for (std::uint32_t i = 0; i < blocks; ++i) {
    std::uint32_t n = r.u16();
    if (r.short_) return fail(nak::length);
    if (n > 8) return fail(nak::individual);
    Bytes d = r.bytes(n);
    if (r.short_) return fail(nak::length);
    std::uint64_t value = 0;
    for (std::uint32_t k = 0; k < n; ++k) value |= static_cast<std::uint64_t>(d[k]) << (8 * k);
    values.push_back(value);
  }
  if (r.at != ins.size()) return fail(nak::length);
  for (std::size_t i = 0; i < vars.size(); ++i) write_value(m, vars[i], values[i]);
  put_le16(a.data, blocks);
  return a;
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
    for (auto& f : frames(s, s->cutter, data)) on_frame(s, f);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& frame) {
    if (frame[13] != kFromClient) {
      info(s, tr("an XGT frame not from a client (source {0}); discarded", hex4(frame[13])));
      return;
    }
    Bytes id(frame.begin(), frame.begin() + 10);
    std::uint16_t invoke = static_cast<std::uint16_t>(get_le16(frame, 14));
    Bytes ins(frame.begin() + kHeader, frame.end());
    std::uint16_t command = ins.size() >= 2 ? static_cast<std::uint16_t>(get_le16(ins, 0)) : 0;
    std::uint16_t type = ins.size() >= 4 ? static_cast<std::uint16_t>(get_le16(ins, 2)) : 0;
    Answer a;
    a.fault.function = command;
    if (frame[19] != 0 && frame[19] != bcc_of(frame)) {
      a.nak = nak::length;
    } else if (std::memcmp(frame.data(), kCompanyId, std::strlen(kCompanyId)) != 0 &&
               std::memcmp(frame.data(), kOldCompanyId, std::strlen(kOldCompanyId)) != 0) {
      a.nak = nak::company;
    } else if (ins.size() < 6) {
      a.nak = nak::length;
    } else {
      a = process(cfg_, memory(), command, type, ins);
    }
    auto rule = select_fault(s, a.fault);
    std::uint16_t reply_command = static_cast<std::uint16_t>(command + 1);
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      a.nak = static_cast<std::uint16_t>(c);
      a.data.clear();
    };
    faults.wrong_function = [&] { reply_command = static_cast<std::uint16_t>(reply_command + 2); };
    faults.wrong_transaction_id = [&] { invoke = static_cast<std::uint16_t>(invoke + 1); };
    faults.bad_checksum = [](Bytes& out) { out[19] = static_cast<std::uint8_t>(out[19] ^ 0x01); };
    faults.edit(rule);
    Bytes body;
    put_le16(body, reply_command);
    put_le16(body, type);
    put_le16(body, 0);
    if (a.nak) {
      put_le16(body, 0xFFFF);
      put_le16(body, a.nak);
    } else {
      put_le16(body, 0);
      body.insert(body.end(), a.data.begin(), a.data.end());
    }
    const std::uint16_t plc_info = static_cast<std::uint16_t>(cpu_type_of(cfg_.cpu) | 0x0100);
    Bytes out = header(id, plc_info, cpu_info_of(cfg_.cpu), kFromServer, invoke, body.size(), frame[18]);
    out.insert(out.end(), body.begin(), body.end());
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  ServerConfig cfg_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  bool hex_bits = false;
};

struct Step : protocol::Request {
  std::uint16_t command = cmd::read;
  std::uint16_t type = 0;
  Bytes rest;  // after the reserved field
  enum class Reads { Nothing, Values, Bytes, Status, Raw } reads = Reads::Nothing;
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
      error = tr("not a {0} request", "XGT");
      return std::nullopt;
    }
    ++invoke_;
    Bytes body;
    put_le16(body, step->command);
    put_le16(body, step->type);
    put_le16(body, 0);
    body.insert(body.end(), step->rest.begin(), step->rest.end());
    Bytes out = header(company_id(), 0, 0, kFromClient, invoke_, body.size(), 0);
    out.insert(out.end(), body.begin(), body.end());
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
  void on_frame(const Bytes& frame) {
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    if (get_le16(frame, 14) != invoke_) {
      log(LogKind::Info, {}, tr("an answer for transaction {0}, waiting for {1}; discarded", get_le16(frame, 14), invoke_));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;
    r.response = frame;
    read(step, frame, r);
    complete(std::move(r));
  }

  void read(const Step& step, const Bytes& frame, protocol::Result& r) {
    if (frame[13] != kFromServer) {
      r.message = tr("an XGT frame not from a server (source {0})", hex4(frame[13]));
      return;
    }
    if (frame[19] != 0 && frame[19] != bcc_of(frame)) {
      r.message = tr("the BCC does not match the answer");
      return;
    }
    Bytes ins(frame.begin() + kHeader, frame.end());
    Reader rd{ins, 0};
    std::uint32_t command = rd.u16();
    rd.u16();  // data type
    rd.u16();  // reserved
    std::uint32_t error = rd.u16();
    if (rd.short_) {
      r.message = tr("not a {0} answer", "XGT");
      return;
    }
    if (command != static_cast<std::uint32_t>(step.command + 1)) {
      r.message = tr("the answer's command is {0}, expected {1}", hex4(command), hex4(step.command + 1u));
      return;
    }
    if (error != 0) {
      std::uint32_t code = rd.u16();
      r.status = protocol::Status::Exception;
      r.exc_code = code;
      r.message = nak_text(code);
      return;
    }
    auto wrong = [&] {
      r.status = protocol::Status::Error;
      r.values = nlohmann::json::array();
      r.message = tr("not a {0} answer", "XGT");
    };
    r.status = protocol::Status::Ok;
    switch (step.reads) {
      case Step::Reads::Nothing:
        return;
      case Step::Reads::Raw:
        for (std::size_t i = rd.at; i < ins.size(); ++i) r.values.push_back(ins[i]);
        return;
      case Step::Reads::Status: {
        std::uint32_t n = rd.u16();
        Bytes d = rd.bytes(n);
        if (rd.short_ || n < 12) return wrong();
        r.message = tr("CPU type {0}, version {1}, system state {2}", get_le16(d, 4), hex4(get_le16(d, 6)), get_le32(d, 8));
        return;
      }
      case Step::Reads::Bytes: {
        rd.u16();  // blocks
        std::uint32_t n = rd.u16();
        Bytes d = rd.bytes(n);
        if (rd.short_ || rd.at != ins.size()) return wrong();
        for (auto b : d) r.values.push_back(b);
        return;
      }
      case Step::Reads::Values: {
        std::uint32_t blocks = rd.u16();
        for (std::uint32_t i = 0; i < blocks; ++i) {
          std::uint32_t n = rd.u16();
          Bytes d = rd.bytes(n);
          if (rd.short_ || n > 8) return wrong();
          std::uint64_t v = 0;
          for (std::uint32_t k = 0; k < n; ++k) v |= static_cast<std::uint64_t>(d[k]) << (8 * k);
          if (step.type == static_cast<std::uint16_t>(Size::Bit)) v &= 1;
          r.values.push_back(v);
        }
        if (rd.at != ins.size()) return wrong();
        return;
      }
    }
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_;
  std::uint16_t invoke_ = 0;
};

// ---------------------------------------------------------------------------------------------
// The protocol

bool parse_hex_bits(const YAML::Node& n) {
  std::string t = text(n, "bit_index");
  if (t == "decimal") return false;
  if (t == "hex") return true;
  fail(n, "bit_index is decimal or hex");
}

// Names from a string or a list of strings; one name with count > 1 is that many in a row.
std::vector<Variable> variables_of(const YAML::Node& n, const char* what, std::uint32_t count, bool hex_bits) {
  std::vector<std::string> names;
  if (n.IsSequence()) {
    for (const auto& x : n) names.push_back(text(x, what));
  } else {
    names.push_back(text(n, what));
  }
  std::vector<Variable> out;
  for (const auto& t : names) {
    Variable v;
    if (parse_variable(t, hex_bits, v) != NameError::None)
      fail(n, "\"{0}\" is not an XGT variable (%MW100, %DD10, %PX12, %MB200)", t);
    if (!out.empty() && v.size != out.front().size) fail(n, "the variables of one request must be one size (X, B, W, D or L)");
    out.push_back(v);
  }
  if (count > 1) {
    if (out.size() != 1) fail(n, "count is used with one variable");
    for (std::uint32_t i = 1; i < count; ++i) {
      Variable v = out.front();
      v.index += i;
      if (parse_variable(format_variable(v, false), false, v) != NameError::None)
        fail(n, "\"{0}\" and {1} after it do not fit in the device", names.front(), count - 1);
      out.push_back(v);
    }
  }
  if (out.empty() || out.size() > kMaxBlocks) fail(n, "a request takes 1..{0} variables", kMaxBlocks);
  return out;
}

void put_name(Bytes& b, const std::string& name) {
  put_le16(b, static_cast<std::uint16_t>(name.size()));
  b.insert(b.end(), name.begin(), name.end());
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
  return static_cast<std::uint64_t>(v);
}

class XgtProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "ls-xgt"; }
  std::string title() const override { return "LS ELECTRIC XGT (FEnet)"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"bit_index"}; }
  std::vector<std::string> server_keys() const override { return {"cpu", "bit_index"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::choice_field("bit_index", tr("Bit index"), {{"decimal", tr("Decimal")}, {"hex", tr("Hexadecimal")}})};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::choice_field("cpu", tr("CPU"), {{"xgk", "XGK"}, {"xgi", "XGI"}, {"xgr", "XGR"}}),
      protocol::choice_field("bit_index", tr("Bit index"), {{"decimal", tr("Decimal")}, {"hex", tr("Hexadecimal")}})};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["bit_index"]) o->hex_bits = parse_hex_bits(root["bit_index"]);
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (!node || !node.IsMap()) return o;
    if (node["bit_index"]) o->hex_bits = parse_hex_bits(node["bit_index"]);
    if (node["cpu"]) {
      std::string t = text(node["cpu"], "cpu");
      if (t == "xgk" || t == "XGK") o->cpu = Cpu::Xgk;
      else if (t == "xgi" || t == "XGI") o->cpu = Cpu::Xgi;
      else if (t == "xgr" || t == "XGR") o->cpu = Cpu::Xgr;
      else fail(node["cpu"], "cpu is xgk, xgi or xgr");
    }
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
  // { read_continuous: "%MB200", count: 20 } | { write_continuous: "%MB200", values: [1, 2] } |
  // { command: status } | { raw: "54 00 02 00 00 00 01 00 06 00 25 4D 57 31 30 30" }
  // (raw is the instruction; values are the answer's bytes after the error status)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options& o) const override {
    static const char* kKinds = "read, write, read_continuous, write_continuous, command, raw";
    if (!n.IsMap()) fail(n, "request must be a map: {0}", kKinds);
    check_keys(n, {"read", "write", "count", "value", "values", "read_continuous", "write_continuous", "command", "raw"});
    const auto* cfg = dynamic_cast<const ClientConfig*>(&o);
    const bool hex_bits = cfg && cfg->hex_bits;
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      auto b = parse_hex(text(n["raw"], "raw"));
      if (!b || b->size() < 6) fail(n["raw"], "raw is the instruction in hex: command(2) data type(2) reserved(2) ...");
      step->command = static_cast<std::uint16_t>(get_le16(*b, 0));
      step->type = static_cast<std::uint16_t>(get_le16(*b, 2));
      step->rest.assign(b->begin() + 6, b->end());
      step->reads = Step::Reads::Raw;
      return step;
    }
    if (n["command"]) {
      if (text(n["command"], "command") != "status") fail(n["command"], "command is status");
      step->command = cmd::status;
      step->reads = Step::Reads::Status;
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
      const YAML::Node t = n[what];
      Variable v;
      if (parse_variable(text(t, what), hex_bits, v) != NameError::None || v.size != Size::Byte)
        fail(t, "{0} takes a byte variable (%MB200)", what);
      step->type = kContinuous;
      put_le16(step->rest, 1);
      put_name(step->rest, format_variable(v, hex_bits));
      if (rd) {
        auto count = static_cast<std::uint32_t>(n["count"] ? integer_in(n["count"], "count", 1, kMaxContinuous) : 1);
        put_le16(step->rest, count);
        step->reads = Step::Reads::Bytes;
      } else {
        auto [list, node] = values();
        if (list.empty() || list.size() > kMaxContinuous) fail(node, "values must be 1..{0} bytes", kMaxContinuous);
        step->command = cmd::write;
        put_le16(step->rest, static_cast<std::uint16_t>(list.size()));
        for (const auto& x : list) step->rest.push_back(static_cast<std::uint8_t>(value_of(x, Size::Byte, node)));
      }
      return step;
    }
    const bool rd = static_cast<bool>(n["read"]);
    const YAML::Node target = rd ? n["read"] : n["write"];
    if (!target) fail(n, "request must be a map: {0}", kKinds);
    std::uint32_t count = 1;
    if (n["count"]) {
      if (!rd) fail(n["count"], "count is used with read");
      count = static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, kMaxBlocks));
    }
    std::vector<std::string> list_names;
    std::optional<std::pair<std::vector<nlohmann::json>, YAML::Node>> vals;
    if (!rd) {
      vals = values();
      if (!target.IsSequence()) count = static_cast<std::uint32_t>(vals->first.size());
    }
    auto vars = variables_of(target, rd ? "read" : "write", count, hex_bits);
    step->type = static_cast<std::uint16_t>(vars.front().size);
    put_le16(step->rest, static_cast<std::uint16_t>(vars.size()));
    for (const auto& v : vars) put_name(step->rest, format_variable(v, hex_bits));
    if (rd) {
      step->reads = Step::Reads::Values;
      return step;
    }
    step->command = cmd::write;
    if (vals->first.size() != vars.size()) fail(vals->second, "write has {0} variables and {1} values", vars.size(), vals->first.size());
    for (std::size_t i = 0; i < vars.size(); ++i) {
      const std::uint32_t nbytes = size_bytes(vars[i].size);
      std::uint64_t x = value_of(vals->first[i], vars[i].size, vals->second);
      put_le16(step->rest, static_cast<std::uint16_t>(nbytes));
      for (std::uint32_t k = 0; k < nbytes; ++k) step->rest.push_back(static_cast<std::uint8_t>(x >> (8 * k)));
    }
    return step;
  }

  std::optional<std::uint32_t> parse_function(const std::string& t) const override { return command_code(t); }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (const auto& c : kCommands) out.push_back(c.name);
    return out;
  }
  std::string function_name(std::uint32_t code) const override { return command_text(code); }
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(
        a, {FaultAction::Exception, FaultAction::WrongFunction, FaultAction::WrongTransactionId, FaultAction::BadChecksum});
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<XgtProtocol>(); }

}  // namespace sekimori::xgt
