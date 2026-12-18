// KOYO DirectNET on serial lines, or TCP / UDP through a serial gateway, built on the protocol SDK.
// The server plays a DirectLOGIC PLC (DL205 / DL405 / DL06) as a DirectNET slave. From
// AutomationDirect's "DirectNET" manual (DA-DNET-M, chapter 6 and the memory map appendices).
//
// A transfer is a dialogue, one byte sequence at a time:
//   master: enquiry   'N' (4Eh) slave+20h ENQ        slave: 'N' slave+20h ACK (or NAK)
//   master: header    SOH ... ETB LRC                slave: ACK (or NAK)
//   read:   slave: data block(s), master: ACK each; after the last, slave: EOT; master: EOT
//   write:  master: data block(s), slave: ACK each; master: EOT
// Header (17 bytes in HEX mode, 18 in ASCII mode; the 14 characters between SOH and ETB are ASCII):
//   SOH slave(2 hex) read/write('0' / '8') data type(1) address(4 hex) blocks(2 hex) partial(2 hex)
//   master(2 hex) ETB LRC
// The LRC is the XOR of the 14 characters: one byte in HEX mode, 2 hex characters in ASCII mode.
// Data block: STX data ETB|ETX LRC (ETX ends the last block). 256 data bytes a block (blocks and
// partial in the header count them). HEX mode sends the bytes, ASCII mode each byte as 2 hex
// characters; the LRC is the XOR of what is sent between STX and ETB/ETX (one byte / 2 characters).
// Words go low byte first.
// Data types (DL205 / DL405 memory map):
//   '1' (31h) V-memory: address = the octal V address + 1 (V2000 -> 0401h), 2 bytes a word
//   '2' (32h) inputs, a byte (8 points) each: 0101h X0.. (V40400..), 0181h SP0.. (V41200..)
//   '3' (33h) outputs and bits: 0101h Y (V40500), 0181h C (V40600), 0281h S (V41000),
//             0301h T status (V41100), 0321h CT status (V41140)
//   '9' (39h) diagnostic status: read as zeros here
// Every type is a view of the one V-memory, as in the PLC.
#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::directnet {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 10001;  // a serial gateway
constexpr std::uint8_t SOH = 0x01, STX = 0x02, ETX = 0x03, EOT = 0x04, ENQ = 0x05, ACK = 0x06, NAK = 0x15,
                       ETB = 0x17, SEQ = 'N';
constexpr std::uint8_t kOffset = 0x20;  // added to the slave address in the enquiry
constexpr std::uint32_t kBlock = 256;
constexpr std::uint32_t kVWords = 65535;  // V0..V177776 (the address is V + 1, 4 hex digits)
constexpr std::uint32_t kMaxBytes = 65535;
constexpr std::uint32_t kRead = 0, kWrite = 1;  // fault functions

std::string hex_text(std::uint64_t v, int chars) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%0*llX", chars, static_cast<unsigned long long>(v));
  std::string s = buf;
  return s.substr(s.size() - static_cast<std::size_t>(chars));
}

int hex_digit(std::uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

std::optional<std::uint32_t> hex_at(const Bytes& b, std::size_t at, std::size_t n) {
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < n; ++i) {
    int d = hex_digit(b[at + i]);
    if (d < 0) return std::nullopt;
    v = v * 16 + static_cast<std::uint32_t>(d);
  }
  return v;
}

std::uint8_t xor_of(const Bytes& b, std::size_t from, std::size_t to) {
  std::uint8_t x = 0;
  for (std::size_t i = from; i < to; ++i) x ^= b[i];
  return x;
}

void append_lrc(Bytes& out, std::uint8_t lrc, bool ascii) {
  if (ascii) {
    std::string t = hex_text(lrc, 2);
    out.insert(out.end(), t.begin(), t.end());
  } else {
    out.push_back(lrc);
  }
}

// ---------------------------------------------------------------------------------------------
// Memory map

struct ByteRange {
  std::uint8_t type;
  const char* name;
  std::uint32_t first;  // header address of its first byte
  std::uint32_t bytes;
  std::uint32_t vword;  // the V-memory word of its first byte (decimal)
};
const std::vector<ByteRange>& byte_ranges() {
  static const std::vector<ByteRange> list = {
      {'2', "X", 0x0101, 128, 040400}, {'2', "SP", 0x0181, 64, 041200}, {'3', "Y", 0x0101, 128, 040500},
      {'3', "C", 0x0181, 256, 040600}, {'3', "S", 0x0281, 128, 041000}, {'3', "T", 0x0301, 32, 041100},
      {'3', "CT", 0x0321, 32, 041140},
  };
  return list;
}

struct Loc {
  std::uint32_t word = 0;
  bool high = false;
};

// Where byte i of a transfer (type, address) lives in V-memory; nullopt outside the map.
std::optional<Loc> locate(std::uint8_t type, std::uint32_t address, std::uint32_t i) {
  if (type == '1') {
    if (address == 0) return std::nullopt;
    std::uint64_t w = static_cast<std::uint64_t>(address) - 1 + i / 2;
    if (w >= kVWords) return std::nullopt;
    return Loc{static_cast<std::uint32_t>(w), i % 2 == 1};
  }
  const std::uint64_t b = static_cast<std::uint64_t>(address) + i;
  for (const auto& r : byte_ranges()) {
    if (r.type == type && b >= r.first && b < r.first + r.bytes) {
      const auto off = static_cast<std::uint32_t>(b - r.first);
      return Loc{r.vword + off / 2, off % 2 == 1};
    }
  }
  return std::nullopt;
}

std::uint8_t get_byte(protocol::Memory& m, const Loc& l) {
  auto w = static_cast<std::uint16_t>(m.get(0, l.word));
  return static_cast<std::uint8_t>(l.high ? w >> 8 : w & 0xFF);
}
void set_byte(protocol::Memory& m, const Loc& l, std::uint8_t v) {
  auto w = static_cast<std::uint16_t>(m.get(0, l.word));
  w = l.high ? static_cast<std::uint16_t>((w & 0x00FF) | (v << 8)) : static_cast<std::uint16_t>((w & 0xFF00) | v);
  m.set(0, l.word, w);
}

// The data bytes of a block as sent.
Bytes encode_block(const Bytes& data, bool last, bool ascii) {
  Bytes out{STX};
  if (ascii) {
    for (auto b : data) {
      std::string t = hex_text(b, 2);
      out.insert(out.end(), t.begin(), t.end());
    }
  } else {
    out.insert(out.end(), data.begin(), data.end());
  }
  const std::uint8_t lrc = xor_of(out, 1, out.size());
  out.push_back(last ? ETX : ETB);
  append_lrc(out, lrc, ascii);
  return out;
}

std::vector<Bytes> encode_blocks(const Bytes& data, bool ascii) {
  std::vector<Bytes> out;
  for (std::size_t at = 0; at < data.size(); at += kBlock) {
    const std::size_t n = std::min<std::size_t>(kBlock, data.size() - at);
    Bytes part(data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + n));
    out.push_back(encode_block(part, at + n >= data.size(), ascii));
  }
  return out;
}

enum class BlockCheck { NeedMore, Bad, Good };

// A data block of n bytes at the start of b: its length on the wire, and the data when good.
BlockCheck read_block(const Bytes& b, std::uint32_t n, bool last, bool ascii, std::size_t& length, Bytes& data) {
  const std::size_t wire = ascii ? 2 * n : n;
  length = 1 + wire + 1 + (ascii ? 2 : 1);
  if (b.size() < length) return BlockCheck::NeedMore;
  if (b[0] != STX || b[1 + wire] != (last ? ETX : ETB)) return BlockCheck::Bad;
  const std::uint8_t lrc = xor_of(b, 1, 1 + wire);
  if (ascii) {
    auto got = hex_at(b, 2 + wire, 2);
    if (!got || *got != lrc) return BlockCheck::Bad;
    data.clear();
    for (std::size_t i = 0; i < n; ++i) {
      auto v = hex_at(b, 1 + 2 * i, 2);
      if (!v) return BlockCheck::Bad;
      data.push_back(static_cast<std::uint8_t>(*v));
    }
  } else {
    if (b[2 + wire] != lrc) return BlockCheck::Bad;
    data.assign(b.begin() + 1, b.begin() + static_cast<std::ptrdiff_t>(1 + wire));
  }
  return BlockCheck::Good;
}

std::uint32_t block_size(std::uint32_t total, std::uint32_t done) { return std::min(kBlock, total - done); }

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::optional<std::uint32_t> station;  // unset: answer any
  bool ascii = false;
};

enum class Phase { Idle, Selected, Writing, Reading, ReadEnd };

struct SessionState {
  Bytes buf;
  Phase phase = Phase::Idle;
  std::uint32_t station = 0;
  // the transfer
  std::uint8_t type = '1';
  std::uint32_t address = 0, total = 0;
  Bytes data;                  // write: received so far
  std::vector<Bytes> blocks;   // read: the blocks to send
  std::size_t next = 0;        // read: the next block to send
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) cfg_ = *o;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    s->buf.insert(s->buf.end(), data.begin(), data.end());
    while (!s->buf.empty() && step(s)) {
    }
    if (s->buf.size() > 4 * kBlock) {
      info(s, tr("{0} bytes that are not a {1} frame; discarded", s->buf.size(), "DirectNET"));
      s->buf.clear();
    }
  }

 private:
  void drop(const SessionPtr& s, std::size_t n) { s->buf.erase(s->buf.begin(), s->buf.begin() + static_cast<std::ptrdiff_t>(n)); }

  // Handles what starts the buffer; false when more bytes are needed.
  bool step(const SessionPtr& s) {
    Bytes& b = s->buf;
    if (b[0] == EOT) {  // the end of a transfer (or a reset) from the master
      if (s->phase == Phase::Writing) info(s, tr("EOT before the last data block; the write is dropped"));
      s->phase = Phase::Idle;
      drop(s, 1);
      return true;
    }
    if (b[0] == SEQ && s->phase != Phase::Writing) s->phase = Phase::Idle;  // a new enquiry
    switch (s->phase) {
      case Phase::Idle: return enquiry(s);
      case Phase::Selected: return header(s);
      case Phase::Writing: return write_block(s);
      case Phase::Reading:
        if (b[0] == ACK || b[0] == NAK) {
          if (b[0] == NAK) {
            reply(s, s->blocks[s->next - 1]);
          } else if (s->next < s->blocks.size()) {
            reply(s, s->blocks[s->next++]);
          } else {
            reply(s, Bytes{EOT});
            s->phase = Phase::ReadEnd;
          }
        }
        drop(s, 1);
        return true;
      case Phase::ReadEnd:
        drop(s, 1);
        return true;
    }
    return false;
  }

  bool enquiry(const SessionPtr& s) {
    Bytes& b = s->buf;
    if (b[0] != SEQ) {
      drop(s, 1);
      return true;
    }
    if (b.size() < 3) return false;
    if (b[2] != ENQ || b[1] < kOffset) {
      drop(s, 1);
      return true;
    }
    const std::uint32_t station = b[1] - kOffset;
    drop(s, 3);
    if (cfg_.station && station != *cfg_.station) {
      info(s, tr("station {0} is not ours, no response", station));
      return true;
    }
    s->station = station;
    s->phase = Phase::Selected;
    reply(s, Bytes{SEQ, static_cast<std::uint8_t>(station + kOffset), ACK});
    return true;
  }

  bool header(const SessionPtr& s) {
    Bytes& b = s->buf;
    if (b[0] != SOH) {
      drop(s, 1);
      return true;
    }
    const std::size_t length = cfg_.ascii ? 18 : 17;
    if (b.size() < length) return false;
    Bytes h(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(length));
    drop(s, length);
    const std::uint8_t lrc = xor_of(h, 1, 15);
    const bool lrc_ok = h[15] == ETB && (cfg_.ascii ? hex_at(h, 16, 2) == std::optional<std::uint32_t>(lrc) : h[16] == lrc);
    if (!lrc_ok) {
      info(s, tr("the header's LRC does not match; NAK"));
      reply(s, Bytes{NAK});
      return true;
    }
    auto slave = hex_at(h, 1, 2);
    auto address = hex_at(h, 5, 4);
    auto blocks = hex_at(h, 9, 2);
    auto partial = hex_at(h, 11, 2);
    const std::uint8_t rw = h[3], type = h[4];
    std::string why;
    if (!slave || !address || !blocks || !partial || (rw != '0' && rw != '8')) why = tr("the header is not DirectNET");
    else if (*slave != s->station) why = tr("the header is for station {0}, the enquiry was for {1}", *slave, s->station);
    const std::uint32_t total = blocks && partial ? *blocks * kBlock + *partial : 0;
    const bool write = rw == '8';
    if (why.empty() && (total == 0 || total > kMaxBytes)) why = tr("the header asks for {0} bytes", total);
    if (why.empty() && type != '1' && type != '2' && type != '3' && type != '9') why = tr("data type {0} is not served", hex_text(type, 2));
    if (why.empty() && type == '9' && write) why = tr("the diagnostic status cannot be written");
    std::optional<Loc> first;
    if (why.empty() && type != '9') {
      for (std::uint32_t i = 0; i < total; ++i) {
        auto l = locate(type, *address, i);
        if (!l) {
          why = tr("data type {0} has no byte at {1}", hex_text(type, 2), hex_text(*address + i, 4));
          break;
        }
        if (i == 0) first = l;
      }
    }
    if (!why.empty()) {
      info(s, tr("{0}; NAK", why));
      reply(s, Bytes{NAK});
      return true;
    }
    FaultRequest fr;
    fr.function = write ? kWrite : kRead;
    fr.unit = s->station;
    fr.area = "V";
    if (first) fr.address = first->word;
    fr.count = std::max<std::uint32_t>(1, (total + 1) / 2);
    auto rule = select_fault(s, fr);
    bool refuse = false;
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t) { refuse = true; };
    faults.bad_checksum = [](Bytes& out) { out.back() = static_cast<std::uint8_t>(out.back() ^ 0x01); };
    faults.edit(rule);
    if (refuse) {
      reply(s, Bytes{NAK}, rule);
      return true;
    }
    s->type = type;
    s->address = *address;
    s->total = total;
    if (write) {
      s->data.clear();
      s->phase = Phase::Writing;
      reply(s, Bytes{ACK}, rule);
      return true;
    }
    Bytes data;
    {
      auto& m = memory();
      std::lock_guard lock(m.mutex());
      for (std::uint32_t i = 0; i < total; ++i) {
        auto l = type == '9' ? std::nullopt : locate(type, *address, i);
        data.push_back(l ? get_byte(m, *l) : 0);
      }
    }
    s->blocks = encode_blocks(data, cfg_.ascii);
    s->next = 1;
    s->phase = Phase::Reading;
    Bytes out{ACK};
    Bytes block = s->blocks[0];
    if (rule && rule->action == FaultAction::BadChecksum) faults.finish(rule, block);
    out.insert(out.end(), block.begin(), block.end());
    reply(s, std::move(out), rule);
    return true;
  }

  bool write_block(const SessionPtr& s) {
    Bytes& b = s->buf;
    if (b[0] != STX) {
      drop(s, 1);
      return true;
    }
    const auto done = static_cast<std::uint32_t>(s->data.size());
    const std::uint32_t n = block_size(s->total, done);
    const bool last = done + n >= s->total;
    std::size_t length = 0;
    Bytes data;
    switch (read_block(b, n, last, cfg_.ascii, length, data)) {
      case BlockCheck::NeedMore: return false;
      case BlockCheck::Bad:
        drop(s, std::min(length, b.size()));
        info(s, tr("a data block that does not check; NAK"));
        reply(s, Bytes{NAK});
        return true;
      case BlockCheck::Good: break;
    }
    drop(s, length);
    s->data.insert(s->data.end(), data.begin(), data.end());
    if (last) {
      auto& m = memory();
      std::lock_guard lock(m.mutex());
      for (std::uint32_t i = 0; i < s->total; ++i) set_byte(m, *locate(s->type, s->address, i), s->data[i]);
      s->phase = Phase::Selected;  // the master's EOT ends it
    }
    reply(s, Bytes{ACK});
    return true;
  }

  ServerConfig cfg_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  std::uint32_t station = 1;
  bool ascii = false;
};

struct Step : protocol::Request {
  bool write = false;
  std::uint8_t type = '1';
  std::uint32_t address = 0;
  std::uint32_t total = 0;  // bytes
  Bytes data;               // write
  enum class Reads { Words, Bits, Bytes } reads = Reads::Words;
  std::uint32_t first_bit = 0, bits = 0;  // Bits: which bits of the bytes read
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg) {}

 protected:
  enum class Stage { Idle, EnqReply, HeaderAck, WriteAck, ReadBlock, ReadEot };

  void reset() override {
    buf_.clear();
    got_.clear();
    rx_.clear();
    stage_ = Stage::Idle;
  }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "DirectNET");
      return std::nullopt;
    }
    reset();
    stage_ = Stage::EnqReply;
    return Bytes{SEQ, static_cast<std::uint8_t>(cfg_.station + kOffset), ENQ};
  }

  void on_data(const Bytes& data) override {
    if (!waiting() || stage_ == Stage::Idle) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    buf_.insert(buf_.end(), data.begin(), data.end());
    rx_.insert(rx_.end(), data.begin(), data.end());
    while (!buf_.empty() && stage_ != Stage::Idle && advance()) {
    }
  }

 private:
  const Step& step() { return dynamic_cast<const Step&>(*current().request); }

  void drop(std::size_t n) { buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(n)); }

  void finish(protocol::Status status, std::string message, std::uint32_t code = 0) {
    protocol::Result r;
    r.status = status;
    r.message = std::move(message);
    r.exc_code = code;
    r.response = rx_;
    stage_ = Stage::Idle;
    buf_.clear();
    complete(std::move(r));
  }

  // Ends the transfer with EOT, then the request.
  void abort(protocol::Status status, std::string message, std::uint32_t code = 0) {
    send_bytes(Bytes{EOT});
    finish(status, std::move(message), code);
  }

  Bytes header_bytes(const Step& st) {
    std::string t = hex_text(cfg_.station, 2) + (st.write ? "8" : "0") + std::string(1, static_cast<char>(st.type)) +
                    hex_text(st.address, 4) + hex_text(st.total / kBlock, 2) + hex_text(st.total % kBlock, 2) + "00";
    Bytes out{SOH};
    out.insert(out.end(), t.begin(), t.end());
    const std::uint8_t lrc = xor_of(out, 1, out.size());
    out.push_back(ETB);
    append_lrc(out, lrc, cfg_.ascii);
    return out;
  }

  void send_write_block() {
    const Step& st = step();
    const auto done = static_cast<std::uint32_t>(got_.size());  // bytes sent and acknowledged
    const std::uint32_t n = block_size(st.total, done);
    Bytes part(st.data.begin() + done, st.data.begin() + done + n);
    sending_ = n;
    send_bytes(encode_block(part, done + n >= st.total, cfg_.ascii));
  }

  bool advance() {
    const Step& st = step();
    switch (stage_) {
      case Stage::EnqReply: {
        if (buf_[0] != SEQ) {
          abort(protocol::Status::Error, tr("not a {0} answer", "DirectNET"));
          return false;
        }
        if (buf_.size() < 3) return false;
        const auto station = static_cast<std::uint32_t>(buf_[1] - kOffset);
        const std::uint8_t answer = buf_[2];
        drop(3);
        if (station != cfg_.station) {
          abort(protocol::Status::Error, tr("the answer is from station {0}, expected {1}", station, cfg_.station));
          return false;
        }
        if (answer == NAK) {
          abort(protocol::Status::Exception, tr("the PLC answered NAK to the enquiry"), NAK);
          return false;
        }
        if (answer != ACK) {
          abort(protocol::Status::Error, tr("not a {0} answer", "DirectNET"));
          return false;
        }
        send_bytes(header_bytes(st));
        stage_ = Stage::HeaderAck;
        return true;
      }
      case Stage::HeaderAck:
      case Stage::WriteAck: {
        const std::uint8_t c = buf_[0];
        const bool header = stage_ == Stage::HeaderAck;
        drop(1);
        if (c == NAK) {
          abort(protocol::Status::Exception,
                header ? tr("the PLC answered NAK to the header") : tr("the PLC answered NAK to a data block"), NAK);
          return false;
        }
        if (c == EOT) {
          abort(protocol::Status::Exception, tr("the PLC ended the transfer (EOT)"), EOT);
          return false;
        }
        if (c != ACK) {
          abort(protocol::Status::Error, tr("not a {0} answer", "DirectNET"));
          return false;
        }
        if (header && !st.write) {
          stage_ = Stage::ReadBlock;
          return true;
        }
        if (!header) got_.resize(got_.size() + sending_);
        if (got_.size() >= st.total) {
          send_bytes(Bytes{EOT});
          finish(protocol::Status::Ok, {});
          return false;
        }
        stage_ = Stage::WriteAck;
        send_write_block();
        return true;
      }
      case Stage::ReadBlock: {
        if (buf_[0] == EOT) {
          abort(protocol::Status::Exception, tr("the PLC ended the transfer (EOT)"), EOT);
          return false;
        }
        const auto done = static_cast<std::uint32_t>(got_.size());
        const std::uint32_t n = block_size(st.total, done);
        const bool last = done + n >= st.total;
        std::size_t length = 0;
        Bytes data;
        switch (read_block(buf_, n, last, cfg_.ascii, length, data)) {
          case BlockCheck::NeedMore: return false;
          case BlockCheck::Bad:
            abort(protocol::Status::Error, tr("the data block does not check (STX, length, ETB / ETX or LRC)"));
            return false;
          case BlockCheck::Good: break;
        }
        drop(length);
        got_.insert(got_.end(), data.begin(), data.end());
        send_bytes(Bytes{ACK});
        if (last) stage_ = Stage::ReadEot;
        return true;
      }
      case Stage::ReadEot: {
        const std::uint8_t c = buf_[0];
        drop(1);
        if (c != EOT) {
          abort(protocol::Status::Error, tr("no EOT after the last data block"));
          return false;
        }
        send_bytes(Bytes{EOT});
        Bytes data = got_;
        protocol::Result r;
        r.status = protocol::Status::Ok;
        r.response = rx_;
        switch (st.reads) {
          case Step::Reads::Words:
            for (std::size_t i = 0; i + 1 < data.size(); i += 2) r.values.push_back(data[i] | (data[i + 1] << 8));
            break;
          case Step::Reads::Bits:
            for (std::uint32_t i = 0; i < st.bits; ++i) {
              const std::uint32_t bit = st.first_bit + i;
              r.values.push_back((data[bit / 8] >> (bit % 8)) & 1);
            }
            break;
          case Step::Reads::Bytes:
            for (auto x : data) r.values.push_back(x);
            break;
        }
        stage_ = Stage::Idle;
        buf_.clear();
        complete(std::move(r));
        return false;
      }
      case Stage::Idle: return false;
    }
    return false;
  }

  ClientConfig cfg_;
  Stage stage_ = Stage::Idle;
  Bytes buf_;
  Bytes rx_;      // everything received for the request
  Bytes got_;     // read: the data so far; write: the bytes acknowledged
  std::uint32_t sending_ = 0;
};

// ---------------------------------------------------------------------------------------------
// The protocol

struct Name {
  bool word = true;          // V-memory
  std::uint32_t number = 0;  // V address, or the point
  const ByteRange* range = nullptr;
};

Name name_of(const YAML::Node& n, const std::string& what) {
  const std::string t = text(n, what);
  std::size_t i = 0;
  while (i < t.size() && std::isalpha(static_cast<unsigned char>(t[i]))) ++i;
  const std::string letters = t.substr(0, i);
  const std::string digits = t.substr(i);
  bool ok = !digits.empty() && digits.size() <= 6;
  std::uint64_t v = 0;
  for (char c : digits) {
    if (c < '0' || c > '7') ok = false;
    v = v * 8 + static_cast<std::uint64_t>(c - '0');
  }
  Name out;
  if (ok && letters == "V" && v < kVWords) {
    out.number = static_cast<std::uint32_t>(v);
    return out;
  }
  if (ok) {
    for (const auto& r : byte_ranges()) {
      if (letters == r.name && v < r.bytes * 8) {
        out.word = false;
        out.range = &r;
        out.number = static_cast<std::uint32_t>(v);
        return out;
      }
    }
  }
  fail(n, "\"{0}\" is not a DirectLOGIC address (V2000, X0, Y17, C100, S0, T0, CT0, SP0; numbers in octal)", t);
  return out;
}

class DirectNetProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "koyo-directnet"; }
  std::string title() const override { return "KOYO DirectNET"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"serial", "tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"station", "mode"}; }
  std::vector<std::string> server_keys() const override { return {"station", "mode"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("station", tr("Station"), 1, 90, "1"),
      protocol::choice_field("mode", tr("Mode"), {{"hex", "HEX"}, {"ascii", "ASCII"}})};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("station", tr("Station"), 1, 90, tr("any")),
      protocol::choice_field("mode", tr("Mode"), {{"hex", "HEX"}, {"ascii", "ASCII"}})};
  }

  static bool ascii_of(const YAML::Node& n) {
    std::string m = text(n, "mode");
    if (m != "hex" && m != "ascii") fail(n, "mode is hex or ascii");
    return m == "ascii";
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["station"]) o->station = static_cast<std::uint32_t>(integer_in(root["station"], "station", 1, 90));
    if (root["mode"]) o->ascii = ascii_of(root["mode"]);
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap() && node["station"]) o->station = static_cast<std::uint32_t>(integer_in(node["station"], "station", 1, 90));
    if (node && node.IsMap() && node["mode"]) o->ascii = ascii_of(node["mode"]);
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "V") return tr("V memory");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "read") return tr("Read");
    if (n == "write") return tr("Write");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override {
    return {{"V", protocol::ValueType::UInt, kVWords}};
  }

  // { read: V2000, count: 4 } (words) | { read: X0, count: 16 } (points) |
  // { write: V2000, values: [...] } | { write: Y0, values: [1, 0, ...] } (whole bytes: Y0, Y10, ...) |
  // { read_raw: { type: 0x33, address: 0x0181 }, bytes: 2 } | { write_raw: { type, address }, values: [bytes] }
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    static const char* kKinds = "read, write, read_raw, write_raw";
    if (!n.IsMap()) fail(n, "request must be a map: {0}", kKinds);
    check_keys(n, {"read", "write", "count", "value", "values", "read_raw", "write_raw", "bytes"});
    auto step = std::make_shared<Step>();
    auto values_of = [&]() {
      YAML::Node v = n["values"] ? n["values"] : n["value"];
      if (!v) fail(n, "write needs value or values");
      return std::make_pair(number_list(v), v);
    };
    auto check_range = [&](const YAML::Node& at) {
      if (step->total == 0 || step->total > kMaxBytes) fail(at, "a request takes 1..{0} bytes", kMaxBytes);
      for (std::uint32_t i = 0; i < step->total; ++i) {
        if (!locate(step->type, step->address, i) && step->type != '9')
          fail(at, "data type {0} has no byte at {1}", hex_text(step->type, 2), hex_text(step->address + i, 4));
      }
    };
    if (n["read_raw"] || n["write_raw"]) {
      const bool write = static_cast<bool>(n["write_raw"]);
      const YAML::Node at = write ? n["write_raw"] : n["read_raw"];
      if (!at.IsMap()) fail(at, "{0} is a map: type and address", write ? "write_raw" : "read_raw");
      check_keys(at, {"type", "address"});
      if (!at["type"] || !at["address"]) fail(at, "{0} is a map: type and address", write ? "write_raw" : "read_raw");
      const auto type = integer_in(at["type"], "type", 0x31, 0x39);
      if (type != 0x31 && type != 0x32 && type != 0x33 && type != 0x39) fail(at["type"], "type is 0x31, 0x32, 0x33 or 0x39");
      step->type = static_cast<std::uint8_t>(type);
      step->address = static_cast<std::uint32_t>(integer_in(at["address"], "address", 0, 0xFFFF));
      step->reads = Step::Reads::Bytes;
      step->write = write;
      if (write) {
        auto [vals, vnode] = values_of();
        for (const auto& x : vals) {
          if (!x.is_number_integer() || x.get<long long>() < 0 || x.get<long long>() > 255) fail(vnode, "{0} must be {1}..{2}", "value", 0, 255);
          step->data.push_back(static_cast<std::uint8_t>(x.get<long long>()));
        }
        step->total = static_cast<std::uint32_t>(step->data.size());
      } else {
        step->total = static_cast<std::uint32_t>(n["bytes"] ? integer_in(n["bytes"], "bytes", 1, kMaxBytes) : 1);
      }
      check_range(at);
      return step;
    }
    const bool rd = static_cast<bool>(n["read"]);
    const char* what = rd ? "read" : "write";
    const YAML::Node target = n[what];
    if (!target) fail(n, "request must be a map: {0}", kKinds);
    const Name name = name_of(target, what);
    step->write = !rd;
    if (name.word) {
      step->type = '1';
      step->address = name.number + 1;
      if (rd) {
        step->total = 2 * static_cast<std::uint32_t>(n["count"] ? integer_in(n["count"], "count", 1, kMaxBytes / 2) : 1);
      } else {
        auto [vals, vnode] = values_of();
        for (const auto& x : vals) {
          if (!x.is_number_integer() || x.get<long long>() < -32768 || x.get<long long>() > 65535)
            fail(vnode, "{0} must be {1}..{2}", "value", -32768, 65535);
          const auto w = static_cast<std::uint16_t>(x.get<long long>());
          step->data.push_back(static_cast<std::uint8_t>(w & 0xFF));
          step->data.push_back(static_cast<std::uint8_t>(w >> 8));
        }
        step->total = static_cast<std::uint32_t>(step->data.size());
      }
      check_range(target);
      return step;
    }
    step->type = static_cast<std::uint8_t>(name.range->type);
    step->address = name.range->first + name.number / 8;
    if (rd) {
      const auto count = static_cast<std::uint32_t>(n["count"] ? integer_in(n["count"], "count", 1, 2048) : 1);
      step->reads = Step::Reads::Bits;
      step->first_bit = name.number % 8;
      step->bits = count;
      step->total = (step->first_bit + count + 7) / 8;
      if (name.number + count > name.range->bytes * 8)
        fail(target, "\"{0}\" and {1} after it do not fit in the device", text(target, what), count - 1);
      check_range(target);
      return step;
    }
    auto [vals, vnode] = values_of();
    if (name.number % 8 != 0 || vals.size() % 8 != 0)
      fail(vnode, "a write of points takes whole bytes: from a point ending in 0 (Y0, Y10), 8, 16, ... values");
    if (name.number + vals.size() > name.range->bytes * 8)
      fail(target, "\"{0}\" and {1} after it do not fit in the device", text(target, what), vals.size() - 1);
    for (std::size_t i = 0; i < vals.size(); ++i) {
      if (!vals[i].is_number_integer() || vals[i].get<long long>() < 0 || vals[i].get<long long>() > 1)
        fail(vnode, "{0} must be {1}..{2}", "value", 0, 1);
      if (i % 8 == 0) step->data.push_back(0);
      if (vals[i].get<long long>() == 1) step->data.back() = static_cast<std::uint8_t>(step->data.back() | (1u << (i % 8)));
    }
    step->total = static_cast<std::uint32_t>(step->data.size());
    check_range(target);
    return step;
  }

  std::optional<std::uint32_t> parse_function(const std::string& t) const override {
    if (t == "read") return kRead;
    if (t == "write") return kWrite;
    return std::nullopt;
  }
  std::vector<std::string> function_names() const override { return {"read", "write"}; }
  std::string function_name(std::uint32_t code) const override { return code == kWrite ? "write" : "read"; }
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::BadChecksum});
  }

  std::shared_ptr<protocol::Server> create_server(asio::io_context& io, protocol::ServerSettings s) const override {
    return std::make_shared<Server>(io, std::move(s));
  }
  std::shared_ptr<protocol::Client> create_client(asio::io_context& io, transport::ChannelPtr main,
                                                  protocol::ClientSettings s) const override {
    ClientConfig cfg;
    if (const auto* o = dynamic_cast<const ClientConfig*>(s.options.get())) cfg = *o;
    auto c = std::make_shared<Client>(io, std::move(main), s.timeout_ms, cfg);
    c->start();
    return c;
  }
};

}  // namespace

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<DirectNetProtocol>(); }

}  // namespace sekimori::directnet
