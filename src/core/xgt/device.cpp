#include "device.hpp"

#include <cctype>

namespace sekimori::xgt {

// XGK-CPUUN sizes, in words. T and C hold the current values (their contacts are not kept apart).
const std::vector<Device>& devices() {
  static const std::vector<Device> list = {
      {'P', 4096}, {'M', 4096},  {'K', 4096},  {'F', 4096},   {'T', 4096}, {'C', 4096},
      {'L', 11264}, {'N', 21504}, {'D', 65536}, {'R', 32768}, {'Z', 256},
  };
  return list;
}

std::vector<protocol::AreaInfo> memory_areas() {
  std::vector<protocol::AreaInfo> out;
  for (const auto& d : devices()) out.push_back({std::string(1, d.letter), protocol::ValueType::UInt, d.words});
  return out;
}

char size_letter(Size s) {
  switch (s) {
    case Size::Bit: return 'X';
    case Size::Byte: return 'B';
    case Size::Word: return 'W';
    case Size::DWord: return 'D';
    case Size::LWord: return 'L';
  }
  return '?';
}

std::uint32_t size_bytes(Size s) {
  switch (s) {
    case Size::Bit:
    case Size::Byte: return 1;
    case Size::Word: return 2;
    case Size::DWord: return 4;
    case Size::LWord: return 8;
  }
  return 1;
}

std::uint32_t word_of(const Variable& v) {
  switch (v.size) {
    case Size::Bit: return v.index / 16;
    case Size::Byte: return v.index / 2;
    case Size::Word: return v.index;
    case Size::DWord: return v.index * 2;
    case Size::LWord: return v.index * 4;
  }
  return 0;
}

NameError parse_variable(const std::string& text, bool hex_bits, Variable& out) {
  if (text.size() < 4 || text[0] != '%') return NameError::Format;
  const char d = static_cast<char>(std::toupper(static_cast<unsigned char>(text[1])));
  const char s = static_cast<char>(std::toupper(static_cast<unsigned char>(text[2])));
  std::optional<std::size_t> dev;
  for (std::size_t i = 0; i < devices().size(); ++i) {
    if (devices()[i].letter == d) dev = i;
  }
  if (!dev) return NameError::Device;
  Variable v;
  v.device = *dev;
  switch (s) {
    case 'X': v.size = Size::Bit; break;
    case 'B': v.size = Size::Byte; break;
    case 'W': v.size = Size::Word; break;
    case 'D': v.size = Size::DWord; break;
    case 'L': v.size = Size::LWord; break;
    default: return NameError::Size;
  }
  std::string num = text.substr(3);
  if (num.empty() || num.size() > 9) return NameError::Format;
  if (hex_bits && v.size == Size::Bit) {
    char last = static_cast<char>(std::toupper(static_cast<unsigned char>(num.back())));
    std::string word = num.substr(0, num.size() - 1);
    if (!std::isxdigit(static_cast<unsigned char>(last))) return NameError::Format;
    if (word.find_first_not_of("0123456789") != std::string::npos) return NameError::Format;
    std::uint64_t w = word.empty() ? 0 : std::stoull(word);
    v.index = static_cast<std::uint32_t>(w * 16 + static_cast<std::uint64_t>(last <= '9' ? last - '0' : last - 'A' + 10));
    if (w >= devices()[v.device].words) return NameError::Range;
  } else {
    if (num.find_first_not_of("0123456789") != std::string::npos) return NameError::Format;
    std::uint64_t n = std::stoull(num);
    if (n > 0xFFFFFFFFull) return NameError::Range;
    v.index = static_cast<std::uint32_t>(n);
  }
  const std::uint64_t end_byte = v.size == Size::Bit ? (static_cast<std::uint64_t>(v.index) / 16 + 1) * 2
                                                     : (static_cast<std::uint64_t>(v.index) + 1) * size_bytes(v.size);
  if (end_byte > static_cast<std::uint64_t>(devices()[v.device].words) * 2) return NameError::Range;
  out = v;
  return NameError::None;
}

std::string format_variable(const Variable& v, bool hex_bits) {
  std::string out = "%";
  out.push_back(devices()[v.device].letter);
  out.push_back(size_letter(v.size));
  if (hex_bits && v.size == Size::Bit) {
    const char* hex = "0123456789ABCDEF";
    out += std::to_string(v.index / 16);
    out.push_back(hex[v.index % 16]);
  } else {
    out += std::to_string(v.index);
  }
  return out;
}

namespace {

std::uint8_t byte_at(const protocol::Memory& m, std::size_t area, std::uint32_t b) {
  auto w = static_cast<std::uint16_t>(m.get(area, b / 2));
  return static_cast<std::uint8_t>(b % 2 ? w >> 8 : w);
}

void set_byte(protocol::Memory& m, std::size_t area, std::uint32_t b, std::uint8_t value) {
  auto w = static_cast<std::uint16_t>(m.get(area, b / 2));
  w = b % 2 ? static_cast<std::uint16_t>((w & 0x00FF) | (value << 8)) : static_cast<std::uint16_t>((w & 0xFF00) | value);
  m.set(area, b / 2, w);
}

}  // namespace

std::uint64_t read_value(const protocol::Memory& m, const Variable& v) {
  if (v.size == Size::Bit) return (static_cast<std::uint64_t>(m.get(v.device, v.index / 16)) >> (v.index % 16)) & 1;
  const std::uint32_t n = size_bytes(v.size);
  std::uint64_t out = 0;
  for (std::uint32_t i = 0; i < n; ++i) out |= static_cast<std::uint64_t>(byte_at(m, v.device, v.index * n + i)) << (8 * i);
  return out;
}

void write_value(protocol::Memory& m, const Variable& v, std::uint64_t value) {
  if (v.size == Size::Bit) {
    auto w = static_cast<std::uint16_t>(m.get(v.device, v.index / 16));
    const auto bit = static_cast<std::uint16_t>(1u << (v.index % 16));
    m.set(v.device, v.index / 16, (value & 1) ? (w | bit) : (w & ~bit));
    return;
  }
  const std::uint32_t n = size_bytes(v.size);
  for (std::uint32_t i = 0; i < n; ++i) set_byte(m, v.device, v.index * n + i, static_cast<std::uint8_t>(value >> (8 * i)));
}

bool read_bytes(const protocol::Memory& m, std::size_t device, std::uint32_t first, std::uint32_t n, Bytes& out) {
  if (static_cast<std::uint64_t>(first) + n > static_cast<std::uint64_t>(devices()[device].words) * 2) return false;
  for (std::uint32_t i = 0; i < n; ++i) out.push_back(byte_at(m, device, first + i));
  return true;
}

bool write_bytes(protocol::Memory& m, std::size_t device, std::uint32_t first, const Bytes& data) {
  if (static_cast<std::uint64_t>(first) + data.size() > static_cast<std::uint64_t>(devices()[device].words) * 2) return false;
  for (std::size_t i = 0; i < data.size(); ++i) set_byte(m, device, first + static_cast<std::uint32_t>(i), data[i]);
  return true;
}

}  // namespace sekimori::xgt
