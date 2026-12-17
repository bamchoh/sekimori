#pragma once
#include <string>

#include <asio.hpp>

#include "channel.hpp"

namespace sekimori::transport {

enum class Parity { None, Odd, Even };

struct SerialSettings {
  std::string port;  // "COM3", "/dev/ttyUSB0"
  unsigned baud_rate = 9600;
  unsigned data_bits = 8;  // 7 or 8
  Parity parity = Parity::None;
  unsigned stop_bits = 1;  // 1 or 2
};

// How long one character takes on the line (start + data + parity + stop bits).
double serial_char_time_ms(const SerialSettings& s);

// Opens a serial port. Returns nullptr and sets error on failure.
ChannelPtr serial_open(asio::io_context& io, const SerialSettings& settings, std::string& error);

}  // namespace sekimori::transport
