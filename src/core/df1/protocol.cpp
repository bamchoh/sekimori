// Allen-Bradley DF1 full duplex (point to point) with PCCC commands: SLC 500, MicroLogix and
// PLC-5 on a serial line (or TCP / UDP through a serial gateway), built on the protocol SDK. The
// server plays the processor.
//
// Link layer (binary):
//   message:  DLE STX application data DLE ETX check
//   control:  DLE ACK (received), DLE NAK (check failed), DLE ENQ (resend your last ACK / NAK)
// A 10h byte in the application data is sent twice (DLE DLE). The check is a CRC-16 (polynomial
// A001h reflected, start 0, over the application data as it is before doubling, and ETX; low byte
// first) or, when set, a BCC (the two's complement of the sum of the application data).
// The receiver of a message answers DLE ACK, or DLE NAK when the check fails.
//
// Application data:
//   command:  DST SRC CMD STS(00) TNS(2, low first) [FNC] data
//   reply:    DST SRC CMD|40h STS TNS [EXT STS when STS = F0h] data
// The reply's DST is the command's SRC and its SRC the command's DST; TNS pairs them.
//
// Commands:
//   0F A2  protected typed logical read, three address fields:  size file type element sub -> data
//   0F AA  protected typed logical write, three address fields: size file type element sub data
//   0F AB  protected typed logical write with mask:  size file type element sub mask data
//   0F A1 / A9  the same read and write with two address fields (no sub-element)
//   06 00  echo: data -> data
//   01 / 08  unprotected read / write (PLC-2 style): byte address(2) size / data, to file 9
// An address field is one byte, or FFh and two bytes (low first) for 255 and more. Words are low
// byte first; F (REAL) and L (DINT) elements are 4 bytes, low byte first.
#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>

#include "byte_order.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::df1 {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 10001;
constexpr std::uint8_t DLE = 0x10, STX = 0x02, ETX = 0x03, ACK = 0x06, NAK = 0x15, ENQ = 0x05;
constexpr std::size_t kMaxFrame = 1024;
constexpr std::uint32_t kDefaultElements = 256;
constexpr std::uint32_t kCifFile = 9;  // the file the unprotected (PLC-2) commands use

namespace sts {
constexpr std::uint8_t ok = 0x00;
constexpr std::uint8_t illegal = 0x10;  // illegal command or format
constexpr std::uint8_t address = 0x50;  // address problem or memory protect
constexpr std::uint8_t ext = 0xF0;      // the error is in EXT STS
}  // namespace sts
namespace ext {
constexpr std::uint8_t unusable = 0x06;  // address does not point to something usable
constexpr std::uint8_t size = 0x07;      // file is wrong size
}  // namespace ext

// ---------------------------------------------------------------------------------------------
// Data files

struct FileType {
  const char* prefix;
  std::uint8_t code;
  protocol::ValueType value;
  std::uint32_t per;    // area values an element takes (timer, counter, control: 3 words)
  std::uint32_t bytes;  // bytes a value takes on the wire
};
const FileType kTypes[] = {
    {"O", 0x8B, protocol::ValueType::Int, 1, 2},  {"I", 0x8C, protocol::ValueType::Int, 1, 2},
    {"S", 0x84, protocol::ValueType::Int, 1, 2},  {"B", 0x85, protocol::ValueType::Int, 1, 2},
    {"T", 0x86, protocol::ValueType::Int, 3, 2},  {"C", 0x87, protocol::ValueType::Int, 3, 2},
    {"R", 0x88, protocol::ValueType::Int, 3, 2},  {"N", 0x89, protocol::ValueType::Int, 1, 2},
    {"F", 0x8A, protocol::ValueType::Real, 1, 4}, {"L", 0x91, protocol::ValueType::DInt, 1, 4},
};

const FileType* type_of_prefix(const std::string& p) {
  for (const auto& t : kTypes) {
    if (p == t.prefix) return &t;
  }
  return nullptr;
}
const FileType* type_of_code(std::uint8_t c) {
  for (const auto& t : kTypes) {
    if (c == t.code) return &t;
  }
  return nullptr;
}

struct File {
  std::string name;  // "N7"
  const FileType* type;
  std::uint32_t number;
  std::uint32_t elements;
};

std::vector<File> default_files() {
  std::vector<File> out;
  const std::pair<const char*, std::uint32_t> list[] = {{"O", 0}, {"I", 1}, {"S", 2}, {"B", 3}, {"T", 4},
                                                         {"C", 5}, {"R", 6}, {"N", 7}, {"F", 8}, {"N", 9}};
  for (const auto& [p, n] : list) out.push_back({p + std::to_string(n), type_of_prefix(p), n, kDefaultElements});
  return out;
}

// "N7" -> prefix and number
bool split_file(const std::string& t, std::string& prefix, std::uint32_t& number) {
  std::size_t i = 0;
  while (i < t.size() && std::isalpha(static_cast<unsigned char>(t[i]))) ++i;
  if (i == 0 || i == t.size() || t.size() - i > 5) return false;
  for (std::size_t k = i; k < t.size(); ++k) {
    if (!std::isdigit(static_cast<unsigned char>(t[k]))) return false;
  }
  prefix = t.substr(0, i);
  for (auto& c : prefix) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  unsigned long n = std::stoul(t.substr(i));
  if (n > 0xFFFF) return false;
  number = static_cast<std::uint32_t>(n);
  return true;
}

std::vector<protocol::AreaInfo> areas_of(const std::vector<File>& files) {
  std::vector<protocol::AreaInfo> out;
  for (const auto& f : files) out.push_back({f.name, f.type->value, f.elements * f.type->per});
  return out;
}

std::string hex2(std::uint32_t v) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "%02X", v & 0xFF);
  return buf;
}

// ---------------------------------------------------------------------------------------------
// Link layer

enum class Check { Crc, Bcc };

std::uint16_t crc16(const Bytes& app) {
  std::uint16_t crc = 0;
  auto add = [&](std::uint8_t b) {
    crc ^= b;
    for (int i = 0; i < 8; ++i) crc = (crc & 1) ? static_cast<std::uint16_t>((crc >> 1) ^ 0xA001) : static_cast<std::uint16_t>(crc >> 1);
  };
  for (auto b : app) add(b);
  add(ETX);
  return crc;
}

std::uint8_t bcc(const Bytes& app) {
  std::uint8_t sum = 0;
  for (auto b : app) sum = static_cast<std::uint8_t>(sum + b);
  return static_cast<std::uint8_t>(-sum);
}

std::size_t check_size(Check c) { return c == Check::Crc ? 2 : 1; }

Bytes frame_of(const Bytes& app, Check check) {
  Bytes out{DLE, STX};
  for (auto b : app) {
    out.push_back(b);
    if (b == DLE) out.push_back(DLE);
  }
  out.push_back(DLE);
  out.push_back(ETX);
  if (check == Check::Crc) {
    put_le16(out, crc16(app));
  } else {
    out.push_back(bcc(app));
  }
  return out;
}

// A message (DLE STX ... DLE ETX check) or a control (DLE ACK / NAK / ENQ). Bytes that start
// neither come out as a frame of their own (discarded).
protocol::FrameCutter make_cutter(Check check) {
  const std::size_t tail = check_size(check);
  return protocol::FrameCutter([tail](const Bytes& b) {
    if (b[0] != DLE) {
      std::size_t k = 1;
      while (k < b.size() && b[k] != DLE) ++k;
      return protocol::Measured::frame(k);
    }
    if (b.size() < 2) return protocol::Measured::need_more();
    if (b[1] != STX) return protocol::Measured::frame(2);  // a control, or junk
    for (std::size_t i = 2; i < b.size(); ++i) {
      if (b[i] != DLE) continue;
      if (i + 1 >= b.size()) return protocol::Measured::need_more();
      if (b[i + 1] == DLE) {
        ++i;
        continue;
      }
      if (b[i + 1] == STX) return protocol::Measured::frame(i);  // a message cut short
      if (b[i + 1] == ETX) {
        return b.size() >= i + 2 + tail ? protocol::Measured::frame(i + 2 + tail) : protocol::Measured::need_more();
      }
      return protocol::Measured::frame(i + 2);  // DLE and something else: not a message
    }
    if (b.size() > kMaxFrame) return protocol::Measured::bad(tr("a frame of {0} bytes without an end; discarded", b.size()));
    return protocol::Measured::need_more();
  });
}

enum class Kind { Junk, Ack, Nak, Enq, Message };

Kind kind_of(const Bytes& f) {
  if (f.size() < 2 || f[0] != DLE) return Kind::Junk;
  if (f.size() == 2) {
    if (f[1] == ACK) return Kind::Ack;
    if (f[1] == NAK) return Kind::Nak;
    if (f[1] == ENQ) return Kind::Enq;
    return Kind::Junk;
  }
  return f[1] == STX ? Kind::Message : Kind::Junk;
}

// The application data of a message, or nullopt when the frame or its check is wrong.
std::optional<Bytes> app_of(const Bytes& f, Check check) {
  const std::size_t tail = check_size(check);
  if (f.size() < 4 + tail || f[f.size() - tail - 2] != DLE || f[f.size() - tail - 1] != ETX) return std::nullopt;
  Bytes app;
  for (std::size_t i = 2; i < f.size() - tail - 2; ++i) {
    if (f[i] == DLE) {
      if (i + 1 >= f.size() - tail - 2 || f[i + 1] != DLE) return std::nullopt;
      ++i;
    }
    app.push_back(f[i]);
  }
  if (check == Check::Crc) {
    if (get_le16(f, f.size() - 2) != crc16(app)) return std::nullopt;
  } else if (f.back() != bcc(app)) {
    return std::nullopt;
  }
  return app;
}

// An address field: one byte, or FFh and two bytes.
void put_field(Bytes& b, std::uint32_t v) {
  if (v < 0xFF) {
    b.push_back(static_cast<std::uint8_t>(v));
  } else {
    b.push_back(0xFF);
    put_le16(b, v);
  }
}
std::optional<std::uint32_t> get_field(const Bytes& b, std::size_t& at) {
  if (at >= b.size()) return std::nullopt;
  if (b[at] != 0xFF) return b[at++];
  if (at + 3 > b.size()) return std::nullopt;
  std::uint32_t v = get_le16(b, at + 1);
  at += 3;
  return v;
}

// ---------------------------------------------------------------------------------------------
// Commands

struct Command {
  const char* name;
  std::uint16_t code;  // CMD << 8 | FNC (FNC 0 for commands without one)
};
const Command kCommands[] = {{"logical_read", 0x0FA2},   {"logical_write", 0x0FAA}, {"logical_masked_write", 0x0FAB},
                            {"logical_read_2", 0x0FA1}, {"logical_write_2", 0x0FA9}, {"echo", 0x0600},
                            {"unprotected_read", 0x0100}, {"unprotected_write", 0x0800}};

bool has_fnc(std::uint8_t cmd) { return cmd == 0x0F || cmd == 0x06; }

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

std::string status_text(std::uint8_t s, std::uint8_t e) {
  switch (s) {
    case 0x10: return tr("STS 10: illegal command or format");
    case 0x20: return tr("STS 20: host has a problem and will not communicate");
    case 0x30: return tr("STS 30: remote node host is missing, disconnected or shut down");
    case 0x40: return tr("STS 40: host could not complete the function due to a hardware fault");
    case 0x50: return tr("STS 50: addressing problem or memory protect rungs");
    case 0x60: return tr("STS 60: function not allowed due to command protection selection");
    case 0x70: return tr("STS 70: processor is in program mode");
    case 0xF0:
      switch (e) {
        case 0x06: return tr("EXT STS 06: address does not point to something usable");
        case 0x07: return tr("EXT STS 07: file is wrong size");
        default: return tr("EXT STS {0}", hex2(e));
      }
    default: return tr("STS {0}", hex2(s));
  }
}

// Values to and from the wire, by the type of the file.
void put_value(Bytes& out, const protocol::Memory& m, std::size_t area, std::size_t i, const FileType& t) {
  if (t.value == protocol::ValueType::Real) {
    float f = static_cast<float>(m.get_real(area, i));
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    put_le32(out, u);
  } else if (t.bytes == 4) {
    put_le32(out, static_cast<std::uint32_t>(m.get(area, i)));
  } else {
    put_le16(out, static_cast<std::uint16_t>(m.get(area, i)));
  }
}
void set_value(protocol::Memory& m, std::size_t area, std::size_t i, const FileType& t, const Bytes& d, std::size_t at) {
  if (t.value == protocol::ValueType::Real) {
    std::uint32_t u = get_le32(d, at);
    float f;
    std::memcpy(&f, &u, 4);
    m.set_real(area, i, f);
  } else if (t.bytes == 4) {
    m.set(area, i, static_cast<std::int32_t>(get_le32(d, at)));
  } else {
    m.set(area, i, static_cast<std::int16_t>(get_le16(d, at)));
  }
}

struct Answer {
  std::uint8_t sts = sts::ok;
  std::uint8_t ext = 0;
  Bytes data;
  FaultRequest fault;
};

Answer process(const std::vector<File>& files, protocol::Memory& m, std::uint8_t cmd, std::uint8_t fnc, const Bytes& d) {
  Answer a;
  a.fault.function = has_fnc(cmd) ? static_cast<std::uint32_t>(cmd << 8 | fnc) : static_cast<std::uint32_t>(cmd << 8);
  auto fail = [&](std::uint8_t s, std::uint8_t e = 0) {
    a.sts = s;
    a.ext = e;
    a.data.clear();
    return a;
  };
  auto file_by_number = [&](std::uint32_t n) -> int {
    for (std::size_t i = 0; i < files.size(); ++i) {
      if (files[i].number == n) return static_cast<int>(i);
    }
    return -1;
  };

  if (cmd == 0x06) {
    if (fnc != 0x00) return fail(sts::illegal);
    a.data = d;
    return a;
  }

  if (cmd == 0x01 || cmd == 0x08) {
    // PLC-2 style: a byte address in file 9.
    const int f = file_by_number(kCifFile);
    if (d.size() < 2 || (cmd == 0x01 && d.size() != 3)) return fail(sts::illegal);
    if (f < 0 || files[static_cast<std::size_t>(f)].type->bytes != 2) return fail(sts::address);
    const File& file = files[static_cast<std::size_t>(f)];
    const std::uint32_t byte_addr = get_le16(d, 0);
    const std::size_t size = cmd == 0x01 ? d[2] : d.size() - 2;
    a.fault.area = file.name;
    a.fault.address = byte_addr / 2;
    a.fault.count = static_cast<std::uint32_t>(size / 2);
    if ((byte_addr % 2) != 0 || (size % 2) != 0 || size == 0) return fail(sts::illegal);
    if (byte_addr / 2 + size / 2 > file.elements) return fail(sts::address);
    std::lock_guard lock(m.mutex());
    for (std::size_t k = 0; k < size / 2; ++k) {
      if (cmd == 0x01) {
        put_value(a.data, m, static_cast<std::size_t>(f), byte_addr / 2 + k, *file.type);
      } else {
        set_value(m, static_cast<std::size_t>(f), byte_addr / 2 + k, *file.type, d, 2 + k * 2);
      }
    }
    return a;
  }

  if (cmd != 0x0F) return fail(sts::illegal);
  const bool three = fnc == 0xA2 || fnc == 0xAA || fnc == 0xAB;
  const bool read = fnc == 0xA2 || fnc == 0xA1;
  const bool masked = fnc == 0xAB;
  if (!three && fnc != 0xA1 && fnc != 0xA9) return fail(sts::illegal);
  std::size_t at = 0;
  if (d.empty()) return fail(sts::illegal);
  const std::uint32_t size = d[at++];
  auto number = get_field(d, at);
  if (!number || at >= d.size()) return fail(sts::illegal);
  const std::uint8_t type = d[at++];
  auto element = get_field(d, at);
  std::optional<std::uint32_t> sub = 0;
  if (three) sub = get_field(d, at);
  if (!element || !sub) return fail(sts::illegal);

  const int f = file_by_number(*number);
  const File* file = f >= 0 ? &files[static_cast<std::size_t>(f)] : nullptr;
  const FileType* ft = file ? file->type : type_of_code(type);
  const std::uint32_t per = ft ? ft->per : 1;
  a.fault.area = file ? file->name : std::string();
  a.fault.address = *element * per + *sub;
  a.fault.count = ft && ft->bytes ? size / ft->bytes : size;
  if (!file || file->type->code != type || *sub >= per) return fail(sts::ext, ext::unusable);
  if (size == 0 || size % ft->bytes != 0) return fail(sts::illegal);
  Bytes mask;
  if (masked) {
    if (at + ft->bytes > d.size() || ft->bytes != 2) return fail(sts::illegal);
    mask.assign(d.begin() + static_cast<std::ptrdiff_t>(at), d.begin() + static_cast<std::ptrdiff_t>(at + 2));
    at += 2;
  }
  if (read ? at != d.size() : d.size() - at != size) return fail(sts::illegal);
  const std::size_t start = *element * per + *sub;
  const std::size_t count = size / ft->bytes;
  if (start + count > static_cast<std::size_t>(file->elements) * per) return fail(sts::ext, ext::size);
  const auto area = static_cast<std::size_t>(f);
  std::lock_guard lock(m.mutex());
  for (std::size_t k = 0; k < count; ++k) {
    if (read) {
      put_value(a.data, m, area, start + k, *ft);
    } else if (masked) {
      const std::uint16_t mk = get_le16(mask, 0);
      const auto old = static_cast<std::uint16_t>(m.get(area, start + k));
      const std::uint16_t v = get_le16(d, at + k * 2);
      m.set(area, start + k, static_cast<std::int16_t>((old & ~mk) | (v & mk)));
    } else {
      set_value(m, area, start + k, *ft, d, at + k * ft->bytes);
    }
  }
  return a;
}

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::optional<std::uint32_t> node;  // unset: answer any
  Check check = Check::Crc;
  std::vector<File> files = default_files();
};

struct SessionState {
  protocol::FrameCutter cutter = make_cutter(Check::Crc);
  bool configured = false;  // the cutter follows the server's check setting
  Bytes last_link{DLE, NAK};  // for ENQ
  Bytes last_reply;           // for NAK
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) cfg_ = *o;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    if (!s->configured) {
      s->cutter = make_cutter(cfg_.check);
      s->configured = true;
    }
    for (auto& f : frames(s, s->cutter, data)) on_frame(s, f);
  }

 private:
  void link(const SessionPtr& s, std::uint8_t code) {
    s->last_link = Bytes{DLE, code};
    reply(s, s->last_link);
  }

  void on_frame(const SessionPtr& s, const Bytes& frame) {
    switch (kind_of(frame)) {
      case Kind::Junk:
        info(s, tr("{0} bytes that are not a {1} frame; discarded", frame.size(), "DF1"));
        return;
      case Kind::Ack:
        return;
      case Kind::Nak:
        if (s->last_reply.empty()) return;
        info(s, tr("NAK received; the last reply is sent again"));
        reply(s, s->last_reply);
        return;
      case Kind::Enq:
        reply(s, s->last_link);
        return;
      case Kind::Message:
        break;
    }
    auto app = app_of(frame, cfg_.check);
    if (!app || app->size() < 6) {
      info(s, !app ? tr("the check does not match; NAK") : tr("a message too short for DF1; NAK"));
      link(s, NAK);
      return;
    }
    link(s, ACK);
    const std::uint8_t dst = (*app)[0], src = (*app)[1], cmd = (*app)[2];
    std::uint16_t tns = get_le16(*app, 4);
    if (cfg_.node && dst != *cfg_.node) {
      info(s, tr("node {0} is not ours, no response", dst));
      return;
    }
    std::uint8_t fnc = 0;
    Bytes data;
    std::size_t at = 6;
    if (has_fnc(cmd)) {
      if (app->size() < 7) {
        at = app->size();
      } else {
        fnc = (*app)[6];
        at = 7;
      }
    }
    data.assign(app->begin() + static_cast<std::ptrdiff_t>(at), app->end());
    Answer ans = has_fnc(cmd) && app->size() < 7 ? Answer{sts::illegal, 0, {}, {}} : process(cfg_.files, memory(), cmd, fnc, data);
    if (ans.fault.function == 0) ans.fault.function = static_cast<std::uint32_t>(cmd << 8 | fnc);
    ans.fault.unit = dst;
    auto rule = select_fault(s, ans.fault);
    std::uint8_t reply_src = dst;
    std::uint8_t reply_cmd = static_cast<std::uint8_t>(cmd | 0x40);
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      if (c <= 0xFF) {
        ans.sts = static_cast<std::uint8_t>(c);
        ans.ext = 0;
      } else {
        ans.sts = sts::ext;
        ans.ext = static_cast<std::uint8_t>(c);
      }
      ans.data.clear();
    };
    faults.wrong_unit = [&] { reply_src = static_cast<std::uint8_t>(dst + 1); };
    faults.wrong_function = [&] { reply_cmd = static_cast<std::uint8_t>(reply_cmd + 1); };
    faults.wrong_transaction_id = [&] { tns = static_cast<std::uint16_t>(tns + 1); };
    faults.bad_checksum = [](Bytes& out) { out.back() ^= 0x01; };
    faults.edit(rule);
    Bytes out{src, reply_src, reply_cmd, ans.sts};
    put_le16(out, tns);
    if (ans.sts == sts::ext) out.push_back(ans.ext);
    if (ans.sts == sts::ok) out.insert(out.end(), ans.data.begin(), ans.data.end());
    Bytes b = frame_of(out, cfg_.check);
    faults.finish(rule, b);
    s->last_reply = b;
    reply(s, std::move(b), rule);
  }

  ServerConfig cfg_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  std::uint32_t node = 1;         // DST
  std::uint32_t source_node = 0;  // SRC
  Check check = Check::Crc;
};

struct Step : protocol::Request {
  std::uint8_t cmd = 0;
  std::optional<std::uint8_t> fnc;
  Bytes data;  // after FNC
  enum class Reads { Nothing, Values, Bit, Raw } reads = Reads::Nothing;
  const FileType* type = nullptr;  // for Values
  std::uint32_t count = 0;
  int bit = 0;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg), cutter_(make_cutter(cfg.check)) {}

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "DF1");
      return std::nullopt;
    }
    ++tns_;
    Bytes app{static_cast<std::uint8_t>(cfg_.node), static_cast<std::uint8_t>(cfg_.source_node), step->cmd, 0};
    put_le16(app, tns_);
    if (step->fnc) app.push_back(*step->fnc);
    app.insert(app.end(), step->data.begin(), step->data.end());
    return frame_of(app, cfg_.check);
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
    switch (kind_of(frame)) {
      case Kind::Junk:
        log(LogKind::Info, {}, tr("{0} bytes that are not a {1} frame; discarded", frame.size(), "DF1"));
        return;
      case Kind::Ack:
        return;
      case Kind::Enq:
        send_bytes(last_link_);
        return;
      case Kind::Nak:
        if (waiting()) {
          protocol::Result r;
          r.response = frame;
          r.message = tr("the server answered NAK (the message did not arrive intact)");
          complete(std::move(r));
        }
        return;
      case Kind::Message:
        break;
    }
    auto app = app_of(frame, cfg_.check);
    if (!app) {
      last_link_ = Bytes{DLE, NAK};
      send_bytes(last_link_);
      if (!waiting()) return;
      protocol::Result r;
      r.response = frame;
      r.message = tr("the check does not match the answer");
      complete(std::move(r));
      return;
    }
    last_link_ = Bytes{DLE, ACK};
    send_bytes(last_link_);
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    if (app->size() < 6) {
      protocol::Result r;
      r.response = frame;
      r.message = tr("not a {0} answer", "DF1");
      complete(std::move(r));
      return;
    }
    if (get_le16(*app, 4) != tns_) {
      log(LogKind::Info, {}, tr("an answer for transaction {0}, waiting for {1}; discarded", get_le16(*app, 4), tns_));
      return;
    }
    protocol::Result r;
    r.response = frame;
    read(step, *app, r);
    complete(std::move(r));
  }

  void read(const Step& step, const Bytes& app, protocol::Result& r) {
    const std::uint8_t cmd = app[2], s = app[3];
    if (cmd != (step.cmd | 0x40)) {
      r.message = tr("the answer's command is {0}, expected {1}", hex2(cmd), hex2(step.cmd | 0x40));
      return;
    }
    if (app[1] != cfg_.node) {
      r.message = tr("the answer is from node {0}, expected {1}", app[1], cfg_.node);
      return;
    }
    if (s != 0) {
      const std::uint8_t e = s == sts::ext && app.size() > 6 ? app[6] : 0;
      r.status = protocol::Status::Exception;
      r.exc_code = s == sts::ext ? (0xF000u | e) : s;
      r.message = status_text(s, e);
      return;
    }
    Bytes data(app.begin() + 6, app.end());
    r.status = protocol::Status::Ok;
    switch (step.reads) {
      case Step::Reads::Nothing:
        break;
      case Step::Reads::Raw:
        for (auto b : data) r.values.push_back(b);
        break;
      case Step::Reads::Bit:
        if (data.size() != 2) {
          r.status = protocol::Status::Error;
          r.message = tr("the answer has {0} bytes of data, expected {1}", data.size(), 2);
          return;
        }
        r.values.push_back((get_le16(data, 0) >> step.bit) & 1);
        break;
      case Step::Reads::Values: {
        const std::size_t n = step.type->bytes;
        if (data.size() != step.count * n) {
          r.status = protocol::Status::Error;
          r.message = tr("the answer has {0} bytes of data, expected {1}", data.size(), step.count * n);
          return;
        }
        for (std::size_t i = 0; i < step.count; ++i) {
          if (step.type->value == protocol::ValueType::Real) {
            std::uint32_t u = get_le32(data, i * 4);
            float f;
            std::memcpy(&f, &u, 4);
            r.values.push_back(static_cast<double>(f));
          } else if (n == 4) {
            r.values.push_back(static_cast<std::int32_t>(get_le32(data, i * 4)));
          } else {
            r.values.push_back(static_cast<std::int16_t>(get_le16(data, i * 2)));
          }
        }
        break;
      }
    }
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_;
  std::uint16_t tns_ = 0;
  Bytes last_link_{DLE, ACK};
};

// ---------------------------------------------------------------------------------------------
// The protocol

// "N7:0", "T4:1.ACC", "B3:2/5", "B3/37", "F8:3"
struct Address {
  const FileType* type;
  std::uint32_t file;
  std::uint32_t element;
  std::uint32_t sub = 0;
  std::optional<int> bit;
};

Address address_of(const YAML::Node& n, const std::string& what) {
  std::string t = text(n, what);
  for (auto& c : t) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  auto bad = [&]() { fail(n, "\"{0}\" is not a DF1 address (N7:0, F8:2, T4:1.ACC, B3:2/5, B3/37)", n.Scalar()); };
  Address a{};
  std::string head = t, rest;
  auto colon = t.find(':');
  auto slash = t.find('/');
  if (colon != std::string::npos) {
    head = t.substr(0, colon);
    rest = t.substr(colon + 1);
  } else if (slash != std::string::npos) {
    head = t.substr(0, slash);
  } else {
    bad();
  }
  std::string prefix;
  if (!split_file(head, prefix, a.file)) bad();
  a.type = type_of_prefix(prefix);
  if (!a.type) bad();
  auto number = [&](const std::string& s, std::uint32_t max) -> std::uint32_t {
    if (s.empty() || s.size() > 5 || s.find_first_not_of("0123456789") != std::string::npos) bad();
    unsigned long v = std::stoul(s);
    if (v > max) bad();
    return static_cast<std::uint32_t>(v);
  };
  if (colon == std::string::npos) {  // B3/37: a bit counted from the start of the file
    if (a.type->bytes != 2 || a.type->per != 1) bad();
    std::uint32_t b = number(t.substr(slash + 1), 0xFFFFF);
    a.element = b / 16;
    a.bit = static_cast<int>(b % 16);
    if (a.element > 0xFFFF) bad();
    return a;
  }
  auto bs = rest.find('/');
  std::string elem = rest.substr(0, bs);
  if (bs != std::string::npos) {
    if (a.type->bytes != 2) bad();
    a.bit = static_cast<int>(number(rest.substr(bs + 1), 15));
  }
  auto dot = elem.find('.');
  if (dot != std::string::npos) {
    std::string s = elem.substr(dot + 1);
    elem = elem.substr(0, dot);
    if (a.type->per != 3) bad();
    if (s == "PRE" || s == "LEN") {
      a.sub = 1;
    } else if (s == "ACC" || s == "POS") {
      a.sub = 2;
    } else if (s == "CON" || s == "CTL") {
      a.sub = 0;
    } else {
      a.sub = number(s, 2);
    }
  }
  a.element = number(elem, 0xFFFF);
  return a;
}

Check parse_check(const YAML::Node& n) {
  std::string t = text(n, "check");
  if (t == "crc" || t == "CRC") return Check::Crc;
  if (t == "bcc" || t == "BCC") return Check::Bcc;
  fail(n, "check is crc or bcc");
}

class Df1Protocol : public protocol::Protocol {
 public:
  std::string name() const override { return "df1"; }
  std::string title() const override { return "Allen-Bradley DF1"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"serial", "tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"node", "source_node", "check"}; }
  std::vector<std::string> server_keys() const override { return {"node", "check", "files"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("node", tr("Node"), 0, 255, "1"),
      protocol::number_field("source_node", tr("Source node"), 0, 255, "0"),
      protocol::choice_field("check", tr("Error check"), {{"crc", "CRC"}, {"bcc", "BCC"}})};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("node", tr("Node"), 0, 255, tr("any")),
      protocol::choice_field("check", tr("Error check"), {{"crc", "CRC"}, {"bcc", "BCC"}})};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["node"]) o->node = static_cast<std::uint32_t>(integer_in(root["node"], "node", 0, 255));
    if (root["source_node"]) o->source_node = static_cast<std::uint32_t>(integer_in(root["source_node"], "source_node", 0, 255));
    if (root["check"]) o->check = parse_check(root["check"]);
    return o;
  }

  // files: { N7: 256, F8: 64, T4: 20, N10: 100 } (elements of each data file; the default is
  // O0 I1 S2 B3 T4 C5 R6 N7 F8 N9 with 256 elements each)
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (!node || !node.IsMap()) return o;
    if (node["node"]) o->node = static_cast<std::uint32_t>(integer_in(node["node"], "node", 0, 255));
    if (node["check"]) o->check = parse_check(node["check"]);
    if (const auto f = node["files"]) {
      if (!f.IsMap() || f.size() == 0) fail(f, "files is a map of data files and their elements ({0})", "N7: 256, F8: 64");
      o->files.clear();
      for (const auto& kv : f) {
        std::string name = text(kv.first, "file");
        std::string prefix;
        std::uint32_t number = 0;
        const FileType* type = nullptr;
        if (split_file(name, prefix, number)) type = type_of_prefix(prefix);
        if (!type) fail(kv.first, "\"{0}\" is not a data file (O, I, S, B, T, C, R, N, F or L and its number: N7)", name);
        for (const auto& e : o->files) {
          if (e.number == number) fail(kv.first, "file number {0} is used twice", number);
        }
        auto elements = static_cast<std::uint32_t>(integer_in(kv.second, "elements", 1, 0xFFFF));
        o->files.push_back({prefix + std::to_string(number), type, number, elements});
      }
      std::sort(o->files.begin(), o->files.end(), [](const File& a, const File& b) { return a.number < b.number; });
    }
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "O0") return tr("Output");
    if (n == "I1") return tr("Input");
    if (n == "S2") return tr("Status");
    if (n == "B3") return tr("Bit");
    if (n == "T4") return tr("Timer");
    if (n == "C5") return tr("Counter");
    if (n == "R6") return tr("Control");
    if (n == "N7") return tr("Integer");
    if (n == "F8") return tr("Floating point");
    if (n == "N9") return tr("Integer");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "logical_read") return tr("Protected typed logical read (3 address fields)");
    if (n == "logical_write") return tr("Protected typed logical write (3 address fields)");
    if (n == "logical_masked_write") return tr("Protected typed logical masked write");
    if (n == "logical_read_2") return tr("Protected typed logical read (2 address fields)");
    if (n == "logical_write_2") return tr("Protected typed logical write (2 address fields)");
    if (n == "echo") return tr("Echo");
    if (n == "unprotected_read") return tr("Unprotected read");
    if (n == "unprotected_write") return tr("Unprotected write");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options& o) const override {
    if (const auto* c = dynamic_cast<const ServerConfig*>(&o)) return areas_of(c->files);
    return areas_of(default_files());
  }

  // { read: "N7:0", count: 10 } | { write: "N7:0", values: [1, 2] } | { read: "B3:0/5" } |
  // { write: "B3/37", value: 1 } (a bit: masked write) | { echo: "TEXT" } |
  // { unprotected_read: 10, count: 2 } | { unprotected_write: 10, values: [...] } (words of file 9) |
  // { raw: "0F A2 02 07 89 00 00" } (CMD, FNC and the data; values are the answer's data bytes)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    static const char* kKinds = "read, write, echo, unprotected_read, unprotected_write, raw";
    if (!n.IsMap()) fail(n, "request must be a map: {0}", kKinds);
    check_keys(n, {"read", "write", "count", "value", "values", "echo", "unprotected_read", "unprotected_write", "raw"});
    auto step = std::make_shared<Step>();
    if (n["raw"]) {
      auto b = parse_hex(text(n["raw"], "raw"));
      if (!b || b->empty()) fail(n["raw"], "raw is CMD, FNC and the data in hex (\"0F A2 02 07 89 00 00\")");
      step->cmd = (*b)[0];
      std::size_t at = 1;
      if (has_fnc(step->cmd) && b->size() > 1) step->fnc = (*b)[at++];
      step->data.assign(b->begin() + static_cast<std::ptrdiff_t>(at), b->end());
      step->reads = Step::Reads::Raw;
      return step;
    }
    if (n["echo"]) {
      std::string t = text(n["echo"], "echo");
      step->cmd = 0x06;
      step->fnc = 0x00;
      step->data.assign(t.begin(), t.end());
      step->reads = Step::Reads::Raw;
      return step;
    }
    auto values_of = [&](const FileType& type) {
      const YAML::Node v = n["values"] ? n["values"] : n["value"];
      if (!v) fail(n, "write needs value or values");
      Bytes out;
      for (const auto& x : number_list(v)) {
        if (type.value == protocol::ValueType::Real) {
          float f = static_cast<float>(x.get<double>());
          std::uint32_t u;
          std::memcpy(&u, &f, 4);
          put_le32(out, u);
        } else if (!x.is_number_integer() && !x.is_number_unsigned()) {
          fail(v, "{0} must be a whole number", "value");
        } else if (type.bytes == 4) {
          auto i = x.get<long long>();
          if (i < -2147483648LL || i > 4294967295LL) fail(v, "{0} must be {1}..{2}", "value", -2147483648LL, 4294967295LL);
          put_le32(out, static_cast<std::uint32_t>(i));
        } else {
          auto i = x.get<long long>();
          if (i < -32768 || i > 65535) fail(v, "{0} must be {1}..{2}", "value", -32768, 65535);
          put_le16(out, static_cast<std::uint16_t>(i));
        }
      }
      if (out.empty() || out.size() > 0xFF) fail(v, "values must be 1..{0} bytes on the wire", 255);
      return out;
    };
    static const FileType kWord = {"N", 0x89, protocol::ValueType::Int, 1, 2};
    if (n["unprotected_read"] || n["unprotected_write"]) {
      const bool rd = static_cast<bool>(n["unprotected_read"]);
      const YAML::Node a = rd ? n["unprotected_read"] : n["unprotected_write"];
      auto word = static_cast<std::uint32_t>(integer_in(a, rd ? "unprotected_read" : "unprotected_write", 0, 0x7FFF));
      step->cmd = rd ? 0x01 : 0x08;
      put_le16(step->data, word * 2);
      if (rd) {
        auto count = static_cast<std::uint32_t>(n["count"] ? integer_in(n["count"], "count", 1, 127) : 1);
        step->data.push_back(static_cast<std::uint8_t>(count * 2));
        step->reads = Step::Reads::Values;
        step->type = &kWord;
        step->count = count;
      } else {
        Bytes v = values_of(kWord);
        step->data.insert(step->data.end(), v.begin(), v.end());
      }
      return step;
    }
    const bool rd = static_cast<bool>(n["read"]);
    const YAML::Node target = rd ? n["read"] : n["write"];
    if (!target) fail(n, "request must be a map: {0}", kKinds);
    Address a = address_of(target, rd ? "read" : "write");
    step->cmd = 0x0F;
    auto head = [&](std::uint32_t size) {
      Bytes h{static_cast<std::uint8_t>(size)};
      put_field(h, a.file);
      h.push_back(a.type->code);
      put_field(h, a.element);
      put_field(h, a.sub);
      return h;
    };
    if (a.bit) {
      if (n["count"]) fail(n["count"], "count is not used with a bit address");
      if (rd) {
        step->fnc = 0xA2;
        step->data = head(2);
        step->reads = Step::Reads::Bit;
        step->bit = *a.bit;
        return step;
      }
      const YAML::Node v = n["value"] ? n["value"] : n["values"];
      if (!v) fail(n, "write needs value or values");
      auto list = number_list(v);
      if (list.size() != 1 || !list[0].is_number_integer() || list[0].get<long long>() < 0 || list[0].get<long long>() > 1)
        fail(v, "a bit's value is 0 or 1");
      step->fnc = 0xAB;
      step->data = head(2);
      put_le16(step->data, 1u << *a.bit);
      put_le16(step->data, list[0].get<long long>() ? (1u << *a.bit) : 0u);
      return step;
    }
    if (rd) {
      auto count = static_cast<std::uint32_t>(n["count"] ? integer_in(n["count"], "count", 1, 0xFF / a.type->bytes) : 1);
      step->fnc = 0xA2;
      step->data = head(count * a.type->bytes);
      step->reads = Step::Reads::Values;
      step->type = a.type;
      step->count = count;
      return step;
    }
    Bytes v = values_of(*a.type);
    step->fnc = 0xAA;
    step->data = head(static_cast<std::uint32_t>(v.size()));
    step->data.insert(step->data.end(), v.begin(), v.end());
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
                                        FaultAction::WrongTransactionId, FaultAction::BadChecksum});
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<Df1Protocol>(); }

}  // namespace sekimori::df1
