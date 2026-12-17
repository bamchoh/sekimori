#pragma once
// Modbus ADUs: the PDU wrapped for the line.
//   TCP: MBAP header (transaction id, protocol id 0, length, unit id) + PDU
//   RTU: unit id + PDU + CRC-16 (low byte first)
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../bytes.hpp"

namespace sekimori::modbus {

enum class Mode { Tcp, Rtu };

std::optional<Mode> parse_mode(const std::string& text);  // "modbus-tcp", "modbus-rtu"
const char* mode_name(Mode mode);

std::uint16_t crc16(const std::uint8_t* data, std::size_t size);

struct Adu {
  std::uint16_t transaction_id = 0;  // TCP only
  std::uint16_t protocol_id = 0;     // TCP only
  std::uint8_t unit = 0;
  Bytes pdu;
};

Bytes build_adu(Mode mode, const Adu& adu);
// Reads one whole frame (as the framer cut it). Returns nullopt and an error if it is not valid.
std::optional<Adu> parse_adu(Mode mode, const Bytes& frame, std::string& error);

// Cuts a byte stream into frames.
//   TCP: by the MBAP length.
//   RTU: by the length the function code implies; when it does not imply one
//        (an unknown function code), at the first gap in the stream (flush_idle()).
class Framer {
 public:
  enum class Side { Request, Response };  // which frames this end receives
  Framer(Mode mode, Side side) : mode_(mode), side_(side) {}

  struct Output {
    std::vector<Bytes> frames;
    std::vector<std::string> errors;  // bytes that were thrown away, and why
  };

  // For a datagram channel, each datagram is one frame: use feed_datagram.
  void feed(const Bytes& data, Output& out);
  void feed_datagram(const Bytes& data, Output& out);
  // The line went quiet: whatever is buffered is a whole frame or garbage.
  void flush_idle(Output& out);
  void reset() { buffer_.clear(); }
  bool has_pending() const { return !buffer_.empty(); }

 private:
  void cut(Output& out);
  // Length of the RTU frame at the start of the buffer, 0 when not yet known, -1 when unknowable.
  long rtu_frame_length() const;

  Mode mode_;
  Side side_;
  Bytes buffer_;
};

}  // namespace sekimori::modbus
