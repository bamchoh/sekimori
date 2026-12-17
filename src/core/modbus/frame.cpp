#include "frame.hpp"

namespace sekimori::modbus {

std::optional<Mode> parse_mode(const std::string& text) {
  if (text == "modbus-tcp" || text == "tcp") return Mode::Tcp;
  if (text == "modbus-rtu" || text == "rtu") return Mode::Rtu;
  return std::nullopt;
}

const char* mode_name(Mode mode) { return mode == Mode::Tcp ? "modbus-tcp" : "modbus-rtu"; }

std::uint16_t crc16(const std::uint8_t* data, std::size_t size) {
  std::uint16_t crc = 0xFFFF;
  for (std::size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) crc = (crc & 1) ? static_cast<std::uint16_t>((crc >> 1) ^ 0xA001) : static_cast<std::uint16_t>(crc >> 1);
  }
  return crc;
}

Bytes build_adu(Mode mode, const Adu& adu) {
  Bytes out;
  if (mode == Mode::Tcp) {
    std::uint16_t len = static_cast<std::uint16_t>(adu.pdu.size() + 1);
    out = {static_cast<std::uint8_t>(adu.transaction_id >> 8), static_cast<std::uint8_t>(adu.transaction_id),
           static_cast<std::uint8_t>(adu.protocol_id >> 8),    static_cast<std::uint8_t>(adu.protocol_id),
           static_cast<std::uint8_t>(len >> 8),                static_cast<std::uint8_t>(len),
           adu.unit};
    out.insert(out.end(), adu.pdu.begin(), adu.pdu.end());
  } else {
    out.push_back(adu.unit);
    out.insert(out.end(), adu.pdu.begin(), adu.pdu.end());
    std::uint16_t crc = crc16(out.data(), out.size());
    out.push_back(static_cast<std::uint8_t>(crc & 0xFF));
    out.push_back(static_cast<std::uint8_t>(crc >> 8));
  }
  return out;
}

std::optional<Adu> parse_adu(Mode mode, const Bytes& f, std::string& error) {
  Adu adu;
  if (mode == Mode::Tcp) {
    if (f.size() < 8) {
      error = "MBAP frame too short (" + std::to_string(f.size()) + " bytes)";
      return std::nullopt;
    }
    adu.transaction_id = static_cast<std::uint16_t>(f[0] << 8 | f[1]);
    adu.protocol_id = static_cast<std::uint16_t>(f[2] << 8 | f[3]);
    std::size_t len = static_cast<std::size_t>(f[4] << 8 | f[5]);
    if (len + 6 != f.size()) {
      error = "MBAP length " + std::to_string(len) + " does not match frame size " + std::to_string(f.size());
      return std::nullopt;
    }
    adu.unit = f[6];
    adu.pdu.assign(f.begin() + 7, f.end());
    return adu;
  }
  if (f.size() < 4) {
    error = "RTU frame too short (" + std::to_string(f.size()) + " bytes)";
    return std::nullopt;
  }
  std::uint16_t crc = crc16(f.data(), f.size() - 2);
  if ((crc & 0xFF) != f[f.size() - 2] || (crc >> 8) != f[f.size() - 1]) {
    error = "CRC mismatch";
    return std::nullopt;
  }
  adu.unit = f[0];
  adu.pdu.assign(f.begin() + 1, f.end() - 2);
  return adu;
}

void Framer::feed(const Bytes& data, Output& out) {
  buffer_.insert(buffer_.end(), data.begin(), data.end());
  cut(out);
}

void Framer::feed_datagram(const Bytes& data, Output& out) {
  out.frames.push_back(data);
}

void Framer::flush_idle(Output& out) {
  if (buffer_.empty()) return;
  if (mode_ == Mode::Rtu) {
    // An RTU frame whose length we could not tell (unknown function code) ends at the gap.
    std::string ignored;
    if (parse_adu(Mode::Rtu, buffer_, ignored)) {
      out.frames.push_back(buffer_);
      buffer_.clear();
      return;
    }
  }
  out.errors.push_back("incomplete frame discarded after the line went quiet: " + to_hex(buffer_));
  buffer_.clear();
}

long Framer::rtu_frame_length() const {
  if (buffer_.size() < 2) return 0;
  std::uint8_t f = buffer_[1];
  if (side_ == Side::Request) {
    if (f >= 1 && f <= 6) return 8;
    if (f == 0x0F || f == 0x10) return buffer_.size() < 7 ? 0 : 9 + static_cast<long>(buffer_[6]);
    return -1;
  }
  if (f & 0x80) return 5;
  if (f >= 1 && f <= 4) return buffer_.size() < 3 ? 0 : 5 + static_cast<long>(buffer_[2]);
  if (f == 5 || f == 6 || f == 0x0F || f == 0x10) return 8;
  return -1;
}

void Framer::cut(Output& out) {
  while (!buffer_.empty()) {
    if (mode_ == Mode::Tcp) {
      if (buffer_.size() < 6) return;
      std::size_t len = static_cast<std::size_t>(buffer_[4] << 8 | buffer_[5]);
      if (len < 2 || len > 254) {
        // The length cannot be trusted, so nothing after it can be cut either.
        out.errors.push_back("bad MBAP length " + std::to_string(len) + ", discarded " + to_hex(buffer_));
        buffer_.clear();
        return;
      }
      if (buffer_.size() < len + 6) return;
      out.frames.emplace_back(buffer_.begin(), buffer_.begin() + static_cast<long>(len + 6));
      buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<long>(len + 6));
      continue;
    }
    long n = rtu_frame_length();
    if (n <= 0) return;  // wait for more bytes, or for the gap
    if (static_cast<long>(buffer_.size()) < n) return;
    Bytes frame(buffer_.begin(), buffer_.begin() + n);
    std::string error;
    if (!parse_adu(Mode::Rtu, frame, error)) {
      // Lost sync: everything buffered is suspect.
      out.errors.push_back(error + ", discarded " + to_hex(buffer_));
      buffer_.clear();
      return;
    }
    out.frames.push_back(std::move(frame));
    buffer_.erase(buffer_.begin(), buffer_.begin() + n);
  }
}

}  // namespace sekimori::modbus
