#pragma once
// The checks FA protocols put at the end of a frame. Each takes a std::string or Bytes and,
// optionally, the range [from, to) of it (to is clamped to the size).
//
//   sum8(frame, 1, n)        the byte sum, low 8 bits (MC protocol, Fatek, FA-M3, DL/T 645)
//   xor8(text)               all bytes XORed (Host Link FCS, MEWTOCOL BCC, CompoWay/F BCC)
//   lrc8(bytes)              the two's complement of the sum (Modbus ASCII LRC, DF1 BCC)
//   crc16_ibm(bytes)         CRC-16, polynomial 0x8005 reflected (0xA001); Modbus RTU: init 0xFFFF,
//                            DF1: crc16_ibm(bytes, 0)
//   crc16_ccitt(bytes)       CRC-16, polynomial 0x1021 not reflected, init 0 (S-Bus, XMODEM)
//
// Write the result with hex_text (hex_text.hpp) when the protocol sends it as text.
#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "bytes.hpp"

namespace sekimori {

namespace detail {
template <class Data, class F>
void each_byte(const Data& data, std::size_t from, std::size_t to, F f) {
  to = std::min(to, static_cast<std::size_t>(data.size()));
  for (std::size_t i = from; i < to; ++i) f(static_cast<std::uint8_t>(data[i]));
}
}  // namespace detail

constexpr std::size_t kToEnd = static_cast<std::size_t>(-1);

template <class Data>
std::uint8_t sum8(const Data& data, std::size_t from = 0, std::size_t to = kToEnd) {
  unsigned s = 0;
  detail::each_byte(data, from, to, [&](std::uint8_t b) { s += b; });
  return static_cast<std::uint8_t>(s);
}

template <class Data>
std::uint8_t xor8(const Data& data, std::size_t from = 0, std::size_t to = kToEnd) {
  std::uint8_t x = 0;
  detail::each_byte(data, from, to, [&](std::uint8_t b) { x ^= b; });
  return x;
}

template <class Data>
std::uint8_t lrc8(const Data& data, std::size_t from = 0, std::size_t to = kToEnd) {
  return static_cast<std::uint8_t>(-sum8(data, from, to));
}

template <class Data>
std::uint16_t crc16_ibm(const Data& data, std::uint16_t init = 0xFFFF, std::size_t from = 0, std::size_t to = kToEnd) {
  std::uint16_t crc = init;
  detail::each_byte(data, from, to, [&](std::uint8_t b) {
    crc ^= b;
    for (int i = 0; i < 8; ++i) crc = (crc & 1) ? static_cast<std::uint16_t>((crc >> 1) ^ 0xA001) : static_cast<std::uint16_t>(crc >> 1);
  });
  return crc;
}

template <class Data>
std::uint16_t crc16_ccitt(const Data& data, std::uint16_t init = 0, std::size_t from = 0, std::size_t to = kToEnd) {
  std::uint16_t crc = init;
  detail::each_byte(data, from, to, [&](std::uint8_t b) {
    crc = static_cast<std::uint16_t>(crc ^ (b << 8));
    for (int i = 0; i < 8; ++i) crc = static_cast<std::uint16_t>(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
  });
  return crc;
}

}  // namespace sekimori
