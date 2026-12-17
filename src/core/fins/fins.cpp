#include "fins.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <cstdio>

#include "../i18n.hpp"

namespace sekimori::fins {

namespace {

std::uint16_t be16(const Bytes& b, std::size_t at) { return static_cast<std::uint16_t>(b[at] << 8 | b[at + 1]); }
void put16(Bytes& b, std::uint32_t v) {
  b.push_back(static_cast<std::uint8_t>(v >> 8));
  b.push_back(static_cast<std::uint8_t>(v));
}
void put32(Bytes& b, std::uint32_t v) {
  put16(b, v >> 16);
  put16(b, v & 0xFFFF);
}

struct CommandName {
  std::uint16_t code;
  const char* name;
};
const CommandName kCommands[] = {
    {cmd::memory_read, "memory_read"},       {cmd::memory_write, "memory_write"},
    {cmd::memory_fill, "memory_fill"},       {cmd::multiple_read, "multiple_read"},
    {cmd::cpu_unit_data, "cpu_unit_data"},   {cmd::cpu_unit_status, "cpu_unit_status"},
    {cmd::clock_read, "clock_read"},
};

// Area indexes in memory_areas().
enum AreaIndex : std::size_t { kCio, kWr, kHr, kAr, kDm, kTim, kCnt, kE0 };

struct AreaCode {
  std::size_t area;
  std::uint8_t word_code;
  std::uint8_t bit_code;  // 0: no bit access
};
const AreaCode kCodes[] = {
    {kCio, 0xB0, 0x30}, {kWr, 0xB1, 0x31}, {kHr, 0xB2, 0x32}, {kAr, 0xB3, 0x33},
    {kDm, 0x82, 0x02},  {kTim, 0x89, 0},   {kCnt, 0x89, 0},   {kE0, 0xA0, 0x20},
};

// Names a request may use for an area, longest first so "CIO" wins over "C".
struct Alias {
  const char* text;
  std::size_t area;
};
const Alias kAliases[] = {{"CIO", kCio}, {"TIM", kTim}, {"CNT", kCnt}, {"E0_", kE0}, {"WR", kWr}, {"HR", kHr},
                          {"AR", kAr},   {"DM", kDm},   {"W", kWr},    {"H", kHr},    {"A", kAr},  {"D", kDm},
                          {"T", kTim},   {"C", kCnt}};

std::uint8_t bcd(int n) { return static_cast<std::uint8_t>((n / 10) << 4 | (n % 10)); }

Bytes padded(const std::string& s, std::size_t n) {
  Bytes out(n, ' ');
  std::copy_n(s.begin(), std::min(s.size(), n), out.begin());
  return out;
}

// Words (or bits) left in the area from a place.
std::uint64_t remaining(const protocol::Memory& m, const Address& a) {
  std::uint64_t size = m.areas()[a.area].size;
  if (a.is_bit) return size * 16 - (static_cast<std::uint64_t>(a.word) * 16 + a.bit);
  return size - a.word;
}

// Reads area code + address(2) + bit(1) at p[at] and checks `count` fits.
std::uint16_t place(const protocol::Memory& m, const Bytes& p, std::size_t at, std::uint64_t count, Address& out) {
  auto a = decode_address(p[at], be16(p, at + 1), p[at + 3]);
  if (!a) return end::no_area;
  if (a->word >= m.areas()[a->area].size || a->bit > 15 || (!a->is_bit && a->bit != 0)) return end::address_range;
  if (count > remaining(m, *a)) return end::address_exceeds;
  out = *a;
  return end::normal;
}

bool get_bit(const protocol::Memory& m, const Address& a, std::uint64_t i) {
  std::uint64_t n = static_cast<std::uint64_t>(a.word) * 16 + a.bit + i;
  return (m.get(a.area, n / 16) >> (n % 16)) & 1;
}
void set_bit(protocol::Memory& m, const Address& a, std::uint64_t i, bool on) {
  std::uint64_t n = static_cast<std::uint64_t>(a.word) * 16 + a.bit + i;
  std::int64_t w = m.get(a.area, n / 16) & 0xFFFF;
  std::int64_t mask = std::int64_t{1} << (n % 16);
  m.set(a.area, n / 16, on ? (w | mask) : (w & ~mask));
}

void read_into(const protocol::Memory& m, const Address& a, std::uint64_t count, Bytes& data) {
  for (std::uint64_t i = 0; i < count; ++i) {
    if (a.is_bit) {
      data.push_back(get_bit(m, a, i) ? 1 : 0);
    } else {
      put16(data, static_cast<std::uint32_t>(m.get(a.area, a.word + i) & 0xFFFF));
    }
  }
}

Bytes cpu_unit_data() {
  Bytes out = padded("CJ2M-CPU31", 20);
  Bytes version = padded("02.01", 20);
  out.insert(out.end(), version.begin(), version.end());
  out.resize(out.size() + 40, 0);
  const std::uint8_t area_info[] = {0x00, 0x14, 0x17, 0x80, 0x00, 0x08, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
  out.insert(out.end(), std::begin(area_info), std::end(area_info));
  out.resize(out.size() + 64, 0);
  out.push_back(0);
  out.push_back(0);
  return out;
}

Bytes cpu_unit_status() {
  Bytes out(26, 0);
  out[0] = 0x01;  // running
  out[1] = 0x04;  // RUN mode
  std::fill(out.begin() + 10, out.end(), ' ');
  return out;
}

Bytes clock_now() {
  std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  return {bcd(tm.tm_year % 100), bcd(tm.tm_mon + 1), bcd(tm.tm_mday), bcd(tm.tm_hour),
          bcd(tm.tm_min),        bcd(tm.tm_sec),     static_cast<std::uint8_t>(tm.tm_wday)};
}

}  // namespace

std::optional<std::uint16_t> parse_command(const std::string& text) {
  for (const auto& c : kCommands) {
    if (text == c.name) return c.code;
  }
  try {
    std::size_t used = 0;
    unsigned long v = std::stoul(text, &used, 0);
    if (used == text.size() && v <= 0xFFFF) return static_cast<std::uint16_t>(v);
  } catch (...) {
  }
  return std::nullopt;
}

std::string command_name(std::uint16_t command) {
  for (const auto& c : kCommands) {
    if (c.code == command) return c.name;
  }
  char buf[8];
  std::snprintf(buf, sizeof buf, "0x%04X", command);
  return buf;
}

const std::vector<std::uint16_t>& known_commands() {
  static const std::vector<std::uint16_t> list = [] {
    std::vector<std::uint16_t> v;
    for (const auto& c : kCommands) v.push_back(c.code);
    return v;
  }();
  return list;
}

std::string end_code_text(std::uint16_t code) {
  std::string name;
  switch (main_end_code(code)) {
    case 0x0000: name = tr("normal end"); break;
    case 0x0401: name = tr("undefined command"); break;
    case 0x1001: name = tr("command too long"); break;
    case 0x1002: name = tr("command too short"); break;
    case 0x1003: name = tr("elements and data do not agree"); break;
    case 0x1101: name = tr("no such area"); break;
    case 0x1103: name = tr("address out of range"); break;
    case 0x1104: name = tr("address range exceeded"); break;
    case 0x110B: name = tr("response too long"); break;
    case 0x2101: name = tr("read-only area"); break;
    default: name = tr("end code"); break;
  }
  char buf[8];
  std::snprintf(buf, sizeof buf, "0x%04X", code);
  return std::string(buf) + " " + name;
}

Header reply_header(const Header& h) {
  Header r;
  r.icf = 0xC0;
  r.rsv = 0;
  r.gct = 0x02;
  r.dna = h.sna;
  r.da1 = h.sa1;
  r.da2 = h.sa2;
  r.sna = h.dna;
  r.sa1 = h.da1;
  r.sa2 = h.da2;
  r.sid = h.sid;
  return r;
}

Bytes build_frame(const Frame& f) {
  const Header& h = f.header;
  Bytes out{h.icf, h.rsv, h.gct, h.dna, h.da1, h.da2, h.sna, h.sa1, h.sa2, h.sid};
  put16(out, f.command);
  out.insert(out.end(), f.rest.begin(), f.rest.end());
  return out;
}

std::optional<Frame> parse_frame(const Bytes& b, std::string& error) {
  if (b.size() < header_size + 2) {
    error = tr("a FINS frame of {0} bytes is too short", b.size());
    return std::nullopt;
  }
  if (b.size() > max_frame) {
    error = tr("a FINS frame of {0} bytes is too long", b.size());
    return std::nullopt;
  }
  Frame f;
  f.header = Header{b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9]};
  f.command = be16(b, header_size);
  f.rest.assign(b.begin() + header_size + 2, b.end());
  return f;
}

std::vector<protocol::AreaInfo> memory_areas() {
  using protocol::ValueType;
  return {{"CIO", ValueType::UInt, 65536}, {"WR", ValueType::UInt, 65536},  {"HR", ValueType::UInt, 65536},
          {"AR", ValueType::UInt, 65536},  {"DM", ValueType::UInt, 65536},  {"TIM", ValueType::UInt, 32768},
          {"CNT", ValueType::UInt, 32768}, {"E0", ValueType::UInt, 65536}};
}

std::optional<Address> parse_address(const std::string& input) {
  std::string s;
  for (char c : input) {
    if (c != ' ') s.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
  }
  for (const auto& al : kAliases) {
    std::string prefix = al.text;
    if (s.rfind(prefix, 0) != 0) continue;
    std::string rest = s.substr(prefix.size());
    if (rest.empty() || !std::isdigit(static_cast<unsigned char>(rest[0]))) continue;
    Address a;
    a.area = al.area;
    std::size_t dot = rest.find('.');
    std::string word = rest.substr(0, dot);
    if (word.size() > 5 || word.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    a.word = static_cast<std::uint32_t>(std::stoul(word));
    if (dot != std::string::npos) {
      std::string bit = rest.substr(dot + 1);
      if (bit.empty() || bit.size() > 2 || bit.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
      a.bit = static_cast<std::uint8_t>(std::stoul(bit));
      if (a.bit > 15) return std::nullopt;
      a.is_bit = true;
    }
    if (a.word >= memory_areas()[a.area].size) return std::nullopt;
    return a;
  }
  return std::nullopt;
}

std::string format_address(const Address& a) {
  std::string name = memory_areas()[a.area].name;
  std::string out = name == "E0" ? "E0_" + std::to_string(a.word) : name + std::to_string(a.word);
  if (a.is_bit) {
    char buf[8];
    std::snprintf(buf, sizeof buf, ".%02u", static_cast<unsigned>(a.bit));
    out += buf;
  }
  return out;
}

std::optional<Bytes> encode_address(const Address& a) {
  for (const auto& c : kCodes) {
    if (c.area != a.area) continue;
    if (a.is_bit && c.bit_code == 0) return std::nullopt;
    std::uint32_t word = a.area == kCnt ? a.word + 0x8000 : a.word;
    Bytes out{a.is_bit ? c.bit_code : c.word_code};
    put16(out, word);
    out.push_back(a.is_bit ? a.bit : 0);
    return out;
  }
  return std::nullopt;
}

std::optional<Address> decode_address(std::uint8_t code, std::uint16_t word, std::uint8_t bit) {
  Address a;
  a.word = word;
  a.bit = bit;
  if (code == 0x89) {  // timers and counters share a code
    a.area = word >= 0x8000 ? kCnt : kTim;
    a.word = word & 0x7FFF;
    return a;
  }
  if (code == 0x98) code = 0xA0;  // the current EM bank is bank 0
  if (code == 0x18) code = 0x20;
  for (const auto& c : kCodes) {
    if (code == c.word_code) {
      a.area = c.area;
      return a;
    }
    if (c.bit_code != 0 && code == c.bit_code) {
      a.area = c.area;
      a.is_bit = true;
      return a;
    }
  }
  return std::nullopt;
}

std::uint16_t process(protocol::Memory& m, std::uint16_t command, const Bytes& p, Bytes& data) {
  std::lock_guard lock(m.mutex());
  switch (command) {
    case cmd::memory_read: {
      if (p.size() < 6) return end::too_short;
      if (p.size() > 6) return end::too_long;
      std::uint16_t count = be16(p, 4);
      if (count > max_read) return end::response_too_long;
      Address a;
      if (auto e = place(m, p, 0, count, a)) return e;
      read_into(m, a, count, data);
      return end::normal;
    }
    case cmd::memory_write: {
      if (p.size() < 6) return end::too_short;
      std::uint16_t count = be16(p, 4);
      Address a;
      if (auto e = place(m, p, 0, count, a)) return e;
      std::size_t need = a.is_bit ? count : static_cast<std::size_t>(count) * 2;
      if (p.size() - 6 != need) return end::count_mismatch;
      for (std::uint16_t i = 0; i < count; ++i) {
        if (a.is_bit) {
          set_bit(m, a, i, p[6 + i] & 1);
        } else {
          m.set(a.area, a.word + i, be16(p, 6 + 2 * static_cast<std::size_t>(i)));
        }
      }
      return end::normal;
    }
    case cmd::memory_fill: {
      if (p.size() < 8) return end::too_short;
      if (p.size() > 8) return end::too_long;
      std::uint16_t count = be16(p, 4);
      Address a;
      if (auto e = place(m, p, 0, count, a)) return e;
      if (a.is_bit) return end::no_area;
      for (std::uint16_t i = 0; i < count; ++i) m.set(a.area, a.word + i, be16(p, 6));
      return end::normal;
    }
    case cmd::multiple_read: {
      if (p.size() < 4) return end::too_short;
      if (p.size() % 4 != 0) return end::count_mismatch;
      Bytes out;
      for (std::size_t at = 0; at < p.size(); at += 4) {
        Address a;
        if (auto e = place(m, p, at, 1, a)) return e;
        out.push_back(p[at]);
        read_into(m, a, 1, out);
      }
      data = std::move(out);
      return end::normal;
    }
    case cmd::cpu_unit_data:
      data = cpu_unit_data();
      return end::normal;
    case cmd::cpu_unit_status:
      data = cpu_unit_status();
      return end::normal;
    case cmd::clock_read:
      data = clock_now();
      return end::normal;
    default:
      return end::undefined_command;
  }
}

FaultRequest fault_request(std::uint16_t command, const Bytes& p, std::uint8_t node) {
  FaultRequest q;
  q.function = command;
  q.unit = node;
  bool with_count = command == cmd::memory_read || command == cmd::memory_write || command == cmd::memory_fill;
  if ((!with_count && command != cmd::multiple_read) || p.size() < 4) return q;
  auto a = decode_address(p[0], be16(p, 1), p[3]);
  if (!a) return q;
  std::uint32_t count = with_count && p.size() >= 6 ? be16(p, 4) : 1;
  q.area = memory_areas()[a->area].name;
  q.address = a->word;
  // Words touched: a bit access counts the words its bits are in.
  q.count = a->is_bit ? (a->bit + std::max<std::uint32_t>(count, 1) + 15) / 16 : std::max<std::uint32_t>(count, 1);
  return q;
}

namespace tcp {

Bytes wrap(std::uint32_t command, const Bytes& payload, std::uint32_t error) {
  Bytes out{'F', 'I', 'N', 'S'};
  put32(out, static_cast<std::uint32_t>(payload.size() + 8));
  put32(out, command);
  put32(out, error);
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

bool Framer::feed(const Bytes& data, std::vector<Packet>& out, std::string& error) {
  buffer_.insert(buffer_.end(), data.begin(), data.end());
  while (buffer_.size() >= 8) {
    if (!(buffer_[0] == 'F' && buffer_[1] == 'I' && buffer_[2] == 'N' && buffer_[3] == 'S')) {
      error = tr("the FINS/TCP header does not start with \"FINS\"");
      buffer_.clear();
      return false;
    }
    std::uint32_t length = static_cast<std::uint32_t>(be16(buffer_, 4)) << 16 | be16(buffer_, 6);
    if (length < 8 || length > max_frame + 8) {
      error = tr("FINS/TCP length {0} is out of range", length);
      buffer_.clear();
      return false;
    }
    if (buffer_.size() < 8 + length) break;
    Packet p;
    p.command = static_cast<std::uint32_t>(be16(buffer_, 8)) << 16 | be16(buffer_, 10);
    p.error = static_cast<std::uint32_t>(be16(buffer_, 12)) << 16 | be16(buffer_, 14);
    p.payload.assign(buffer_.begin() + 16, buffer_.begin() + 8 + length);
    buffer_.erase(buffer_.begin(), buffer_.begin() + 8 + length);
    out.push_back(std::move(p));
  }
  return true;
}

}  // namespace tcp

}  // namespace sekimori::fins
