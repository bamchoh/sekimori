#include <algorithm>

#include "../i18n.hpp"
#include "frame.hpp"

namespace sekimori::modbus {

std::optional<Mode> parse_mode(const std::string& text) {
  if (text == "modbus-tcp" || text == "tcp") return Mode::Tcp;
  if (text == "modbus-rtu" || text == "rtu") return Mode::Rtu;
  if (text == "modbus-ascii" || text == "ascii") return Mode::Ascii;
  return std::nullopt;
}

const char* mode_name(Mode mode) {
  switch (mode) {
    case Mode::Tcp: return "modbus-tcp";
    case Mode::Rtu: return "modbus-rtu";
    case Mode::Ascii: return "modbus-ascii";
  }
  return "modbus-tcp";
}

std::uint8_t lrc(const std::uint8_t* data, std::size_t size) {
  std::uint8_t sum = 0;
  for (std::size_t i = 0; i < size; ++i) sum = static_cast<std::uint8_t>(sum + data[i]);
  return static_cast<std::uint8_t>(-sum);
}

namespace {

constexpr std::size_t kMaxAsciiFrame = 513;  // ':' + 2 * (1 + 253 + 1) + CR LF

int hex_digit(std::uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

}  // namespace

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
  } else if (mode == Mode::Ascii) {
    Bytes raw{adu.unit};
    raw.insert(raw.end(), adu.pdu.begin(), adu.pdu.end());
    raw.push_back(lrc(raw.data(), raw.size()));
    static const char* digits = "0123456789ABCDEF";
    out.push_back(':');
    for (auto b : raw) {
      out.push_back(static_cast<std::uint8_t>(digits[b >> 4]));
      out.push_back(static_cast<std::uint8_t>(digits[b & 0x0F]));
    }
    out.push_back('\r');
    out.push_back('\n');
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
      error = tr("MBAP frame too short ({0} bytes)", f.size());
      return std::nullopt;
    }
    adu.transaction_id = static_cast<std::uint16_t>(f[0] << 8 | f[1]);
    adu.protocol_id = static_cast<std::uint16_t>(f[2] << 8 | f[3]);
    std::size_t len = static_cast<std::size_t>(f[4] << 8 | f[5]);
    if (len + 6 != f.size()) {
      error = tr("MBAP length {0} does not match frame size {1}", len, f.size());
      return std::nullopt;
    }
    adu.unit = f[6];
    adu.pdu.assign(f.begin() + 7, f.end());
    return adu;
  }
  if (mode == Mode::Ascii) {
    // ':' hex... CR LF (an LF alone is taken too)
    std::size_t end = f.size();
    if (end > 0 && f[end - 1] == '\n') --end;
    if (end > 0 && f[end - 1] == '\r') --end;
    if (f.empty() || f[0] != ':' || end == f.size()) {
      error = tr("an ASCII frame starts with ':' and ends with CR LF");
      return std::nullopt;
    }
    std::size_t digits = end - 1;
    if (digits % 2 != 0) {
      error = tr("an odd number of hex digits in an ASCII frame");
      return std::nullopt;
    }
    Bytes raw;
    for (std::size_t i = 1; i < end; i += 2) {
      int hi = hex_digit(f[i]), lo = hex_digit(f[i + 1]);
      if (hi < 0 || lo < 0) {
        error = tr("not a hex digit in an ASCII frame");
        return std::nullopt;
      }
      raw.push_back(static_cast<std::uint8_t>(hi << 4 | lo));
    }
    if (raw.size() < 3) {
      error = tr("ASCII frame too short ({0} bytes)", raw.size());
      return std::nullopt;
    }
    if (lrc(raw.data(), raw.size() - 1) != raw.back()) {
      error = tr("LRC mismatch");
      return std::nullopt;
    }
    adu.unit = raw[0];
    adu.pdu.assign(raw.begin() + 1, raw.end() - 1);
    return adu;
  }
  if (f.size() < 4) {
    error = tr("RTU frame too short ({0} bytes)", f.size());
    return std::nullopt;
  }
  std::uint16_t crc = crc16(f.data(), f.size() - 2);
  if ((crc & 0xFF) != f[f.size() - 2] || (crc >> 8) != f[f.size() - 1]) {
    error = tr("CRC mismatch");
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
  out.errors.push_back(tr("incomplete frame discarded after the line went quiet: {0}", to_hex(buffer_)));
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

void Framer::cut_ascii(Output& out) {
  for (;;) {
    // Bytes before ':' are noise.
    auto start = std::find(buffer_.begin(), buffer_.end(), static_cast<std::uint8_t>(':'));
    if (start != buffer_.begin()) {
      Bytes noise(buffer_.begin(), start);
      bool blank = std::all_of(noise.begin(), noise.end(), [](std::uint8_t c) { return c == '\r' || c == '\n' || c == ' '; });
      if (!blank) out.errors.push_back(tr("bytes outside an ASCII frame discarded: {0}", to_hex(noise)));
      buffer_.erase(buffer_.begin(), start);
    }
    if (buffer_.empty()) return;
    auto lf = std::find(buffer_.begin() + 1, buffer_.end(), static_cast<std::uint8_t>('\n'));
    auto again = std::find(buffer_.begin() + 1, lf, static_cast<std::uint8_t>(':'));
    if (again != lf) {
      // A new frame began before this one ended.
      out.errors.push_back(tr("an ASCII frame cut short, discarded {0}", to_hex(Bytes(buffer_.begin(), again))));
      buffer_.erase(buffer_.begin(), again);
      continue;
    }
    if (lf == buffer_.end()) {
      if (buffer_.size() > kMaxAsciiFrame) {
        out.errors.push_back(tr("an ASCII frame without an end, discarded {0}", to_hex(buffer_)));
        buffer_.clear();
      }
      return;
    }
    Bytes frame(buffer_.begin(), lf + 1);
    buffer_.erase(buffer_.begin(), lf + 1);
    std::string error;
    if (!parse_adu(Mode::Ascii, frame, error)) {
      out.errors.push_back(tr("{0}, discarded {1}", error, to_hex(frame)));
      continue;
    }
    out.frames.push_back(std::move(frame));
  }
}

void Framer::cut(Output& out) {
  if (mode_ == Mode::Ascii) {
    cut_ascii(out);
    return;
  }
  while (!buffer_.empty()) {
    if (mode_ == Mode::Tcp) {
      if (buffer_.size() < 6) return;
      std::size_t len = static_cast<std::size_t>(buffer_[4] << 8 | buffer_[5]);
      if (len < 2 || len > 254) {
        // The length cannot be trusted, so nothing after it can be cut either.
        out.errors.push_back(tr("bad MBAP length {0}, discarded {1}", len, to_hex(buffer_)));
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
      out.errors.push_back(tr("{0}, discarded {1}", error, to_hex(buffer_)));
      buffer_.clear();
      return;
    }
    out.frames.push_back(std::move(frame));
    buffer_.erase(buffer_.begin(), buffer_.begin() + n);
  }
}

}  // namespace sekimori::modbus
