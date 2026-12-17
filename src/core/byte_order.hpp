#pragma once
// Reading and writing numbers in byte buffers, big endian (Modbus, FINS) and little endian
// (SLMP, EtherNet/IP). The get_ functions do not check the size: check it before calling.
#include <cstddef>
#include <cstdint>

#include "bytes.hpp"

namespace sekimori {

inline std::uint16_t get_be16(const Bytes& b, std::size_t at) {
  return static_cast<std::uint16_t>(b[at] << 8 | b[at + 1]);
}
inline std::uint32_t get_be32(const Bytes& b, std::size_t at) {
  return static_cast<std::uint32_t>(get_be16(b, at)) << 16 | get_be16(b, at + 2);
}
inline std::uint16_t get_le16(const Bytes& b, std::size_t at) {
  return static_cast<std::uint16_t>(b[at] | b[at + 1] << 8);
}
inline std::uint32_t get_le24(const Bytes& b, std::size_t at) {
  return get_le16(b, at) | static_cast<std::uint32_t>(b[at + 2]) << 16;
}
inline std::uint32_t get_le32(const Bytes& b, std::size_t at) {
  return get_le16(b, at) | static_cast<std::uint32_t>(get_le16(b, at + 2)) << 16;
}
inline std::uint64_t get_le64(const Bytes& b, std::size_t at) {
  return get_le32(b, at) | static_cast<std::uint64_t>(get_le32(b, at + 4)) << 32;
}

// The put_ functions append the low bytes of v.
inline void put_be16(Bytes& b, std::uint64_t v) {
  b.push_back(static_cast<std::uint8_t>(v >> 8));
  b.push_back(static_cast<std::uint8_t>(v));
}
inline void put_be32(Bytes& b, std::uint64_t v) {
  put_be16(b, v >> 16);
  put_be16(b, v);
}
inline void put_le16(Bytes& b, std::uint64_t v) {
  b.push_back(static_cast<std::uint8_t>(v));
  b.push_back(static_cast<std::uint8_t>(v >> 8));
}
inline void put_le24(Bytes& b, std::uint64_t v) {
  put_le16(b, v);
  b.push_back(static_cast<std::uint8_t>(v >> 16));
}
inline void put_le32(Bytes& b, std::uint64_t v) {
  put_le16(b, v);
  put_le16(b, v >> 16);
}
inline void put_le64(Bytes& b, std::uint64_t v) {
  put_le32(b, v);
  put_le32(b, v >> 32);
}

}  // namespace sekimori
