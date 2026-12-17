#include "../i18n.hpp"
#include "serial.hpp"

#include "stream_channel.hpp"

namespace sekimori::transport {

double serial_char_time_ms(const SerialSettings& s) {
  unsigned bits = 1 + s.data_bits + (s.parity == Parity::None ? 0 : 1) + s.stop_bits;
  return 1000.0 * bits / (s.baud_rate == 0 ? 9600 : s.baud_rate);
}

ChannelPtr serial_open(asio::io_context& io, const SerialSettings& s, std::string& error) {
  asio::serial_port port(io);
  std::error_code ec;
  std::string device = s.port;
#ifdef _WIN32
  // COM10 and above only open with the \\.\ prefix; it works for COM1-9 too.
  if (device.rfind("COM", 0) == 0) device = "\\\\.\\" + device;
#endif
  port.open(device, ec);
  if (ec) {
    error = tr("cannot open serial port {0}: {1}", s.port, ec.message());
    return nullptr;
  }
  using sp = asio::serial_port_base;
  auto parity = s.parity == Parity::None  ? sp::parity::none
                : s.parity == Parity::Odd ? sp::parity::odd
                                          : sp::parity::even;
  port.set_option(sp::baud_rate(s.baud_rate), ec);
  if (!ec) port.set_option(sp::character_size(s.data_bits), ec);
  if (!ec) port.set_option(sp::parity(parity), ec);
  if (!ec) port.set_option(sp::stop_bits(s.stop_bits == 2 ? sp::stop_bits::two : sp::stop_bits::one), ec);
  if (!ec) port.set_option(sp::flow_control(sp::flow_control::none), ec);
  if (ec) {
    error = tr("cannot configure serial port {0}: {1}", s.port, ec.message());
    return nullptr;
  }
  return std::make_shared<StreamChannel<asio::serial_port>>(std::move(port), "serial " + s.port);
}

}  // namespace sekimori::transport
