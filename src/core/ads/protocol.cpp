// Beckhoff ADS over AMS/TCP (TwinCAT 2 / 3), built on the protocol SDK. The server plays a TwinCAT
// PLC runtime: its symbols are the server file's tags, and it also has the %M / %I / %Q memory.
//
//   AMS/TCP header: reserved(2) = 0, length(4) of what follows
//   AMS header:     target NetId(6) port(2) source NetId(6) port(2) command(2) state flags(2)
//                   data length(4) error code(4) invoke id(4), then the data
// Numbers are little-endian. A request has state flags 0004h, a response 0005h; the response swaps
// target and source and keeps the command and invoke id. The error code is the router's (6: target
// port not found, 7: target machine not found); ADS errors are the result at the start of the data.
//
// Commands:
//   1 ReadDeviceInfo  -> result, major(1), minor(1), build(2), name(16)
//   2 Read            group(4) offset(4) length(4) -> result, length(4), data
//   3 Write           group offset length data -> result
//   4 ReadState       -> result, ADS state(2), device state(2)
//   5 WriteControl    ADS state(2) device state(2) length(4) data -> result
//   9 ReadWrite       group offset read length(4) write length(4) data -> result, length, data
//   6 / 7 / 8 (notifications) are answered 0701h (service not supported).
// Index groups: 4020h / 4021h %M bytes / bits, F020h / F021h %I, F030h / F031h %Q, 4040h the
// symbols' memory, F003h handle by name, F004h value by name, F005h value by handle, F006h release
// handle, F008h symbol version, F009h symbol info by name, F080h / F081h / F082h sum read / write /
// read-write (offset: the number of sub-requests).
#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "byte_order.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::ads {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 48898;
constexpr std::size_t kHeader = 6 + 32;
constexpr std::size_t kMaxFrame = 1 << 20;

namespace cmd {
constexpr std::uint16_t device_info = 1, read = 2, write = 3, read_state = 4, write_control = 5, add_note = 6,
                        del_note = 7, note = 8, read_write = 9;
}
namespace grp {
constexpr std::uint32_t m_bytes = 0x4020, m_bits = 0x4021, symbols = 0x4040, handle_by_name = 0xF003,
                        value_by_name = 0xF004, value_by_handle = 0xF005, release_handle = 0xF006, sym_version = 0xF008,
                        info_by_name = 0xF009, i_bytes = 0xF020, i_bits = 0xF021, q_bytes = 0xF030, q_bits = 0xF031,
                        sum_read = 0xF080, sum_write = 0xF081, sum_read_write = 0xF082;
}
namespace err {
constexpr std::uint32_t ok = 0, port = 0x6, machine = 0x7, service = 0x701, group = 0x702, offset = 0x703,
                        access = 0x704, size = 0x705, data = 0x706, symbol = 0x710;
}

struct Command {
  const char* name;
  std::uint16_t code;
};
const Command kCommands[] = {{"read_device_info", cmd::device_info}, {"read", cmd::read}, {"write", cmd::write},
                             {"read_state", cmd::read_state},       {"write_control", cmd::write_control},
                             {"add_notification", cmd::add_note},    {"delete_notification", cmd::del_note},
                             {"notification", cmd::note},            {"read_write", cmd::read_write}};

std::string command_text(std::uint32_t code) {
  for (const auto& c : kCommands) {
    if (c.code == code) return c.name;
  }
  return std::to_string(code);
}

std::string hex_code(std::uint32_t v) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "0x%X", v);
  return buf;
}

std::string error_text(std::uint32_t e) {
  switch (e) {
    case err::port: return tr("ADS error 0x6: target port not found");
    case err::machine: return tr("ADS error 0x7: target machine not found");
    case err::service: return tr("ADS error 0x701: service not supported");
    case err::group: return tr("ADS error 0x702: invalid index group");
    case err::offset: return tr("ADS error 0x703: invalid index offset");
    case err::access: return tr("ADS error 0x704: reading or writing not permitted");
    case err::size: return tr("ADS error 0x705: parameter size not correct");
    case err::data: return tr("ADS error 0x706: invalid data values");
    case err::symbol: return tr("ADS error 0x710: symbol not found");
    default: return tr("ADS error {0}", hex_code(e));
  }
}

// ---------------------------------------------------------------------------------------------
// Types

struct Type {
  const char* name;
  protocol::ValueType value;
  std::uint32_t bytes;
  std::uint32_t ads;  // ADST_*
};
const Type kTypes[] = {
    {"BOOL", protocol::ValueType::Bool, 1, 33},    {"SINT", protocol::ValueType::SInt, 1, 16},
    {"USINT", protocol::ValueType::USInt, 1, 17},  {"BYTE", protocol::ValueType::USInt, 1, 17},
    {"INT", protocol::ValueType::Int, 2, 2},       {"UINT", protocol::ValueType::UInt, 2, 18},
    {"WORD", protocol::ValueType::UInt, 2, 18},    {"DINT", protocol::ValueType::DInt, 4, 3},
    {"UDINT", protocol::ValueType::UDInt, 4, 19},  {"DWORD", protocol::ValueType::UDInt, 4, 19},
    {"LINT", protocol::ValueType::LInt, 8, 20},    {"ULINT", protocol::ValueType::ULInt, 8, 21},
    {"LWORD", protocol::ValueType::ULInt, 8, 21},  {"REAL", protocol::ValueType::Real, 4, 4},
    {"LREAL", protocol::ValueType::LReal, 8, 5},   {"STRING", protocol::ValueType::USInt, 1, 30},
};
const Type* kString = &kTypes[15];
const Type* kByte = &kTypes[2];
constexpr std::uint32_t kStringBytes = 81;  // STRING(80) and its terminating zero

std::string upper(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

const Type* type_named(const std::string& t) {
  const std::string u = upper(t);
  for (const auto& x : kTypes) {
    if (u == x.name) return &x;
  }
  return nullptr;
}

// One element to bytes and back.
void put(Bytes& out, const protocol::Memory& m, std::size_t area, std::size_t i, const Type& t) {
  if (t.value == protocol::ValueType::Real) {
    float f = static_cast<float>(m.get_real(area, i));
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    put_le32(out, u);
  } else if (t.value == protocol::ValueType::LReal) {
    double d = m.get_real(area, i);
    std::uint64_t u;
    std::memcpy(&u, &d, 8);
    put_le64(out, u);
  } else {
    auto v = static_cast<std::uint64_t>(m.get(area, i));
    for (std::uint32_t k = 0; k < t.bytes; ++k) out.push_back(static_cast<std::uint8_t>(v >> (8 * k)));
  }
}
void take(protocol::Memory& m, std::size_t area, std::size_t i, const Type& t, const Bytes& d, std::size_t at) {
  if (t.value == protocol::ValueType::Real) {
    std::uint32_t u = get_le32(d, at);
    float f;
    std::memcpy(&f, &u, 4);
    m.set_real(area, i, f);
  } else if (t.value == protocol::ValueType::LReal) {
    std::uint64_t u = get_le64(d, at);
    double v;
    std::memcpy(&v, &u, 8);
    m.set_real(area, i, v);
  } else {
    std::uint64_t v = 0;
    for (std::uint32_t k = 0; k < t.bytes; ++k) v |= static_cast<std::uint64_t>(d[at + k]) << (8 * k);
    // sign-extend to the type's width; Memory::set stores modulo the width
    std::int64_t s = static_cast<std::int64_t>(v);
    if (t.bytes < 8 && (v >> (8 * t.bytes - 1)) & 1) s = static_cast<std::int64_t>(v | (~0ULL << (8 * t.bytes)));
    m.set(area, i, s);
  }
}

// ---------------------------------------------------------------------------------------------
// The server's symbols and memory

struct Tag {
  std::string name;
  const Type* type;
  std::uint32_t count = 1;  // elements (an array), or 1
  bool array = false;
  std::uint32_t offset = 0;  // in index group 4040h
  std::uint32_t size() const { return type == kString ? kStringBytes : count * type->bytes; }
  std::string type_text() const {
    if (type == kString) return "STRING(80)";
    return array ? "ARRAY [0.." + std::to_string(count - 1) + "] OF " + type->name : type->name;
  }
};

struct ServerConfig : protocol::Options {
  std::vector<Tag> tags;
  std::uint32_t m_size = 4096, i_size = 1024, q_size = 1024;
  std::optional<std::string> net_id;  // unset: answer any
  std::optional<std::uint32_t> ams_port;
};

std::vector<protocol::AreaInfo> areas_of(const ServerConfig& c) {
  std::vector<protocol::AreaInfo> out;
  for (const auto& t : c.tags) out.push_back({t.name, t.type->value, t.type == kString ? kStringBytes : t.count});
  if (c.m_size) out.push_back({"%M", protocol::ValueType::USInt, c.m_size});
  if (c.i_size) out.push_back({"%I", protocol::ValueType::USInt, c.i_size});
  if (c.q_size) out.push_back({"%Q", protocol::ValueType::USInt, c.q_size});
  return out;
}

// "1.2.3.4.1.1" <-> 6 bytes
std::optional<Bytes> parse_net_id(const std::string& t) {
  Bytes out;
  std::size_t at = 0;
  for (int i = 0; i < 6; ++i) {
    std::size_t end = t.find('.', at);
    if ((end == std::string::npos) != (i == 5)) return std::nullopt;
    std::string part = t.substr(at, end == std::string::npos ? std::string::npos : end - at);
    if (part.empty() || part.size() > 3 || part.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    int v = std::stoi(part);
    if (v > 255) return std::nullopt;
    out.push_back(static_cast<std::uint8_t>(v));
    at = end + 1;
  }
  return out;
}
std::string net_id_text(const Bytes& b, std::size_t at) {
  std::string out;
  for (int i = 0; i < 6; ++i) out += (i ? "." : "") + std::to_string(b[at + static_cast<std::size_t>(i)]);
  return out;
}

// A place: an area of the memory and a byte range in it.
struct Place {
  std::size_t area;
  const Type* type;
  std::uint32_t first = 0;  // byte offset in the area's bytes
  std::uint32_t size = 0;   // bytes
};

struct Answer {
  std::uint32_t result = err::ok;
  Bytes data;  // after the result
  FaultRequest fault;
};

// ---------------------------------------------------------------------------------------------
// Server

struct SessionState {
  protocol::FrameCutter cutter = protocol::FrameCutter([](const Bytes& b) {
    if (b.size() < 6) return protocol::Measured::need_more();
    const std::uint32_t n = get_le32(b, 2);
    if (n > kMaxFrame) return protocol::Measured::bad(tr("an AMS/TCP length of {0}; the connection is out of step", n));
    return protocol::Measured::frame(6 + n);
  });
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) cfg_ = *o;
    std::size_t k = cfg_.tags.size();
    if (cfg_.m_size) m_area_ = k++;
    if (cfg_.i_size) i_area_ = k++;
    if (cfg_.q_size) q_area_ = k++;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    for (auto& f : frames(s, s->cutter, data)) on_frame(s, f);
  }

 private:
  // Bytes of a place, and writing them back (a range inside elements is read or patched whole).
  Bytes get_bytes(const Place& p) {
    auto& m = memory();
    const std::uint32_t e = p.type->bytes;
    Bytes all;
    for (std::uint32_t i = p.first / e; i <= (p.first + p.size - 1) / e; ++i) put(all, m, p.area, i, *p.type);
    const std::uint32_t skip = p.first % e;
    return Bytes(all.begin() + skip, all.begin() + skip + p.size);
  }
  void set_bytes(const Place& p, const Bytes& d, std::size_t at) {
    auto& m = memory();
    const std::uint32_t e = p.type->bytes;
    const std::uint32_t first = p.first / e;
    Bytes all = get_bytes(Place{p.area, p.type, first * e, ((p.first + p.size - 1) / e - first + 1) * e});
    std::copy(d.begin() + static_cast<std::ptrdiff_t>(at), d.begin() + static_cast<std::ptrdiff_t>(at + p.size),
              all.begin() + (p.first % e));
    for (std::uint32_t i = 0; i * e < all.size(); ++i) take(m, p.area, first + i, *p.type, all, i * e);
  }

  std::optional<std::size_t> find_tag(const std::string& name) const {
    const std::string u = upper(name);
    for (std::size_t i = 0; i < cfg_.tags.size(); ++i) {
      if (upper(cfg_.tags[i].name) == u) return i;
    }
    return std::nullopt;
  }

  // "MAIN.Counter" or "MAIN.Values[3]"
  std::optional<Place> place_of_name(std::string name, FaultRequest& f) const {
    while (!name.empty() && name.back() == '\0') name.pop_back();
    std::optional<std::uint32_t> index;
    if (!name.empty() && name.back() == ']') {
      auto open = name.rfind('[');
      std::string n = open == std::string::npos ? "" : name.substr(open + 1, name.size() - open - 2);
      if (n.empty() || n.size() > 9 || n.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
      index = static_cast<std::uint32_t>(std::stoul(n));
      name = name.substr(0, open);
    }
    auto t = find_tag(name);
    if (!t) return std::nullopt;
    const Tag& tag = cfg_.tags[*t];
    f.area = tag.name;
    if (index) {
      if (!tag.array || *index >= tag.count) return std::nullopt;
      f.address = *index;
      return Place{*t, tag.type, *index * tag.type->bytes, tag.type->bytes};
    }
    f.address = 0;
    f.count = tag.type == kString ? 1 : tag.count;
    return Place{*t, tag.type == kString ? kByte : tag.type, 0, tag.size()};
  }

  // An index group and offset with a length: %M / %I / %Q bytes or bits, or the symbols' memory.
  std::uint32_t place_of_index(std::uint32_t group, std::uint32_t offset, std::uint32_t length, Place& p, bool& bits,
                               FaultRequest& f) {
    bits = false;
    std::optional<std::size_t> area;
    switch (group) {
      case grp::m_bits: bits = true; [[fallthrough]];
      case grp::m_bytes: area = m_area_; break;
      case grp::i_bits: bits = true; [[fallthrough]];
      case grp::i_bytes: area = i_area_; break;
      case grp::q_bits: bits = true; [[fallthrough]];
      case grp::q_bytes: area = q_area_; break;
      case grp::symbols: {
        for (std::size_t i = 0; i < cfg_.tags.size(); ++i) {
          const Tag& t = cfg_.tags[i];
          if (offset < t.offset || offset >= t.offset + t.size()) continue;
          if (offset + length > t.offset + t.size()) return err::size;
          const Type* type = t.type == kString ? kByte : t.type;
          p = Place{i, type, offset - t.offset, length};
          f.area = t.name;
          f.address = (offset - t.offset) / type->bytes;
          f.count = std::max<std::uint32_t>(1, length / type->bytes);
          return err::ok;
        }
        return err::offset;
      }
      default: return err::group;
    }
    if (!area) return err::group;
    const auto& info = memory().areas()[*area];
    f.area = info.name;
    f.address = bits ? offset / 8 : offset;
    f.count = bits ? (length + 7) / 8 : length;
    const std::uint64_t end = bits ? (static_cast<std::uint64_t>(offset) + length + 7) / 8 : static_cast<std::uint64_t>(offset) + length;
    if (end > info.size) return err::offset;
    p = Place{*area, kByte, offset, length};
    return err::ok;
  }

  // Read: the bytes, or an error.
  std::uint32_t do_read(std::uint32_t group, std::uint32_t offset, std::uint32_t length, Bytes& out, FaultRequest& f) {
    if (group == grp::value_by_handle) {
      auto h = handle(offset);
      if (!h) return err::symbol;
      f.area = memory().areas()[h->area].name;
      f.address = h->first / h->type->bytes;
      f.count = std::max<std::uint32_t>(1, h->size / h->type->bytes);
      Place p = *h;
      p.size = std::min(length, h->size);  // a longer read gets the symbol (pyads reads a STRING as 1024 bytes)
      if (p.size) out = get_bytes(p);
      return err::ok;
    }
    if (group == grp::sym_version) {
      out.assign(length, 0);
      if (length) out[0] = 1;
      return err::ok;
    }
    Place p{};
    bool bits = false;
    if (length == 0) return err::size;
    std::uint32_t e = place_of_index(group, offset, length, p, bits, f);
    if (e) return e;
    if (!bits) {
      out = get_bytes(p);
      return err::ok;
    }
    for (std::uint32_t k = 0; k < length; ++k) {
      const std::uint32_t bit = offset + k;
      out.push_back(static_cast<std::uint8_t>((memory().get(p.area, bit / 8) >> (bit % 8)) & 1));
    }
    return err::ok;
  }

  std::uint32_t do_write(std::uint32_t group, std::uint32_t offset, const Bytes& d, std::size_t at, std::uint32_t length,
                         FaultRequest& f) {
    if (group == grp::value_by_handle) {
      auto h = handle(offset);
      if (!h) return err::symbol;
      f.area = memory().areas()[h->area].name;
      f.address = h->first / h->type->bytes;
      f.count = std::max<std::uint32_t>(1, h->size / h->type->bytes);
      if (length == 0 || length > h->size) return err::size;
      Place p = *h;
      p.size = length;  // a shorter write sets the start (a STRING and its zero)
      set_bytes(p, d, at);
      return err::ok;
    }
    if (group == grp::release_handle) {
      if (length < 4) return err::size;
      const std::uint32_t id = get_le32(d, at);
      if (!handle(id)) return err::symbol;
      handles_[id - 1].reset();
      return err::ok;
    }
    Place p{};
    bool bits = false;
    if (length == 0) return err::size;
    std::uint32_t e = place_of_index(group, offset, length, p, bits, f);
    if (e) return e;
    if (!bits) {
      set_bytes(p, d, at);
      return err::ok;
    }
    for (std::uint32_t k = 0; k < length; ++k) {
      const std::uint32_t bit = offset + k;
      auto v = static_cast<std::uint8_t>(memory().get(p.area, bit / 8));
      v = d[at + k] ? static_cast<std::uint8_t>(v | (1u << (bit % 8))) : static_cast<std::uint8_t>(v & ~(1u << (bit % 8)));
      memory().set(p.area, bit / 8, v);
    }
    return err::ok;
  }

  std::uint32_t do_read_write(std::uint32_t group, std::uint32_t offset, std::uint32_t rlen, const Bytes& d,
                              std::size_t at, std::uint32_t wlen, Bytes& out, FaultRequest& f) {
    const std::string name(d.begin() + static_cast<std::ptrdiff_t>(at), d.begin() + static_cast<std::ptrdiff_t>(at + wlen));
    switch (group) {
      case grp::handle_by_name: {
        auto p = place_of_name(name, f);
        if (!p) return err::symbol;
        if (rlen < 4) return err::size;
        handles_.push_back(*p);
        put_le32(out, static_cast<std::uint32_t>(handles_.size()));
        return err::ok;
      }
      case grp::value_by_name: {
        auto p = place_of_name(name, f);
        if (!p) return err::symbol;
        if (rlen == 0) return err::size;
        p->size = std::min(rlen, p->size);
        out = get_bytes(*p);
        return err::ok;
      }
      case grp::info_by_name: {
        FaultRequest ignore;
        auto p = place_of_name(name, ignore);
        if (!p) return err::symbol;
        f.area = ignore.area;
        std::string n = name;
        while (!n.empty() && n.back() == '\0') n.pop_back();
        const Tag& t = cfg_.tags[p->area];
        const bool element = p->size != t.size() || n.back() == ']';
        const std::string type = element ? t.type->name : t.type_text();
        const std::uint32_t ads_type = element || !t.array ? t.type->ads : 65;  // ADST_BIGTYPE for an array
        Bytes e;
        put_le32(e, 0);
        put_le32(e, grp::symbols);
        put_le32(e, t.offset + p->first);
        put_le32(e, p->size);
        put_le32(e, ads_type);
        put_le32(e, 0x8);  // flags: 8, as pyads' example shows for a plain variable (unverified)
        put_le16(e, n.size());
        put_le16(e, type.size());
        put_le16(e, 0);
        e.insert(e.end(), n.begin(), n.end());
        e.push_back(0);
        e.insert(e.end(), type.begin(), type.end());
        e.push_back(0);
        e.push_back(0);
        const auto total = static_cast<std::uint32_t>(e.size());
        e[0] = static_cast<std::uint8_t>(total);
        e[1] = static_cast<std::uint8_t>(total >> 8);
        if (rlen < e.size()) return err::size;
        out = e;
        return err::ok;
      }
      case grp::sum_read:
      case grp::sum_write:
      case grp::sum_read_write: {
        const std::size_t head = group == grp::sum_read_write ? 16 : 12;
        if (offset == 0 || offset > 500 || static_cast<std::size_t>(offset) * head > wlen) return err::size;
        Bytes results, datas;
        std::size_t data_at = at + offset * head;
        const std::size_t data_end = at + wlen;
        for (std::uint32_t k = 0; k < offset; ++k) {
          const std::size_t h = at + k * head;
          const std::uint32_t g = get_le32(d, h), o = get_le32(d, h + 4), n = get_le32(d, h + 8);
          const std::uint32_t wn = group == grp::sum_read_write ? get_le32(d, h + 12) : group == grp::sum_write ? n : 0;
          if (data_at + wn > data_end) return err::size;
          FaultRequest sub;
          Bytes got;
          std::uint32_t e;
          if (group == grp::sum_read) {
            e = do_read(g, o, n, got, sub);
            if (e) got.assign(n, 0);  // the data keeps its place
          } else if (group == grp::sum_write) {
            e = do_write(g, o, d, data_at, n, sub);
          } else {
            e = do_read_write(g, o, n, d, data_at, wn, got, sub);
          }
          data_at += wn;
          put_le32(results, e);
          if (group == grp::sum_read_write) put_le32(results, got.size());
          datas.insert(datas.end(), got.begin(), got.end());
          if (k == 0) f = sub;
        }
        out = results;
        out.insert(out.end(), datas.begin(), datas.end());
        return err::ok;
      }
      default: {
        // a plain read-write: the write, then the read
        if (wlen) {
          std::uint32_t e = do_write(group, offset, d, at, wlen, f);
          if (e) return e;
        }
        return rlen ? do_read(group, offset, rlen, out, f) : err::ok;
      }
    }
  }

  std::optional<Place> handle(std::uint32_t id) const {
    if (id == 0 || id > handles_.size()) return std::nullopt;
    return handles_[id - 1];
  }

  Answer process(std::uint16_t command, const Bytes& d) {
    Answer a;
    a.fault.function = command;
    std::lock_guard lock(memory().mutex());
    switch (command) {
      case cmd::device_info: {
        a.data = {3, 1};
        put_le16(a.data, 4024);
        std::string name = "Plc30 App";
        name.resize(16, '\0');
        a.data.insert(a.data.end(), name.begin(), name.end());
        return a;
      }
      case cmd::read: {
        if (d.size() != 12) return a.result = err::size, a;
        Bytes out;
        a.result = do_read(get_le32(d, 0), get_le32(d, 4), get_le32(d, 8), out, a.fault);
        if (a.result == err::ok) {
          put_le32(a.data, out.size());
          a.data.insert(a.data.end(), out.begin(), out.end());
        }
        return a;
      }
      case cmd::write: {
        if (d.size() < 12 || d.size() - 12 != get_le32(d, 8)) return a.result = err::size, a;
        a.result = do_write(get_le32(d, 0), get_le32(d, 4), d, 12, get_le32(d, 8), a.fault);
        return a;
      }
      case cmd::read_state:
        put_le16(a.data, ads_state_);
        put_le16(a.data, device_state_);
        return a;
      case cmd::write_control:
        if (d.size() < 8) return a.result = err::size, a;
        ads_state_ = get_le16(d, 0);
        device_state_ = get_le16(d, 2);
        return a;
      case cmd::read_write: {
        if (d.size() < 16 || d.size() - 16 != get_le32(d, 12)) return a.result = err::size, a;
        Bytes out;
        a.result = do_read_write(get_le32(d, 0), get_le32(d, 4), get_le32(d, 8), d, 16, get_le32(d, 12), out, a.fault);
        if (a.result == err::ok) {
          put_le32(a.data, out.size());
          a.data.insert(a.data.end(), out.begin(), out.end());
        }
        return a;
      }
      default:
        a.result = err::service;
        return a;
    }
  }

  void on_frame(const SessionPtr& s, const Bytes& f) {
    if (f.size() < kHeader || get_le32(f, 26) != f.size() - kHeader) {
      info(s, tr("{0} bytes that are not a {1} frame; discarded", f.size(), "AMS/TCP"));
      return;
    }
    const std::uint16_t command = get_le16(f, 6 + 16);
    const std::uint16_t flags = get_le16(f, 6 + 18);
    std::uint32_t invoke = get_le32(f, 6 + 28);
    if (flags & 0x0001) {
      info(s, tr("a response, not a request; discarded"));
      return;
    }
    const Bytes data(f.begin() + kHeader, f.end());
    std::uint32_t router = 0;
    Answer ans;
    const std::string target = net_id_text(f, 6);
    const std::uint16_t target_port = get_le16(f, 12);
    if (cfg_.net_id && target != *cfg_.net_id) {
      router = err::machine;
    } else if (cfg_.ams_port && target_port != *cfg_.ams_port) {
      router = err::port;
    } else {
      ans = process(command, data);
    }
    ans.fault.function = command;
    ans.fault.unit = target_port;
    auto rule = select_fault(s, ans.fault);
    std::uint16_t reply_command = command;
    std::uint16_t source_port = target_port;
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      if (c < 0x100) {
        router = c;
      } else {
        ans.result = c;
      }
      ans.data.clear();
    };
    faults.wrong_unit = [&] { source_port = static_cast<std::uint16_t>(source_port + 1); };
    faults.wrong_function = [&] { reply_command = static_cast<std::uint16_t>(reply_command + 1); };
    faults.wrong_transaction_id = [&] { invoke += 1; };
    faults.edit(rule);
    Bytes body;
    if (!router) {
      put_le32(body, ans.result);
      if (ans.result == err::ok) {
        body.insert(body.end(), ans.data.begin(), ans.data.end());
      } else {
        // an error keeps the answer's fixed fields, zero (ADS libraries read them: a Read's length)
        const std::size_t zeros = command == cmd::read || command == cmd::read_write || command == cmd::read_state ||
                                          command == cmd::add_note ? 4
                                  : command == cmd::device_info ? 20
                                                                 : 0;
        body.resize(body.size() + zeros, 0);
      }
    }
    Bytes out{0, 0};
    put_le32(out, 32 + body.size());
    out.insert(out.end(), f.begin() + 14, f.begin() + 22);  // the request's source: our target
    out.insert(out.end(), f.begin() + 6, f.begin() + 12);   // the request's target NetId: our source
    put_le16(out, source_port);
    put_le16(out, reply_command);
    put_le16(out, flags | 0x0001);
    put_le32(out, body.size());
    put_le32(out, router);
    put_le32(out, invoke);
    out.insert(out.end(), body.begin(), body.end());
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }

  ServerConfig cfg_;
  std::optional<std::size_t> m_area_, i_area_, q_area_;
  std::vector<std::optional<Place>> handles_;
  std::uint16_t ads_state_ = 5;  // RUN
  std::uint16_t device_state_ = 0;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  Bytes net_id{127, 0, 0, 1, 1, 1};
  std::uint16_t ams_port = 851;
  Bytes source_net_id{10, 0, 0, 1, 1, 1};
  std::uint16_t source_port = 32905;
};

// One ADS command; a write by name is three (handle, write, release).
struct Exchange {
  std::uint16_t command = 0;
  Bytes data;
};

struct Step : protocol::Request {
  Exchange first;
  // a write by name: the value to write by the handle the first exchange gets
  std::optional<Bytes> by_handle;
  enum class Reads { Nothing, Values, Bytes, Text, State, Info, Raw } reads = Reads::Nothing;
  const Type* type = nullptr;
  std::uint32_t count = 0;
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(std::move(cfg)) {}

 protected:
  void reset() override {
    cutter_.reset();
    phase_ = 0;
  }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "ADS");
      return std::nullopt;
    }
    phase_ = 0;
    return frame_of(step->first);
  }

  void on_data(const Bytes& data) override {
    std::vector<Bytes> frames;
    std::string error;
    if (!cutter_.feed(data, frames, error)) {
      if (waiting()) {
        protocol::Result r;
        r.message = error;
        complete(std::move(r));
      } else {
        log(LogKind::Error, {}, error);
      }
      return;
    }
    for (auto& f : frames) on_frame(f);
  }

 private:
  Bytes frame_of(const Exchange& x) {
    Bytes out{0, 0};
    put_le32(out, 32 + x.data.size());
    out.insert(out.end(), cfg_.net_id.begin(), cfg_.net_id.end());
    put_le16(out, cfg_.ams_port);
    out.insert(out.end(), cfg_.source_net_id.begin(), cfg_.source_net_id.end());
    put_le16(out, cfg_.source_port);
    put_le16(out, x.command);
    put_le16(out, 0x0004);
    put_le32(out, x.data.size());
    put_le32(out, 0);
    put_le32(out, ++invoke_);
    out.insert(out.end(), x.data.begin(), x.data.end());
    command_ = x.command;
    return out;
  }

  void on_frame(const Bytes& f) {
    if (f.size() < kHeader) {
      log(LogKind::Info, {}, tr("{0} bytes that are not a {1} frame; discarded", f.size(), "AMS/TCP"));
      return;
    }
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    if (get_le32(f, 34) != invoke_) {
      log(LogKind::Info, {}, tr("an answer for invoke id {0}, waiting for {1}; discarded", get_le32(f, 34), invoke_));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;
    r.response = f;
    if (get_le16(f, 22) != command_) {
      r.message = tr("the answer is for {0}, expected {1}", command_text(get_le16(f, 22)), command_text(command_));
      complete(std::move(r));
      return;
    }
    if (get_le16(f, 12) != cfg_.source_port || get_le16(f, 20) != cfg_.ams_port) {
      r.message = tr("the answer is from port {0} to port {1}, expected {2} to {3}", get_le16(f, 20), get_le16(f, 12),
                     cfg_.ams_port, cfg_.source_port);
      complete(std::move(r));
      return;
    }
    if (get_le32(f, 30) != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = get_le32(f, 30);
      r.message = error_text(r.exc_code);
      complete(std::move(r));
      return;
    }
    const Bytes body(f.begin() + kHeader, f.end());
    if (body.size() < 4) {
      r.message = tr("not a {0} answer", "ADS");
      complete(std::move(r));
      return;
    }
    if (get_le32(body, 0) != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = get_le32(body, 0);
      r.message = error_text(r.exc_code);
      complete(std::move(r));
      return;
    }
    if (step.by_handle && phase_ < 2) {
      // phase 0 got the handle: write the value; phase 1 wrote it: release the handle
      if (phase_ == 0) {
        if (body.size() < 12) {
          r.message = tr("not a {0} answer", "ADS");
          complete(std::move(r));
          return;
        }
        handle_ = get_le32(body, 8);
        Exchange w{cmd::write, {}};
        put_le32(w.data, grp::value_by_handle);
        put_le32(w.data, handle_);
        put_le32(w.data, step.by_handle->size());
        w.data.insert(w.data.end(), step.by_handle->begin(), step.by_handle->end());
        phase_ = 1;
        send_bytes(frame_of(w));
        return;
      }
      Exchange rel{cmd::write, {}};
      put_le32(rel.data, grp::release_handle);
      put_le32(rel.data, 0);
      put_le32(rel.data, 4);
      put_le32(rel.data, handle_);
      phase_ = 2;
      send_bytes(frame_of(rel));
      return;
    }
    r.status = protocol::Status::Ok;
    read(step, body, r);
    complete(std::move(r));
  }

  void read(const Step& step, const Bytes& body, protocol::Result& r) {
    // Read and ReadWrite answers: result, length, data
    Bytes data;
    if (command_ == cmd::read || command_ == cmd::read_write) {
      if (body.size() < 8 || body.size() - 8 != get_le32(body, 4)) {
        r.status = protocol::Status::Error;
        r.message = tr("not a {0} answer", "ADS");
        return;
      }
      data.assign(body.begin() + 8, body.end());
    } else {
      data.assign(body.begin() + 4, body.end());
    }
    switch (step.reads) {
      case Step::Reads::Nothing: break;
      case Step::Reads::Raw:
      case Step::Reads::Bytes:
        for (auto b : data) r.values.push_back(b);
        break;
      case Step::Reads::Text: {
        std::string t(data.begin(), data.end());
        t = t.substr(0, t.find('\0'));
        r.values.push_back(t);
        break;
      }
      case Step::Reads::State:
        if (data.size() >= 4) {
          r.values.push_back(get_le16(data, 0));
          r.values.push_back(get_le16(data, 2));
        }
        break;
      case Step::Reads::Info:
        if (data.size() >= 20) {
          std::string name(data.begin() + 4, data.begin() + 20);
          name = name.substr(0, name.find('\0'));
          r.message = name + " " + std::to_string(data[0]) + "." + std::to_string(data[1]) + "." + std::to_string(get_le16(data, 2));
        }
        break;
      case Step::Reads::Values: {
        const std::uint32_t n = step.type->bytes;
        if (data.size() != step.count * n) {
          r.status = protocol::Status::Error;
          r.message = tr("the answer has {0} bytes of data, expected {1}", data.size(), step.count * n);
          return;
        }
        protocol::Memory m({{"v", step.type->value, step.count}});
        for (std::uint32_t i = 0; i < step.count; ++i) {
          take(m, 0, i, *step.type, data, i * n);
          r.values.push_back(m.get_json(0, i));
        }
        break;
      }
    }
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_ = SessionState{}.cutter;
  std::uint32_t invoke_ = 0;
  std::uint16_t command_ = 0;
  int phase_ = 0;
  std::uint32_t handle_ = 0;
};

// ---------------------------------------------------------------------------------------------
// The protocol

Bytes net_id_of(const YAML::Node& n, const std::string& what) {
  auto b = parse_net_id(text(n, what));
  if (!b) fail(n, "{0} is an AMS NetId: six numbers 0..255 with dots (\"5.12.34.56.1.1\")", what);
  return *b;
}

// "INT", "REAL[10]", "STRING"
void parse_tag_type(const YAML::Node& n, Tag& t) {
  std::string s = text(n, "type");
  std::string base = s;
  if (!s.empty() && s.back() == ']') {
    auto open = s.find('[');
    std::string k = open == std::string::npos ? "" : s.substr(open + 1, s.size() - open - 2);
    if (k.empty() || k.size() > 6 || k.find_first_not_of("0123456789") != std::string::npos || std::stoul(k) == 0)
      fail(n, "\"{0}\" is not an ADS type (INT, LREAL, STRING, \"DINT[10]\", ...)", s);
    t.count = static_cast<std::uint32_t>(std::stoul(k));
    t.array = true;
    base = s.substr(0, open);
  }
  t.type = type_named(base);
  if (!t.type || (t.type == kString && t.array)) fail(n, "\"{0}\" is not an ADS type (INT, LREAL, STRING, \"DINT[10]\", ...)", s);
}

class AdsProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "ads"; }
  std::string title() const override { return "Beckhoff ADS"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"tcp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Tags; }

  std::vector<std::string> client_keys() const override { return {"net_id", "ams_port", "source_net_id", "source_port"}; }
  std::vector<std::string> server_keys() const override { return {"tags", "memory", "net_id", "ams_port"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::text_field("net_id", tr("AMS Net ID"), "127.0.0.1.1.1"),
      protocol::number_field("ams_port", tr("AMS port"), 1, 65535, "851"),
      protocol::text_field("source_net_id", tr("Source AMS Net ID"), "10.0.0.1.1.1"),
      protocol::number_field("source_port", tr("Source AMS port"), 1, 65535, "32905")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::text_field("net_id", tr("AMS Net ID"), tr("any")),
      protocol::number_field("ams_port", tr("AMS port"), 1, 65535, tr("any"))};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["net_id"]) o->net_id = net_id_of(root["net_id"], "net_id");
    if (root["ams_port"]) o->ams_port = static_cast<std::uint16_t>(integer_in(root["ams_port"], "ams_port", 1, 65535));
    if (root["source_net_id"]) o->source_net_id = net_id_of(root["source_net_id"], "source_net_id");
    if (root["source_port"]) o->source_port = static_cast<std::uint16_t>(integer_in(root["source_port"], "source_port", 1, 65535));
    return o;
  }

  // tags: { MAIN.Counter: INT, MAIN.Speeds: "REAL[10]" }; memory: { M: 4096, I: 1024, Q: 1024 }
  // (bytes; 0 leaves one out); net_id / ams_port: answer only these (others: router errors 7 / 6)
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (!node || !node.IsMap()) return o;
    if (node["net_id"]) o->net_id = net_id_text(net_id_of(node["net_id"], "net_id"), 0);
    if (node["ams_port"]) o->ams_port = static_cast<std::uint32_t>(integer_in(node["ams_port"], "ams_port", 1, 65535));
    if (const auto& m = node["memory"]) {
      if (!m.IsMap()) fail(m, "memory is a map of M, I and Q and their sizes in bytes ({ M: 4096, I: 1024, Q: 1024 })");
      check_keys(m, {"M", "I", "Q"});
      if (m["M"]) o->m_size = static_cast<std::uint32_t>(integer_in(m["M"], "M", 0, 1 << 20));
      if (m["I"]) o->i_size = static_cast<std::uint32_t>(integer_in(m["I"], "I", 0, 1 << 20));
      if (m["Q"]) o->q_size = static_cast<std::uint32_t>(integer_in(m["Q"], "Q", 0, 1 << 20));
    }
    if (const auto& tags = node["tags"]) {
      if (!tags.IsMap()) fail(tags, "tags must be a map of names and types ({ Speed: REAL, Counts: \"DINT[10]\" })");
      std::uint32_t offset = 0;
      for (const auto& kv : tags) {
        Tag t;
        t.name = text(kv.first, "tag");
        if (t.name.empty() || t.name[0] == '%' || t.name.find_first_of("[] ") != std::string::npos)
          fail(kv.first, "\"{0}\" is not a symbol name", t.name);
        for (const auto& e : o->tags) {
          if (upper(e.name) == upper(t.name)) fail(kv.first, "the tag {0} is declared twice", t.name);
        }
        parse_tag_type(kv.second, t);
        const std::uint32_t align = std::min<std::uint32_t>(t.type->bytes, 8);
        offset = (offset + align - 1) / align * align;
        t.offset = offset;
        offset += t.size();
        o->tags.push_back(t);
      }
    }
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string function_title(const std::string& n) const override {
    if (n == "read_device_info") return tr("Read device info");
    if (n == "read") return tr("Read");
    if (n == "write") return tr("Write");
    if (n == "read_state") return tr("Read state");
    if (n == "write_control") return tr("Write control");
    if (n == "add_notification") return tr("Add device notification");
    if (n == "delete_notification") return tr("Delete device notification");
    if (n == "notification") return tr("Device notification");
    if (n == "read_write") return tr("Read and write");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options& o) const override {
    if (const auto* c = dynamic_cast<const ServerConfig*>(&o)) return areas_of(*c);
    return areas_of(ServerConfig{});
  }

  // { read: MAIN.Counter, type: INT, count: 2 } (by name) | { write: MAIN.Counter, type: INT,
  // values: [1, 2] } (handle, write, release) | { read: { group: 0x4020, offset: 0 }, type: INT } |
  // { read: { group: ..., offset: ... }, length: 4 } (bytes) | { write: { group, offset }, type, values }
  // | { device_info: true } | { read_state: true } | { write_control: 6 } | { raw: "02 00 20 40 00 00 ..." }
  // (the command id, 2 bytes low first, and the data; values are the answer's data after the result)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    static const char* kKinds = "read, write, device_info, read_state, write_control, raw";
    if (!n.IsMap()) fail(n, "request must be a map: {0}", kKinds);
    check_keys(n, {"read", "write", "type", "count", "length", "value", "values", "device_info", "read_state", "write_control", "raw"});
    auto step = std::make_shared<Step>();
    Exchange& x = step->first;
    if (n["raw"]) {
      auto b = parse_hex(text(n["raw"], "raw"));
      if (!b || b->size() < 2) fail(n["raw"], "raw is the command id (2 bytes, low first) and the data in hex (\"04 00\")");
      x.command = get_le16(*b, 0);
      x.data.assign(b->begin() + 2, b->end());
      step->reads = Step::Reads::Raw;
      return step;
    }
    if (n["device_info"]) {
      x.command = cmd::device_info;
      step->reads = Step::Reads::Info;
      return step;
    }
    if (n["read_state"]) {
      x.command = cmd::read_state;
      step->reads = Step::Reads::State;
      return step;
    }
    if (n["write_control"]) {
      x.command = cmd::write_control;
      put_le16(x.data, integer_in(n["write_control"], "write_control", 0, 0xFFFF));
      put_le16(x.data, 0);
      put_le32(x.data, 0);
      return step;
    }
    const bool rd = static_cast<bool>(n["read"]);
    const YAML::Node target = rd ? n["read"] : n["write"];
    if (!target) fail(n, "request must be a map: {0}", kKinds);
    const Type* type = nullptr;
    if (n["type"]) {
      type = type_named(text(n["type"], "type"));
      if (!type) fail(n["type"], "\"{0}\" is not an ADS type (INT, LREAL, STRING, \"DINT[10]\", ...)", n["type"].Scalar());
    }
    std::uint32_t count = n["count"] ? static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, 65535)) : 1;
    std::uint32_t length = 0;
    if (rd) {
      if (type == kString) {
        length = kStringBytes;
        step->reads = Step::Reads::Text;
      } else if (type) {
        length = type->bytes * count;
        step->reads = Step::Reads::Values;
        step->type = type;
        step->count = count;
      } else if (n["length"]) {
        length = static_cast<std::uint32_t>(integer_in(n["length"], "length", 1, 65536));
        step->reads = Step::Reads::Bytes;
      } else {
        fail(n, "read needs type (or length for bytes)");
      }
    }
    Bytes value;
    if (!rd) {
      if (!type) fail(n, "write needs type");
      const YAML::Node v = n["values"] ? n["values"] : n["value"];
      if (!v) fail(n, "write needs value or values");
      if (type == kString) {
        std::string s = text(v, "value");
        if (s.size() > 80) fail(v, "a STRING is at most 80 characters");
        value.assign(s.begin(), s.end());
        value.resize(kStringBytes, 0);
      } else {
        auto list = number_list(v);
        protocol::Memory m({{"v", type->value, static_cast<std::uint32_t>(list.size())}});
        for (std::size_t i = 0; i < list.size(); ++i) {
          std::string e = m.set_json(0, i, list[i]);
          if (!e.empty()) fail_text(v, e);
          put(value, m, 0, i, *type);
        }
      }
    }
    if (target.IsScalar()) {
      const std::string name = target.Scalar();
      Bytes name_bytes(name.begin(), name.end());
      name_bytes.push_back(0);
      x.command = cmd::read_write;
      put_le32(x.data, rd ? grp::value_by_name : grp::handle_by_name);
      put_le32(x.data, 0);
      put_le32(x.data, rd ? length : 4);
      put_le32(x.data, name_bytes.size());
      x.data.insert(x.data.end(), name_bytes.begin(), name_bytes.end());
      if (!rd) step->by_handle = value;
      return step;
    }
    if (!target.IsMap() || !target["group"] || !target["offset"]) fail(target, "read and write take a symbol name or { group, offset }");
    check_keys(target, {"group", "offset"});
    const auto group = static_cast<std::uint32_t>(integer_in(target["group"], "group", 0, 0xFFFFFFFFLL));
    const auto offset = static_cast<std::uint32_t>(integer_in(target["offset"], "offset", 0, 0xFFFFFFFFLL));
    put_le32(x.data, group);
    put_le32(x.data, offset);
    if (rd) {
      x.command = cmd::read;
      put_le32(x.data, length);
    } else {
      x.command = cmd::write;
      put_le32(x.data, value.size());
      x.data.insert(x.data.end(), value.begin(), value.end());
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
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongUnit, FaultAction::WrongFunction,
                                        FaultAction::WrongTransactionId});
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<AdsProtocol>(); }

}  // namespace sekimori::ads
