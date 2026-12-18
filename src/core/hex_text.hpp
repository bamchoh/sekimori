#pragma once
// Numbers written as hexadecimal text, as ASCII protocols send them (Host Link, MEWTOCOL, the MC
// protocol's ASCII frames, Modbus ASCII, ...). Digits are written in upper case.
//
//   put_hex(out, 0x1A, 2);                        // appends "1A"
//   hex_text(0x1234, 4)                           // "1234"
//   get_hex<std::uint16_t>(frame, 5, 4)           // the 4 digits at 5, or nullopt
//   get_hex(text, 0, 2, HexCase::Upper)           // refuses "1a" (protocols that say upper case)
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "bytes.hpp"

namespace sekimori {

// Which letters a reader takes.
enum class HexCase { Any, Upper };

// The value of a hexadecimal digit, or -1.
inline int hex_digit(int c, HexCase accept = HexCase::Any) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (accept == HexCase::Any && c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// The low `digits` hexadecimal digits of v, upper case, with leading zeros.
inline std::string hex_text(std::uint64_t v, int digits) {
  std::string out(static_cast<std::size_t>(digits), '0');
  for (int i = digits - 1; i >= 0; --i, v >>= 4) out[static_cast<std::size_t>(i)] = "0123456789ABCDEF"[v & 0xF];
  return out;
}

// Appends hex_text(v, digits) to a frame.
inline void put_hex(Bytes& out, std::uint64_t v, int digits) {
  std::string t = hex_text(v, digits);
  out.insert(out.end(), t.begin(), t.end());
}

// The value of the `digits` hexadecimal digits at `at` in text (a std::string or Bytes), or
// nullopt when there are fewer or one is not a digit. T must hold digits * 4 bits.
template <class T = std::uint32_t, class Text>
std::optional<T> get_hex(const Text& text, std::size_t at, std::size_t digits, HexCase accept = HexCase::Any) {
  if (at > text.size() || digits > text.size() - at) return std::nullopt;
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < digits; ++i) {
    int d = hex_digit(static_cast<unsigned char>(text[at + i]), accept);
    if (d < 0) return std::nullopt;
    v = v << 4 | static_cast<std::uint64_t>(d);
  }
  return static_cast<T>(v);
}

}  // namespace sekimori
