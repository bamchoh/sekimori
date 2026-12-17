#include "ascii.hpp"

#include <cstdio>

#include "../i18n.hpp"

namespace sekimori::slmp::ascii {

namespace {

int digit(std::uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

std::uint32_t le16(const Bytes& b, std::size_t at) { return static_cast<std::uint32_t>(b[at] | b[at + 1] << 8); }
void put16(Bytes& b, std::uint32_t v) {
  b.push_back(static_cast<std::uint8_t>(v));
  b.push_back(static_cast<std::uint8_t>(v >> 8));
}

void put_hex(Bytes& out, std::uint32_t v, int width) {
  static const char* digits = "0123456789ABCDEF";
  for (int i = width - 1; i >= 0; --i) out.push_back(static_cast<std::uint8_t>(digits[(v >> (4 * i)) & 0xF]));
}

// The device code as text: the name, padded with '*' ("D*", "ZR").
std::string code_text(const Device& d) {
  std::string s = d.name;
  if (s.size() < 2) s += '*';
  return s;
}

// Reads text. Any failure sets `bad` (and the first failure's end code).
struct In {
  const Bytes& t;
  std::size_t at = 0;
  std::uint16_t bad = 0;
  std::uint32_t radix(std::size_t n, int base) {
    if (bad) return 0;
    if (at + n > t.size()) {
      bad = end::length;
      return 0;
    }
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < n; ++i) {
      int d = digit(t[at + i]);
      if (d < 0 || d >= base) {
        bad = end::content;
        return 0;
      }
      v = v * static_cast<std::uint32_t>(base) + static_cast<std::uint32_t>(d);
    }
    at += n;
    return v;
  }
  std::uint32_t hex(std::size_t n) { return radix(n, 16); }
  // A device: code (2) + number (6) -> binary number (3) + code (1).
  void device(Bytes& out) {
    if (bad) return;
    if (at + 8 > t.size()) {
      bad = end::length;
      return;
    }
    std::string code(t.begin() + static_cast<long>(at), t.begin() + static_cast<long>(at + 2));
    for (auto& c : code) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    at += 2;
    for (const auto& d : devices()) {
      if (code_text(d) == code) {
        std::uint32_t n = radix(6, d.hex ? 16 : 10);
        put16(out, n & 0xFFFF);
        out.push_back(static_cast<std::uint8_t>(n >> 16));
        out.push_back(d.code);
        return;
      }
    }
    bad = end::content;
  }
  bool done() const { return at == t.size(); }
};

// Reads binary for the client's conversion; failures are messages.
struct Bin {
  const Bytes& b;
  std::size_t at = 0;
  std::string error;
  bool need(std::size_t n) {
    if (!error.empty()) return false;
    if (at + n > b.size()) {
      error = tr("the request is too short for its command");
      return false;
    }
    return true;
  }
  std::uint32_t u8() { return need(1) ? b[at++] : 0; }
  std::uint32_t u16() {
    if (!need(2)) return 0;
    at += 2;
    return le16(b, at - 2);
  }
  std::uint32_t u32() { return u16() | u16() << 16; }
  // binary device (3 + 1) -> code (2) + number (6)
  void device(Bytes& out) {
    if (!need(4)) return;
    std::uint32_t n = static_cast<std::uint32_t>(b[at] | b[at + 1] << 8 | b[at + 2] << 16);
    std::uint8_t code = b[at + 3];
    at += 4;
    for (const auto& d : devices()) {
      if (d.code != code) continue;
      std::string c = code_text(d);
      out.insert(out.end(), c.begin(), c.end());
      if (d.hex) {
        put_hex(out, n, 6);
      } else {
        if (n > 999999) {
          error = tr("{0}{1} does not fit the 6 digits of ASCII code", d.name, n);
          return;
        }
        char buf[8];
        std::snprintf(buf, sizeof buf, "%06u", static_cast<unsigned>(n));
        out.insert(out.end(), buf, buf + 6);
      }
      return;
    }
    error = tr("device code 0x{0} has no ASCII name", to_hex(Bytes{code}));
  }
};

bool device_command(std::uint16_t c) {
  return c == cmd::batch_read || c == cmd::batch_write || c == cmd::random_read || c == cmd::random_write;
}

}  // namespace

bool starts_frame(const Bytes& b) {
  if (b.size() < 2) return !b.empty() && (b[0] == '5' || b[0] == 'D');
  return (b[0] == '5' || b[0] == 'D') && (b[1] == '0' || b[1] == '4');
}

long frame_length(const Bytes& b, bool response) {
  if (b.size() < 4) return 0;
  std::string head(b.begin(), b.begin() + 4);
  std::string three = response ? "D000" : "5000", four = response ? "D400" : "5400";
  if (head != three && head != four) return -1;
  std::size_t len_at = head == four ? 22 : 14;
  if (b.size() < len_at + 4) return 0;
  std::uint32_t len = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    int d = digit(b[len_at + i]);
    if (d < 0) return -1;
    len = len * 16 + static_cast<std::uint32_t>(d);
  }
  if (len < 4) return -1;
  return static_cast<long>(len_at + 4 + len);
}

std::optional<Frame> parse_frame(const Bytes& b, bool response, std::string& error) {
  long n = frame_length(b, response);
  if (n < 0 || n == 0 || static_cast<std::size_t>(n) != b.size()) {
    error = n < 0 ? (response ? tr("not an SLMP response (subheader {0})", std::string(b.begin(), b.begin() + static_cast<long>(std::min<std::size_t>(4, b.size()))))
                              : tr("not an SLMP request (subheader {0})", std::string(b.begin(), b.begin() + static_cast<long>(std::min<std::size_t>(4, b.size())))))
                  : tr("the SLMP length says {0} bytes, the frame has {1}", n, b.size());
    return std::nullopt;
  }
  In in{b, 0, 0};
  Frame f;
  in.at = 4;
  if (b[1] == '4') {
    f.four_e = true;
    f.serial = static_cast<std::uint16_t>(in.hex(4));
    in.hex(4);
  }
  f.route.network = static_cast<std::uint8_t>(in.hex(2));
  f.route.pc = static_cast<std::uint8_t>(in.hex(2));
  f.route.io = static_cast<std::uint16_t>(in.hex(4));
  f.route.station = static_cast<std::uint8_t>(in.hex(2));
  in.hex(4);  // the length
  std::uint16_t second = static_cast<std::uint16_t>(in.hex(4));
  if (in.bad) {
    error = tr("an SLMP header that is not hex text");
    return std::nullopt;
  }
  if (response) f.end_code = second;
  else f.timer = second;
  f.body.assign(b.begin() + static_cast<long>(in.at), b.end());
  return f;
}

namespace {

Bytes build(const Frame& f, bool response) {
  Bytes out;
  std::string sub = f.four_e ? (response ? "D400" : "5400") : (response ? "D000" : "5000");
  out.insert(out.end(), sub.begin(), sub.end());
  if (f.four_e) {
    put_hex(out, f.serial, 4);
    put_hex(out, 0, 4);
  }
  put_hex(out, f.route.network, 2);
  put_hex(out, f.route.pc, 2);
  put_hex(out, f.route.io, 4);
  put_hex(out, f.route.station, 2);
  put_hex(out, static_cast<std::uint32_t>(f.body.size() + 4), 4);
  put_hex(out, response ? f.end_code : f.timer, 4);
  out.insert(out.end(), f.body.begin(), f.body.end());
  return out;
}

}  // namespace

Bytes build_request(const Frame& f) { return build(f, false); }
Bytes build_response(const Frame& f) { return build(f, true); }

Bytes error_info_text(const Route& r, const Bytes& body_text) {
  Bytes out;
  put_hex(out, r.network, 2);
  put_hex(out, r.pc, 2);
  put_hex(out, r.io, 4);
  put_hex(out, r.station, 2);
  out.insert(out.end(), body_text.begin(), body_text.begin() + static_cast<long>(std::min<std::size_t>(8, body_text.size())));
  return out;
}

std::optional<Bytes> request_from_text(const Bytes& text, std::uint16_t& end_code) {
  In in{text, 0, 0};
  Bytes out;
  std::uint16_t command = static_cast<std::uint16_t>(in.hex(4));
  std::uint16_t sub = static_cast<std::uint16_t>(in.hex(4));
  if (in.bad) {
    end_code = in.bad;
    return std::nullopt;
  }
  put16(out, command);
  put16(out, sub);
  bool bits = sub & 1;
  if (device_command(command) && sub > 1) {
    end_code = end::unsupported;  // the long forms have no ASCII code here
    return std::nullopt;
  }
  switch (command) {
    case cmd::batch_read:
    case cmd::batch_write: {
      in.device(out);
      std::uint32_t points = in.hex(4);
      put16(out, points);
      if (command == cmd::batch_write && !in.bad) {
        if (bits) {
          for (std::uint32_t i = 0; i < points; i += 2) {
            std::uint32_t hi = in.radix(1, 2), lo = i + 1 < points ? in.radix(1, 2) : 0;
            out.push_back(static_cast<std::uint8_t>(hi << 4 | lo));
          }
        } else {
          for (std::uint32_t i = 0; i < points && !in.bad; ++i) put16(out, in.hex(4));
        }
      }
      break;
    }
    case cmd::random_read: {
      std::uint32_t words = in.hex(2), dwords = in.hex(2);
      out.push_back(static_cast<std::uint8_t>(words));
      out.push_back(static_cast<std::uint8_t>(dwords));
      for (std::uint32_t i = 0; i < words + dwords && !in.bad; ++i) in.device(out);
      break;
    }
    case cmd::random_write: {
      if (bits) {
        std::uint32_t n = in.hex(2);
        out.push_back(static_cast<std::uint8_t>(n));
        for (std::uint32_t i = 0; i < n && !in.bad; ++i) {
          in.device(out);
          out.push_back(static_cast<std::uint8_t>(in.hex(2)));
        }
      } else {
        std::uint32_t words = in.hex(2), dwords = in.hex(2);
        out.push_back(static_cast<std::uint8_t>(words));
        out.push_back(static_cast<std::uint8_t>(dwords));
        for (std::uint32_t i = 0; i < words && !in.bad; ++i) {
          in.device(out);
          put16(out, in.hex(4));
        }
        for (std::uint32_t i = 0; i < dwords && !in.bad; ++i) {
          in.device(out);
          std::uint32_t v = in.hex(8);
          put16(out, v & 0xFFFF);
          put16(out, v >> 16);
        }
      }
      break;
    }
    case cmd::loopback: {
      std::uint32_t n = in.hex(4);
      put16(out, n);
      if (!in.bad && in.at + n > text.size()) in.bad = end::length;
      if (!in.bad) {
        out.insert(out.end(), text.begin() + static_cast<long>(in.at), text.begin() + static_cast<long>(in.at + n));
        in.at += n;
      }
      break;
    }
    case cmd::read_type_name:
      break;
    default:
      // process() answers an unknown command.
      return out;
  }
  if (!in.bad && !in.done()) in.bad = end::length;
  if (in.bad) {
    end_code = in.bad;
    return std::nullopt;
  }
  return out;
}

std::optional<Bytes> request_to_text(const Bytes& body, std::string& error) {
  Bin in{body, 0, {}};
  Bytes out;
  std::uint16_t command = static_cast<std::uint16_t>(in.u16());
  std::uint16_t sub = static_cast<std::uint16_t>(in.u16());
  if (!in.error.empty()) {
    error = in.error;
    return std::nullopt;
  }
  put_hex(out, command, 4);
  put_hex(out, sub, 4);
  bool bits = sub & 1;
  if (device_command(command) && sub > 1) {
    error = tr("ASCII code takes subcommand 0000 or 0001 (MELSEC-Q / L device forms)");
    return std::nullopt;
  }
  switch (command) {
    case cmd::batch_read:
    case cmd::batch_write: {
      in.device(out);
      std::uint32_t points = in.u16();
      put_hex(out, points, 4);
      if (command == cmd::batch_write) {
        if (bits) {
          std::size_t n = (points + 1) / 2;
          if (in.need(n)) {
            for (std::uint32_t i = 0; i < points; ++i) {
              std::uint8_t b = body[in.at + i / 2];
              out.push_back(static_cast<std::uint8_t>('0' + ((i % 2 == 0 ? b >> 4 : b) & 1)));
            }
            in.at += n;
          }
        } else {
          for (std::uint32_t i = 0; i < points && in.error.empty(); ++i) put_hex(out, in.u16(), 4);
        }
      }
      break;
    }
    case cmd::random_read: {
      std::uint32_t words = in.u8(), dwords = in.u8();
      put_hex(out, words, 2);
      put_hex(out, dwords, 2);
      for (std::uint32_t i = 0; i < words + dwords && in.error.empty(); ++i) in.device(out);
      break;
    }
    case cmd::random_write: {
      if (bits) {
        std::uint32_t n = in.u8();
        put_hex(out, n, 2);
        for (std::uint32_t i = 0; i < n && in.error.empty(); ++i) {
          in.device(out);
          put_hex(out, in.u8(), 2);
        }
      } else {
        std::uint32_t words = in.u8(), dwords = in.u8();
        put_hex(out, words, 2);
        put_hex(out, dwords, 2);
        for (std::uint32_t i = 0; i < words && in.error.empty(); ++i) {
          in.device(out);
          put_hex(out, in.u16(), 4);
        }
        for (std::uint32_t i = 0; i < dwords && in.error.empty(); ++i) {
          in.device(out);
          put_hex(out, in.u32(), 8);
        }
      }
      break;
    }
    case cmd::loopback: {
      std::uint32_t n = in.u16();
      put_hex(out, n, 4);
      if (in.need(n)) {
        out.insert(out.end(), body.begin() + static_cast<long>(in.at), body.begin() + static_cast<long>(in.at + n));
        in.at += n;
      }
      break;
    }
    case cmd::read_type_name:
      break;
    default:
      // Any other command: its data bytes as hex text.
      for (; in.at < body.size(); ++in.at) put_hex(out, body[in.at], 2);
      break;
  }
  if (in.error.empty() && in.at != body.size()) in.error = tr("the request has {0} bytes more than its command takes", body.size() - in.at);
  if (!in.error.empty()) {
    error = in.error;
    return std::nullopt;
  }
  return out;
}

Bytes response_to_text(const Bytes& body, const Bytes& data) {
  Bytes out;
  if (body.size() < 4) return out;
  std::uint16_t command = static_cast<std::uint16_t>(le16(body, 0));
  bool bits = le16(body, 2) & 1;
  switch (command) {
    case cmd::batch_read: {
      if (bits) {
        std::uint32_t points = body.size() >= 10 ? le16(body, 8) : 0;
        for (std::uint32_t i = 0; i < points && i / 2 < data.size(); ++i) {
          std::uint8_t b = data[i / 2];
          out.push_back(static_cast<std::uint8_t>('0' + ((i % 2 == 0 ? b >> 4 : b) & 1)));
        }
      } else {
        for (std::size_t i = 0; i + 1 < data.size(); i += 2) put_hex(out, le16(data, i), 4);
      }
      break;
    }
    case cmd::random_read: {
      std::uint32_t words = body.size() >= 6 ? body[4] : 0;
      std::size_t at = 0;
      for (std::uint32_t i = 0; i < words && at + 2 <= data.size(); ++i, at += 2) put_hex(out, le16(data, at), 4);
      for (; at + 4 <= data.size(); at += 4) put_hex(out, le16(data, at) | le16(data, at + 2) << 16, 8);
      break;
    }
    case cmd::read_type_name:
      if (data.size() >= 18) {
        out.insert(out.end(), data.begin(), data.begin() + 16);
        put_hex(out, le16(data, 16), 4);
      }
      break;
    case cmd::loopback:
      if (data.size() >= 2) {
        put_hex(out, le16(data, 0), 4);
        out.insert(out.end(), data.begin() + 2, data.end());
      }
      break;
    default:
      for (auto b : data) put_hex(out, b, 2);
      break;
  }
  return out;
}

std::optional<Bytes> response_from_text(const Bytes& body, const Bytes& text, std::string& error) {
  In in{text, 0, 0};
  Bytes out;
  std::uint16_t command = body.size() >= 4 ? static_cast<std::uint16_t>(le16(body, 0)) : 0;
  bool bits = body.size() >= 4 && (le16(body, 2) & 1);
  switch (command) {
    case cmd::batch_read:
      if (bits) {
        std::uint32_t points = body.size() >= 10 ? le16(body, 8) : 0;
        for (std::uint32_t i = 0; i < points; i += 2) {
          std::uint32_t hi = in.radix(1, 2), lo = i + 1 < points ? in.radix(1, 2) : 0;
          out.push_back(static_cast<std::uint8_t>(hi << 4 | lo));
        }
      } else {
        while (!in.bad && in.at < text.size()) put16(out, in.hex(4));
      }
      break;
    case cmd::random_read: {
      std::uint32_t words = body.size() >= 6 ? body[4] : 0, dwords = body.size() >= 6 ? body[5] : 0;
      for (std::uint32_t i = 0; i < words; ++i) put16(out, in.hex(4));
      for (std::uint32_t i = 0; i < dwords; ++i) {
        std::uint32_t v = in.hex(8);
        put16(out, v & 0xFFFF);
        put16(out, v >> 16);
      }
      break;
    }
    case cmd::read_type_name:
      if (text.size() != 20) {
        in.bad = end::length;
        break;
      }
      out.assign(text.begin(), text.begin() + 16);
      in.at = 16;
      put16(out, in.hex(4));
      break;
    case cmd::loopback: {
      std::uint32_t n = in.hex(4);
      put16(out, n);
      if (!in.bad && in.at + n == text.size()) {
        out.insert(out.end(), text.begin() + static_cast<long>(in.at), text.end());
        in.at = text.size();
      } else {
        in.bad = end::length;
      }
      break;
    }
    default:
      while (!in.bad && in.at < text.size()) out.push_back(static_cast<std::uint8_t>(in.hex(2)));
      break;
  }
  if (!in.bad && !in.done()) in.bad = end::length;
  if (in.bad) {
    error = in.bad == end::length ? tr("the ASCII response data has the wrong length ({0} characters)", text.size())
                                  : tr("the ASCII response data is not hex text");
    return std::nullopt;
  }
  return out;
}

}  // namespace sekimori::slmp::ascii
