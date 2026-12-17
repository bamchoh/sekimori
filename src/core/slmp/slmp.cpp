#include "slmp.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "../i18n.hpp"

namespace sekimori::slmp {

namespace {

std::uint32_t le16(const Bytes& b, std::size_t at) { return static_cast<std::uint32_t>(b[at] | b[at + 1] << 8); }
std::uint32_t le24(const Bytes& b, std::size_t at) { return le16(b, at) | static_cast<std::uint32_t>(b[at + 2]) << 16; }
void put16(Bytes& b, std::uint32_t v) {
  b.push_back(static_cast<std::uint8_t>(v));
  b.push_back(static_cast<std::uint8_t>(v >> 8));
}

struct CommandName {
  std::uint16_t code;
  const char* name;
};
const CommandName kCommands[] = {{cmd::batch_read, "batch_read"},         {cmd::batch_write, "batch_write"},
                                 {cmd::random_read, "random_read"},       {cmd::random_write, "random_write"},
                                 {cmd::read_type_name, "read_type_name"}, {cmd::loopback, "loopback"}};

// A device spec in a request at d[at]; moves at past it.
struct Spec {
  std::size_t device;
  std::uint32_t number;
};
std::uint16_t read_spec(const Bytes& d, std::size_t& at, bool long_form, Spec& out) {
  std::size_t n = long_form ? 6 : 4;
  if (at + n > d.size()) return end::length;
  std::uint32_t number = long_form ? (le16(d, at) | le16(d, at + 2) << 16) : le24(d, at);
  std::uint32_t code = long_form ? le16(d, at + 4) : d[at + 3];
  at += n;
  const auto& devs = devices();
  for (std::size_t i = 0; i < devs.size(); ++i) {
    if (devs[i].code == code) {
      if (number >= devs[i].size) return end::device_range;
      out = {i, number};
      return 0;
    }
  }
  return end::content;
}

// A word of a device: a word device's word, or 16 points of a bit device (the first is bit 0).
std::uint32_t get_word(const protocol::Memory& m, std::size_t dev, std::uint32_t n) {
  if (!devices()[dev].bit) return static_cast<std::uint32_t>(m.get(dev, n) & 0xFFFF);
  std::uint32_t w = 0;
  for (std::uint32_t i = 0; i < 16; ++i) w |= static_cast<std::uint32_t>(m.get(dev, n + i) & 1) << i;
  return w;
}
void set_word(protocol::Memory& m, std::size_t dev, std::uint32_t n, std::uint32_t w) {
  if (!devices()[dev].bit) {
    m.set(dev, n, w & 0xFFFF);
    return;
  }
  for (std::uint32_t i = 0; i < 16; ++i) m.set(dev, n + i, (w >> i) & 1);
}
// Points a word access of `words` words needs.
std::uint64_t points_of(std::size_t dev, std::uint64_t words) { return devices()[dev].bit ? words * 16 : words; }
bool fits(std::size_t dev, std::uint32_t n, std::uint64_t points) { return n + points <= devices()[dev].size; }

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
  switch (code) {
    case end::points: name = tr("too many points"); break;
    case end::device_range: name = tr("device number out of range"); break;
    case end::unsupported: name = tr("command or subcommand not supported"); break;
    case end::content: name = tr("wrong request content"); break;
    case end::length: name = tr("request data length does not fit"); break;
    default: name = tr("end code"); break;
  }
  char buf[8];
  std::snprintf(buf, sizeof buf, "0x%04X", code);
  return std::string(buf) + " " + name;
}

namespace {

Bytes header(const Frame& f, bool response) {
  Bytes out;
  if (f.four_e) {
    out = {static_cast<std::uint8_t>(response ? 0xD4 : 0x54), 0x00};
    put16(out, f.serial);
    put16(out, 0);
  } else {
    out = {static_cast<std::uint8_t>(response ? 0xD0 : 0x50), 0x00};
  }
  out.push_back(f.route.network);
  out.push_back(f.route.pc);
  put16(out, f.route.io);
  out.push_back(f.route.station);
  return out;
}

}  // namespace

Bytes build_request(const Frame& f) {
  Bytes out = header(f, false);
  put16(out, static_cast<std::uint32_t>(f.body.size() + 2));
  put16(out, f.timer);
  out.insert(out.end(), f.body.begin(), f.body.end());
  return out;
}

Bytes build_response(const Frame& f) {
  Bytes out = header(f, true);
  put16(out, static_cast<std::uint32_t>(f.body.size() + 2));
  put16(out, f.end_code);
  out.insert(out.end(), f.body.begin(), f.body.end());
  return out;
}

long frame_length(const Bytes& b, bool response) {
  if (b.size() < 2) return 0;
  std::uint8_t three = response ? 0xD0 : 0x50, four = response ? 0xD4 : 0x54;
  if (b[1] != 0x00 || (b[0] != three && b[0] != four)) return -1;
  std::size_t head = b[0] == four ? 13 : 9;  // up to and including the length
  if (b.size() < head) return 0;
  std::uint32_t len = le16(b, head - 2);
  if (len < 2) return -1;
  return static_cast<long>(head + len);
}

std::optional<Frame> parse_frame(const Bytes& b, bool response, std::string& error) {
  long n = frame_length(b, response);
  if (n < 0) {
    std::string head = to_hex(Bytes(b.begin(), b.begin() + static_cast<long>(std::min<std::size_t>(2, b.size()))));
    error = response ? tr("not an SLMP response (subheader {0})", head) : tr("not an SLMP request (subheader {0})", head);
    return std::nullopt;
  }
  if (n == 0 || static_cast<std::size_t>(n) > b.size()) {
    error = tr("an SLMP frame of {0} bytes is too short", b.size());
    return std::nullopt;
  }
  if (static_cast<std::size_t>(n) != b.size()) {
    error = tr("the SLMP length says {0} bytes, the frame has {1}", n, b.size());
    return std::nullopt;
  }
  Frame f;
  std::size_t at = 2;
  if (b[0] == 0x54 || b[0] == 0xD4) {
    f.four_e = true;
    f.serial = static_cast<std::uint16_t>(le16(b, 2));
    at = 6;
  }
  f.route = Route{b[at], b[at + 1], static_cast<std::uint16_t>(le16(b, at + 2)), b[at + 4]};
  at += 7;  // route and length
  std::uint16_t second = static_cast<std::uint16_t>(le16(b, at));
  if (response) f.end_code = second;
  else f.timer = second;
  f.body.assign(b.begin() + static_cast<long>(at + 2), b.end());
  return f;
}

const std::vector<Device>& devices() {
  static const std::vector<Device> list = {
      // bits
      {"X", 0x9C, true, true, 16384},   {"Y", 0x9D, true, true, 16384},   {"M", 0x90, true, false, 65536},
      {"L", 0x92, true, false, 32768},  {"F", 0x93, true, false, 32768},  {"V", 0x94, true, false, 32768},
      {"B", 0xA0, true, true, 65536},   {"SM", 0x91, true, false, 4096},  {"SB", 0xA1, true, true, 32768},
      {"DX", 0xA2, true, true, 16384},  {"DY", 0xA3, true, true, 16384},  {"TS", 0xC1, true, false, 4096},
      {"TC", 0xC0, true, false, 4096},  {"SS", 0xC7, true, false, 4096},  {"SC", 0xC6, true, false, 4096},
      {"CS", 0xC4, true, false, 1024},  {"CC", 0xC3, true, false, 1024},
      // words
      {"D", 0xA8, false, false, 65536}, {"W", 0xB4, false, true, 65536},  {"R", 0xAF, false, false, 32768},
      {"ZR", 0xB0, false, false, 1048576}, {"SD", 0xA9, false, false, 4096}, {"SW", 0xB5, false, true, 32768},
      {"TN", 0xC2, false, false, 4096}, {"SN", 0xC8, false, false, 4096}, {"CN", 0xC5, false, false, 1024},
      {"Z", 0xCC, false, false, 20},
  };
  return list;
}

std::vector<protocol::AreaInfo> memory_areas() {
  std::vector<protocol::AreaInfo> out;
  for (const auto& d : devices()) out.push_back({d.name, d.bit ? protocol::ValueType::Bool : protocol::ValueType::UInt, d.size});
  return out;
}

std::optional<Address> parse_address(const std::string& input) {
  std::string s;
  for (char c : input) {
    if (c != ' ') s.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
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
  const char* digits = d.hex ? "0123456789ABCDEF" : "0123456789";
  if (num.size() > 8 || num.find_first_not_of(digits) != std::string::npos) return std::nullopt;
  unsigned long n = std::stoul(num, nullptr, d.hex ? 16 : 10);
  if (n >= d.size) return std::nullopt;
  return Address{*best, static_cast<std::uint32_t>(n)};
}

std::string format_address(const Address& a) {
  const Device& d = devices()[a.device];
  char buf[16];
  std::snprintf(buf, sizeof buf, d.hex ? "%X" : "%u", static_cast<unsigned>(a.number));
  return std::string(d.name) + buf;
}

Bytes encode_device(const Address& a, bool long_form) {
  Bytes out;
  put16(out, a.number & 0xFFFF);
  out.push_back(static_cast<std::uint8_t>(a.number >> 16));
  if (long_form) {
    out.push_back(static_cast<std::uint8_t>(a.number >> 24));
    put16(out, devices()[a.device].code);
  } else {
    out.push_back(devices()[a.device].code);
  }
  return out;
}

std::uint16_t process(protocol::Memory& m, const Bytes& body, Bytes& data) {
  if (body.size() < 4) return end::length;
  std::uint16_t command = static_cast<std::uint16_t>(le16(body, 0));
  std::uint16_t sub = static_cast<std::uint16_t>(le16(body, 2));
  Bytes d(body.begin() + 4, body.end());
  bool long_form = sub & 0x0002;
  bool bit_units = sub & 0x0001;
  bool device_command = command == cmd::batch_read || command == cmd::batch_write || command == cmd::random_read ||
                        command == cmd::random_write;
  if (device_command && sub > 0x0003) return end::unsupported;
  std::lock_guard lock(m.mutex());
  switch (command) {
    case cmd::batch_read:
    case cmd::batch_write: {
      std::size_t at = 0;
      Spec s{};
      if (auto e = read_spec(d, at, long_form, s)) return e;
      if (at + 2 > d.size()) return end::length;
      std::uint32_t points = le16(d, at);
      at += 2;
      const bool bit_dev = devices()[s.device].bit;
      if (bit_units && !bit_dev) return end::content;
      if (points == 0 || points > (bit_units ? max_bits : max_words)) return end::points;
      std::uint64_t span = bit_units ? points : points_of(s.device, points);
      if (!fits(s.device, s.number, span)) return end::device_range;
      std::size_t need = bit_units ? (points + 1) / 2 : static_cast<std::size_t>(points) * 2;
      if (command == cmd::batch_read) {
        if (at != d.size()) return end::length;
        if (bit_units) {
          for (std::uint32_t i = 0; i < points; i += 2) {
            std::uint8_t b = static_cast<std::uint8_t>((m.get(s.device, s.number + i) & 1) << 4);
            if (i + 1 < points) b |= static_cast<std::uint8_t>(m.get(s.device, s.number + i + 1) & 1);
            data.push_back(b);
          }
        } else {
          for (std::uint32_t i = 0; i < points; ++i) {
            put16(data, get_word(m, s.device, s.number + static_cast<std::uint32_t>(points_of(s.device, i))));
          }
        }
        return 0;
      }
      if (d.size() - at != need) return end::length;
      for (std::uint32_t i = 0; i < points; ++i) {
        if (bit_units) {
          std::uint8_t b = d[at + i / 2];
          m.set(s.device, s.number + i, (i % 2 == 0 ? b >> 4 : b) & 1);
        } else {
          set_word(m, s.device, s.number + static_cast<std::uint32_t>(points_of(s.device, i)), le16(d, at + 2 * i));
        }
      }
      return 0;
    }
    case cmd::random_read: {
      if (bit_units) return end::unsupported;
      if (d.size() < 2) return end::length;
      std::uint32_t words = d[0], dwords = d[1];
      if (words + dwords == 0 || words + dwords > 192) return end::points;
      std::size_t at = 2;
      for (std::uint32_t i = 0; i < words + dwords; ++i) {
        Spec s{};
        if (auto e = read_spec(d, at, long_form, s)) return e;
        std::uint64_t n = i < words ? 1 : 2;
        if (!fits(s.device, s.number, points_of(s.device, n))) return end::device_range;
        for (std::uint64_t k = 0; k < n; ++k) {
          put16(data, get_word(m, s.device, s.number + static_cast<std::uint32_t>(points_of(s.device, k))));
        }
      }
      if (at != d.size()) {
        data.clear();
        return end::length;
      }
      return 0;
    }
    case cmd::random_write: {
      if (d.size() < 1) return end::length;
      std::size_t spec = long_form ? 6 : 4;
      if (bit_units) {
        if (long_form) return end::unsupported;
        std::uint32_t n = d[0];
        if (n == 0 || n > 188) return end::points;
        if (d.size() != 1 + n * (spec + 1)) return end::length;
        std::vector<std::pair<Spec, std::uint8_t>> writes;
        std::size_t at = 1;
        for (std::uint32_t i = 0; i < n; ++i) {
          Spec s{};
          if (auto e = read_spec(d, at, false, s)) return e;
          if (!devices()[s.device].bit) return end::content;
          writes.push_back({s, d[at++]});
        }
        for (auto& [s, v] : writes) m.set(s.device, s.number, v & 1);
        return 0;
      }
      if (d.size() < 2) return end::length;
      std::uint32_t words = d[0], dwords = d[1];
      if (words + dwords == 0 || words * 12 + dwords * 14 > 1920) return end::points;
      if (d.size() != 2 + words * (spec + 2) + dwords * (spec + 4)) return end::length;
      struct W {
        Spec s;
        std::uint32_t value;
        int n;
      };
      std::vector<W> writes;
      std::size_t at = 2;
      for (std::uint32_t i = 0; i < words + dwords; ++i) {
        Spec s{};
        if (auto e = read_spec(d, at, long_form, s)) return e;
        int n = i < words ? 1 : 2;
        if (!fits(s.device, s.number, points_of(s.device, static_cast<std::uint64_t>(n)))) return end::device_range;
        std::uint32_t v = n == 1 ? le16(d, at) : (le16(d, at) | le16(d, at + 2) << 16);
        at += static_cast<std::size_t>(n) * 2;
        writes.push_back({s, v, n});
      }
      for (const auto& w : writes) {
        set_word(m, w.s.device, w.s.number, w.value & 0xFFFF);
        if (w.n == 2) set_word(m, w.s.device, w.s.number + static_cast<std::uint32_t>(points_of(w.s.device, 1)), w.value >> 16);
      }
      return 0;
    }
    case cmd::read_type_name: {
      if (sub != 0 || !d.empty()) return sub != 0 ? end::unsupported : end::length;
      std::string model = "Q03UDECPU";
      model.resize(16, ' ');
      data.assign(model.begin(), model.end());
      put16(data, 0x0268);
      return 0;
    }
    case cmd::loopback: {
      if (sub != 0) return end::unsupported;
      if (d.size() < 2) return end::length;
      std::uint32_t n = le16(d, 0);
      if (n == 0 || n > 960) return end::points;
      if (d.size() != 2 + n) return end::length;
      data = d;
      return 0;
    }
    default:
      return end::unsupported;
  }
}

FaultRequest fault_request(const Bytes& body, std::uint8_t pc) {
  FaultRequest q;
  q.unit = pc;
  if (body.size() < 4) return q;
  q.function = le16(body, 0);
  std::uint16_t sub = static_cast<std::uint16_t>(le16(body, 2));
  bool long_form = sub & 0x0002;
  bool bit_units = sub & 0x0001;
  Bytes d(body.begin() + 4, body.end());
  std::size_t at = 0;
  std::uint32_t points = 1;
  switch (q.function) {
    case cmd::batch_read:
    case cmd::batch_write:
      break;
    case cmd::random_read:
    case cmd::random_write:
      at = bit_units ? 1 : 2;
      break;
    default:
      return q;
  }
  Spec s{};
  if (read_spec(d, at, long_form, s) != 0) return q;
  if (q.function == cmd::batch_read || q.function == cmd::batch_write) {
    if (at + 2 <= d.size()) points = le16(d, at);
    if (!bit_units) points = static_cast<std::uint32_t>(points_of(s.device, points));
  } else if (!bit_units) {
    points = static_cast<std::uint32_t>(points_of(s.device, 1));
  }
  q.area = devices()[s.device].name;
  q.address = s.number;
  q.count = std::max<std::uint32_t>(points, 1);
  return q;
}

}  // namespace sekimori::slmp
