// Omron Host Link (SYSMAC WAY): C-mode commands and FINS commands in text frames over a serial
// line (or TCP / UDP through a serial gateway), built on the protocol SDK. Both kinds of command
// work on the same memory: the FINS areas (fins/fins.hpp).
//
//   command:  "@" unit(2) header(2) text FCS(2) "*" CR        e.g. "@00RD00000002" FCS "*" CR
//   answer:   "@" unit(2) header(2) end code(2) data FCS "*" CR   "@00RD0000641234" FCS "*" CR
//
// The FCS is the XOR of every character from "@" to the end of the text, as 2 hex digits. Word
// numbers and counts are 4 BCD digits; data is 4 hex digits per word. A read answer longer than
// 30 words comes in frames: the first holds 30 words and ends in FCS CR (no "*"); each CR the host
// sends brings the next (31 words each); the last ends in FCS "*" CR. A header the PLC does not
// know gets "IC".
//
// C-mode commands (CS / CJ mapping): RR / WR (CIO), RL / WL (LR = CIO 1000..1199), RH / WH (HR),
// RJ / WJ (AR), RD / WD (DM), RC / WC (timer present values, TIM), TS (test: the text comes back).
//
// FINS (header FA):
//   command:  "@" unit(2) "FA" wait(1) FINS(hex) FCS "*" CR
//   answer:   "@" unit(2) "FA" end code(2) FINS(hex) FCS "*" CR
// The FINS part has the whole 10-byte header when the ICF's top bit is set; otherwise the short
// form ICF DA2 SA2 SID (to the CPU the line is on). The answer uses the command's form (the short
// answer's ICF is 40). Commands are those of the fins protocol (memory read / write / fill,
// multiple read, CPU unit data / status, clock).
#include "protocol.hpp"

#include <cctype>
#include <cstdio>
#include <deque>

#include "byte_order.hpp"
#include "fins/fins.hpp"
#include "fins/request.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::omron_hostlink {

using namespace yaml_util;

namespace {

constexpr std::uint16_t kDefaultPort = 9600;
constexpr std::size_t kMaxFrame = 1024;
constexpr std::uint32_t kFirstFrameWords = 30;
constexpr std::uint32_t kNextFrameWords = 31;

// The C-mode areas, their read / write headers, and where they are in the FINS areas.
struct Area {
  const char* name;
  const char* read;
  const char* write;
  const char* fins;     // the FINS area
  std::uint32_t offset; // the first word there
  std::uint32_t size;   // words (4 BCD digits at most)
};
const Area kAreas[] = {
    {"CIO", "RR", "WR", "CIO", 0, 6144}, {"LR", "RL", "WL", "CIO", 1000, 200}, {"HR", "RH", "WH", "HR", 0, 512},
    {"AR", "RJ", "WJ", "AR", 0, 960},    {"DM", "RD", "WD", "DM", 0, 10000},   {"TC", "RC", "WC", "TIM", 0, 4096},
};

std::size_t fins_area(const Area& a) {
  auto areas = fins::memory_areas();
  for (std::size_t i = 0; i < areas.size(); ++i) {
    if (areas[i].name == a.fins) return i;
  }
  return 0;
}

// Header codes, numbered for fault rules' `function:`.
struct Header {
  const char* name;
  std::uint32_t code;
};
const Header kHeaders[] = {{"RR", 1}, {"RL", 2},  {"RH", 3},  {"RJ", 4},  {"RD", 5},  {"RC", 6}, {"WR", 7},
                           {"WL", 8}, {"WH", 9},  {"WJ", 10}, {"WD", 11}, {"WC", 12}, {"TS", 13}};

std::optional<std::uint32_t> header_code(const std::string& name) {
  for (const auto& h : kHeaders) {
    if (name == h.name) return h.code;
  }
  return std::nullopt;
}

std::vector<protocol::AreaInfo> memory_areas() { return fins::memory_areas(); }

namespace end {
constexpr std::uint32_t ok = 0x00;
constexpr std::uint32_t fcs = 0x13;
constexpr std::uint32_t format = 0x14;
constexpr std::uint32_t entry = 0x15;  // words past the area, or not BCD
}  // namespace end

std::string fcs(const std::string& s) {
  unsigned x = 0;
  for (unsigned char c : s) x ^= c;
  char buf[4];
  std::snprintf(buf, sizeof buf, "%02X", x & 0xFF);
  return buf;
}

std::optional<std::uint32_t> bcd4(const std::string& s, std::size_t at) {
  if (at + 4 > s.size()) return std::nullopt;
  std::string d = s.substr(at, 4);
  if (d.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
  return static_cast<std::uint32_t>(std::stoul(d));
}

std::string digits4(std::uint32_t v) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "%04u", v % 10000);
  return buf;
}

std::string hex4(std::uint16_t w) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "%04X", w);
  return buf;
}

std::optional<std::uint16_t> parse_hex4(const std::string& s, std::size_t at) {
  if (at + 4 > s.size()) return std::nullopt;
  std::string d = s.substr(at, 4);
  if (d.find_first_not_of("0123456789ABCDEF") != std::string::npos) return std::nullopt;
  return static_cast<std::uint16_t>(std::stoul(d, nullptr, 16));
}

std::string hex2(std::uint32_t v) {
  char buf[4];
  std::snprintf(buf, sizeof buf, "%02X", v & 0xFF);
  return buf;
}

// FINS in Host Link: the whole 10-byte header when the ICF's top bit (gateway) is set, otherwise
// the short form ICF DA2 SA2 SID.
constexpr std::uint8_t kIcfGateway = 0x80;
constexpr std::size_t kShortHeader = 4;

Bytes to_host_link(const Bytes& frame) {
  if (frame.size() < fins::header_size || (frame[0] & kIcfGateway)) return frame;
  Bytes out{frame[0], frame[5], frame[8], frame[9]};  // ICF DA2 SA2 SID
  out.insert(out.end(), frame.begin() + fins::header_size, frame.end());
  return out;
}

Bytes from_host_link(const Bytes& b) {
  if (b.empty() || (b[0] & kIcfGateway) || b.size() < kShortHeader) return b;  // parse_frame finds what is wrong
  Bytes out{b[0], 0x00, 0x02, 0x00, 0x00, b[1], 0x00, 0x00, b[2], b[3]};
  out.insert(out.end(), b.begin() + kShortHeader, b.end());
  return out;
}

// A frame ends in CR (after "*" or, for a frame of a longer answer, after the FCS).
protocol::FrameCutter make_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    for (std::size_t i = 0; i < b.size(); ++i) {
      if (b[i] == '\r') return protocol::Measured::frame(i + 1);
    }
    if (b.size() > kMaxFrame) return protocol::Measured::bad(tr("a line of {0} bytes without an end; discarded", b.size()));
    return protocol::Measured::need_more();
  });
}

std::string line_text(const Bytes& frame) {
  std::string s(frame.begin(), frame.end());
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
  return s;
}

// ---------------------------------------------------------------------------------------------
// Server

struct ServerConfig : protocol::Options {
  std::optional<std::uint32_t> unit;  // unset: answer any
};

struct Answer {
  std::string header;
  std::uint32_t end = end::ok;
  std::string data;
  std::uint32_t words = 0;  // a read: the words in data (frames split at word boundaries)
  FaultRequest fault;
};

Answer process(protocol::Memory& m, const std::string& header, const std::string& text) {
  Answer ans;
  ans.header = header;
  auto code = header_code(header);
  ans.fault.function = code.value_or(0);
  if (header == "TS") {
    ans.data = text;
    return ans;
  }
  std::optional<std::size_t> area;
  bool write = false;
  for (std::size_t i = 0; i < std::size(kAreas); ++i) {
    if (header == kAreas[i].read) area = i;
    if (header == kAreas[i].write) area = i, write = true;
  }
  if (!area) return ans;  // not reached: unknown headers get IC
  auto fail_with = [&](std::uint32_t e) {
    ans.end = e;
    ans.data.clear();
    ans.words = 0;
    return ans;
  };
  const Area& a = kAreas[*area];
  const std::size_t mem = fins_area(a);
  ans.fault.area = a.fins;
  auto first = bcd4(text, 0);
  if (text.size() < 4) return fail_with(end::format);
  if (!first) return fail_with(end::entry);
  ans.fault.address = a.offset + *first;
  std::lock_guard lock(m.mutex());
  if (!write) {
    if (text.size() != 8) return fail_with(end::format);
    auto n = bcd4(text, 4);
    if (!n) return fail_with(end::entry);
    const std::uint32_t count = *n;
    if (count == 0 || *first + count > a.size) return fail_with(end::entry);
    ans.fault.count = count;
    for (std::uint32_t i = 0; i < count; ++i) {
      ans.data += hex4(static_cast<std::uint16_t>(m.get(mem, a.offset + *first + i)));
    }
    ans.words = count;
    return ans;
  }
  const std::size_t data = text.size() - 4;
  if (data == 0 || data % 4 != 0) return fail_with(end::format);
  const std::uint32_t count = static_cast<std::uint32_t>(data / 4);
  if (*first + count > a.size) return fail_with(end::entry);
  std::vector<std::uint16_t> values;
  for (std::uint32_t i = 0; i < count; ++i) {
    auto v = parse_hex4(text, 4 + 4 * i);
    if (!v) return fail_with(end::format);
    values.push_back(*v);
  }
  ans.fault.count = count;
  for (std::uint32_t i = 0; i < count; ++i) m.set(mem, a.offset + *first + i, values[i]);
  return ans;
}

struct SessionState {
  protocol::FrameCutter cutter = make_cutter();
  std::deque<Bytes> pending;  // the rest of a longer answer, a frame for each CR
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) cfg_ = *o;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    for (auto& frame : frames(s, s->cutter, data)) on_frame(s, frame);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& frame) {
    std::string line = line_text(frame);
    if (line.empty()) {
      // a CR alone: the next frame of a longer answer
      if (s->pending.empty()) return;
      Bytes next = std::move(s->pending.front());
      s->pending.pop_front();
      reply(s, std::move(next), std::nullopt);
      return;
    }
    s->pending.clear();  // any other command ends a longer answer
    auto at = line.rfind('@');
    if (at == std::string::npos) {
      info(s, tr("not a {0} command; discarded", "Host Link"));
      return;
    }
    line.erase(0, at);  // what came before the last "@" was a broken frame
    if (line.size() < 5) {
      info(s, tr("not a {0} command; discarded", "Host Link"));
      return;
    }
    std::string unit = line.substr(1, 2);
    auto u = bcd4("00" + unit, 0);
    if (!u) {
      info(s, tr("station \"{0}\" is not a number; discarded", unit));
      return;
    }
    if (cfg_.unit && *u != *cfg_.unit) {
      info(s, tr("unit {0} is not ours, no response", *u));
      return;
    }
    std::string header = line.substr(3, 2);
    Answer ans;
    ans.header = header;
    const bool is_fins = header == "FA";
    bool known = is_fins || header_code(header).has_value();
    std::optional<FinsAnswer> fins_ans;
    if (line.size() < 8 || line.back() != '*') {
      ans.end = end::format;
    } else {
      std::string body = line.substr(0, line.size() - 3);
      if (line.substr(line.size() - 3, 2) != fcs(body)) {
        ans.end = end::fcs;
      } else if (is_fins) {
        fins_ans = process_fins(s, body.substr(5), *u);
        if (!fins_ans) ans.end = end::format;
        else ans.fault = fins_ans->fault;
      } else if (known) {
        ans = process(memory(), header, body.substr(5));
      }
    }
    ans.fault.unit = *u;
    auto rule = select_fault(s, ans.fault);
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      if (fins_ans) {
        fins_ans->code = static_cast<std::uint16_t>(c);
        fins_ans->data.clear();
        return;
      }
      ans.end = c & 0xFF;
      ans.data.clear();
      ans.words = 0;
    };
    faults.wrong_unit = [&] { unit = digits4((*u + 1) % 32).substr(2); };
    faults.wrong_function = [&] {
      if (fins_ans) {
        auto& c = fins_ans->reply.command;
        c = static_cast<std::uint16_t>((c & 0xFF00) | ((c + 1) & 0xFF));
        return;
      }
      if (!known || is_fins) return;
      header = header == "RD" ? "RR" : "RD";
    };
    faults.edit(rule);
    if (fins_ans) {
      if (fins_ans->no_response) return;
      fins_ans->reply.rest.clear();
      put_be16(fins_ans->reply.rest, fins_ans->code);
      fins_ans->reply.rest.insert(fins_ans->reply.rest.end(), fins_ans->data.begin(), fins_ans->data.end());
      ans.data = to_hex(to_host_link(fins::build_frame(fins_ans->reply)), "");
    }
    if (!known) {
      std::string t = "@" + unit + "IC";
      send_frame(s, t, true, rule);
      return;
    }
    const std::string head = "@" + unit + header + hex2(ans.end);
    if (ans.words <= kFirstFrameWords) {
      send_frame(s, head + ans.data, true, rule);
      return;
    }
    // A longer answer: the first frame now, the others for each CR.
    std::size_t pos = 4 * kFirstFrameWords;
    std::vector<std::string> parts{head + ans.data.substr(0, pos)};
    while (pos < ans.data.size()) {
      parts.push_back(ans.data.substr(pos, 4 * kNextFrameWords));
      pos += 4 * kNextFrameWords;
    }
    for (std::size_t i = 1; i < parts.size(); ++i) {
      bool last = i + 1 == parts.size();
      s->pending.push_back(build(parts[i], last, last ? rule : std::nullopt));
    }
    reply(s, build(parts[0], false, std::nullopt), rule);  // byte-level faults on the first frame
  }

  struct FinsAnswer {
    fins::Frame reply;
    std::uint16_t code = 0;
    Bytes data;
    bool no_response = false;
    FaultRequest fault;
  };

  // The FINS part of an FA command: wait time (1 hex digit) and the frame in hex. nullopt: a
  // format error (end code 14).
  std::optional<FinsAnswer> process_fins(const SessionPtr& s, const std::string& text, std::uint32_t unit) {
    if (text.size() < 2 || !std::isxdigit(static_cast<unsigned char>(text[0]))) return std::nullopt;
    auto bytes = parse_hex(text.substr(1));
    if (!bytes || bytes->empty()) return std::nullopt;
    std::string error;
    auto f = fins::parse_frame(from_host_link(*bytes), error);
    if (!f) {
      info(s, tr("{0}, no response", error));
      return std::nullopt;
    }
    FinsAnswer a;
    a.code = fins::process(memory(), f->command, f->rest, a.data);
    a.no_response = (f->header.icf & fins::icf_no_response) != 0;
    a.reply.header = fins::reply_header(f->header);
    if (!(f->header.icf & kIcfGateway)) a.reply.header.icf = fins::icf_response;  // the short form
    a.reply.command = f->command;
    a.fault = fins::fault_request(f->command, f->rest, static_cast<std::uint8_t>(unit));
    return a;
  }

  // text + FCS + ("*" CR | CR); bad_checksum changes the FCS.
  static Bytes build(const std::string& text, bool last, const std::optional<FaultRule>& rule) {
    std::string out = text + fcs(text) + (last ? "*\r" : "\r");
    Bytes b(out.begin(), out.end());
    protocol::ResponseFaults faults;
    faults.bad_checksum = [last](Bytes& x) {
      char& c = reinterpret_cast<char&>(x[x.size() - (last ? 3 : 2)]);
      c = c == '0' ? '1' : '0';
    };
    faults.finish(rule, b);
    return b;
  }

  void send_frame(const SessionPtr& s, const std::string& text, bool last, const std::optional<FaultRule>& rule) {
    reply(s, build(text, last, rule), rule);
  }

  ServerConfig cfg_;
};

// ---------------------------------------------------------------------------------------------
// Client

struct ClientConfig : protocol::Options {
  std::uint32_t unit = 0;
};

struct Step : protocol::Request {
  std::string text;  // header and text: "RD00000002"
  std::string header;
  enum class Reads { Ok, Words, Text, Fins } reads = Reads::Ok;
  std::uint32_t count = 0;
  std::shared_ptr<fins::Request> fins;  // an FA command
};

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), unit_(digits4(cfg.unit).substr(2)) {}

 protected:
  void reset() override {
    cutter_.reset();
    collected_.clear();
    frames_ = 0;
  }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not a {0} request", "Host Link");
      return std::nullopt;
    }
    collected_.clear();
    frames_ = 0;
    std::string t = "@" + unit_ + step->text;
    if (step->fins) {
      // The short form: ICF 00 (a command, to the CPU on this line), DA2 00, SA2 00, SID.
      sid_ = static_cast<std::uint8_t>(next_sid_++);
      Bytes f{0x00, 0x00, 0x00, sid_};
      put_be16(f, step->fins->command);
      f.insert(f.end(), step->fins->params.begin(), step->fins->params.end());
      t += "0" + to_hex(f, "");
    }
    t += fcs(t) + "*\r";
    return Bytes(t.begin(), t.end());
  }

  void on_data(const Bytes& data) override {
    std::vector<Bytes> frames;
    std::string error;
    bool ok = true;
    if (channel_->is_datagram()) {
      ok = cutter_.check_datagram(data, error);
      if (ok) frames.push_back(data);
    } else {
      ok = cutter_.feed(data, frames, error);
    }
    for (auto& f : frames) on_frame(f);
    if (ok) return;
    if (!waiting()) {
      log(LogKind::Error, {}, error);
      return;
    }
    protocol::Result r;
    r.message = error;
    complete(std::move(r));
  }

 private:
  void on_frame(const Bytes& frame) {
    std::string text = line_text(frame);
    if (text.empty()) return;
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    response_.insert(response_.end(), frame.begin(), frame.end());
    const bool last = text.back() == '*';
    if (last) text.pop_back();
    protocol::Result r;
    if (text.size() < 2 || text.substr(text.size() - 2) != fcs(text.substr(0, text.size() - 2))) {
      r.message = tr("the FCS does not match the answer \"{0}\"", text);
      finish(std::move(r));
      return;
    }
    text.resize(text.size() - 2);
    if (frames_++ == 0) {
      r.message = first_frame(step, text, r);
      if (!r.message.empty() || r.status != protocol::Status::Ok) {
        finish(std::move(r));
        return;
      }
    } else {
      collected_ += text;
    }
    if (!last) {
      if (step.reads != Step::Reads::Words || frames_ > 400) {
        r.message = tr("an answer in frames to a command that does not take them");
        finish(std::move(r));
        return;
      }
      send_bytes(Bytes{'\r'});  // ask for the next frame
      return;
    }
    finish_ok(step);
  }

  // The first frame: "@", unit, header, end code, data. Sets r.status to Ok when the data follows.
  std::string first_frame(const Step& step, const std::string& text, protocol::Result& r) {
    if (text.size() < 5 || text[0] != '@') return tr("not a {0} answer", "Host Link");
    if (text.substr(1, 2) != unit_) return tr("the answer is from unit {0}, expected {1}", text.substr(1, 2), unit_);
    std::string header = text.substr(3, 2);
    if (header == "IC") return tr("the PLC does not know the command (IC)");
    if (header != step.header) return tr("the answer is for {0}, expected {1}", header, step.header);
    if (text.size() < 7) return tr("not a {0} answer", "Host Link");
    auto e = parse_hex4(text.substr(5, 2) + "00", 0);
    if (!e) return tr("not a {0} answer", "Host Link");
    if (*e >> 8) {
      r.status = protocol::Status::Exception;
      r.exc_code = *e >> 8;
      return error_text(r.exc_code);
    }
    collected_ = text.substr(7);
    r.status = protocol::Status::Ok;
    return {};
  }

  void finish_ok(const Step& step) {
    protocol::Result r;
    r.status = protocol::Status::Ok;
    switch (step.reads) {
      case Step::Reads::Ok:
        if (!collected_.empty()) {
          r.status = protocol::Status::Error;
          r.message = tr("unexpected data after the end code: \"{0}\"", collected_);
        }
        break;
      case Step::Reads::Text:
        r.message = collected_;
        break;
      case Step::Reads::Fins:
        read_fins(*step.fins, r);
        break;
      case Step::Reads::Words:
        if (collected_.size() != 4 * step.count) {
          r.status = protocol::Status::Error;
          r.message = tr("the answer has {0} characters of data, expected {1}", collected_.size(), 4 * step.count);
          break;
        }
        for (std::uint32_t i = 0; i < step.count; ++i) {
          auto w = parse_hex4(collected_, 4 * i);
          if (!w) {
            r.status = protocol::Status::Error;
            r.message = tr("\"{0}\" is not a hex word", collected_.substr(4 * i, 4));
            r.values.clear();
            break;
          }
          r.values.push_back(*w);
        }
        break;
    }
    finish(std::move(r));
  }

  // The FINS part of an FA answer.
  void read_fins(const fins::Request& req, protocol::Result& r) {
    auto bytes = parse_hex(collected_);
    std::string error;
    std::optional<fins::Frame> f;
    if (bytes && !bytes->empty()) f = fins::parse_frame(from_host_link(*bytes), error);
    else error = tr("\"{0}\" is not hex", collected_);
    r.status = protocol::Status::Error;
    if (!f) {
      r.message = error;
      return;
    }
    if (!(f->header.icf & fins::icf_response)) {
      r.message = tr("the frame is not a response (ICF {0})", static_cast<unsigned>(f->header.icf));
      return;
    }
    if (f->header.sid != sid_) {
      r.message = tr("SID {0} is not the one waited for ({1})", f->header.sid, sid_);
      return;
    }
    if (f->command != req.command) {
      r.message = tr("response command {0}, expected {1}", fins::command_name(f->command), fins::command_name(req.command));
      return;
    }
    if (f->rest.size() < 2) {
      r.message = tr("the response has no end code");
      return;
    }
    const std::uint16_t code = get_be16(f->rest, 0);
    if (fins::main_end_code(code) != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = fins::main_end_code(code);
      r.message = fins::end_code_text(code);
      return;
    }
    Bytes data(f->rest.begin() + 2, f->rest.end());
    if (!fins::read_values(req, data, r.values, error)) {
      r.message = error;
      r.values = nlohmann::json::array();
      return;
    }
    r.status = protocol::Status::Ok;
  }

  void finish(protocol::Result r) {
    r.response = std::move(response_);
    response_.clear();
    collected_.clear();
    frames_ = 0;
    complete(std::move(r));
  }

  static std::string error_text(std::uint32_t code) {
    switch (code) {
      case 0x01: return tr("end code 01: not executable in RUN mode");
      case 0x13: return tr("end code 13: FCS error");
      case 0x14: return tr("end code 14: format error");
      case 0x15: return tr("end code 15: entry number data error");
      case 0x18: return tr("end code 18: frame length error");
      default: return tr("end code {0}", hex2(code));
    }
  }

  std::string unit_;
  protocol::FrameCutter cutter_ = make_cutter();
  std::string collected_;  // the data of every frame so far
  Bytes response_;
  std::uint32_t frames_ = 0;
  std::uint8_t sid_ = 0;
  unsigned next_sid_ = 1;
};

// ---------------------------------------------------------------------------------------------
// The protocol

std::string upper(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

// "DM100", "CIO10", "HR5", "TC3"
std::optional<std::pair<std::size_t, std::uint32_t>> parse_word(const std::string& input) {
  std::string s = upper(input);
  for (std::size_t i = 0; i < std::size(kAreas); ++i) {
    std::string n = kAreas[i].name;
    if (s.rfind(n, 0) != 0 || s.size() == n.size()) continue;
    std::string num = s.substr(n.size());
    if (num.size() > 4 || num.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    return std::make_pair(i, static_cast<std::uint32_t>(std::stoul(num)));
  }
  return std::nullopt;
}

class OmronHostLinkProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "omron-hostlink"; }
  std::string title() const override { return "Omron Host Link"; }
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"serial", "tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"unit"}; }
  std::vector<std::string> server_keys() const override { return {"unit"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("unit", tr("Unit number"), 0, 31, "0")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("unit", tr("Unit number"), 0, 31, tr("any"))};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["unit"]) o->unit = static_cast<std::uint32_t>(integer_in(root["unit"], "unit", 0, 31));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap() && node["unit"]) o->unit = static_cast<std::uint32_t>(integer_in(node["unit"], "unit", 0, 31));
    return o;
  }

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "CIO") return tr("Channel I/O");
    if (n == "WR") return tr("Work area");
    if (n == "HR") return tr("Holding area");
    if (n == "AR") return tr("Auxiliary area");
    if (n == "DM") return tr("Data memory");
    if (n == "TIM") return tr("Timer");
    if (n == "CNT") return tr("Counter");
    if (n == "E0") return tr("Extended data memory bank 0");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "memory_read") return tr("Memory area read");
    if (n == "memory_write") return tr("Memory area write");
    if (n == "memory_fill") return tr("Memory area fill");
    if (n == "multiple_read") return tr("Multiple memory area read");
    if (n == "cpu_unit_data") return tr("CPU unit data read");
    if (n == "cpu_unit_status") return tr("CPU unit status read");
    if (n == "clock_read") return tr("Clock read");
    if (n == "RR") return tr("Read CIO");
    if (n == "RL") return tr("Read LR");
    if (n == "RH") return tr("Read HR");
    if (n == "RJ") return tr("Read AR");
    if (n == "RD") return tr("Read DM");
    if (n == "RC") return tr("Read timer/counter current values");
    if (n == "WR") return tr("Write CIO");
    if (n == "WL") return tr("Write LR");
    if (n == "WH") return tr("Write HR");
    if (n == "WJ") return tr("Write AR");
    if (n == "WD") return tr("Write DM");
    if (n == "WC") return tr("Write timer/counter current values");
    if (n == "TS") return tr("Test");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  // request: { read: DM100, count: 3 } | { write: DM100, values: [1, 2] } | { test: "ABC" }
  //        | { raw: "RD00000001" } | { fins: <a fins request> }
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: {0}", "read, write, test, raw, fins");
    check_keys(n, {"read", "write", "count", "value", "values", "test", "raw", "fins"});
    auto step = std::make_shared<Step>();
    if (n["fins"]) {
      if (n.size() != 1) fail(n, "fins is a request of its own: {0}", "{ fins: { read: DM100 } }");
      step->fins = fins::parse_request(n["fins"]);
      step->header = "FA";
      step->text = "FA";
      step->reads = Step::Reads::Fins;
      return step;
    }
    if (n["raw"]) {
      step->text = upper(text(n["raw"], "raw"));
      if (step->text.size() < 2) fail(n["raw"], "raw is the header and its text (\"RD00000001\")");
      step->header = step->text.substr(0, 2);
      step->reads = Step::Reads::Text;
      return step;
    }
    if (n["test"]) {
      step->text = "TS" + text(n["test"], "test");
      step->header = "TS";
      step->reads = Step::Reads::Text;
      return step;
    }
    const bool read = static_cast<bool>(n["read"]);
    const YAML::Node target = read ? n["read"] : n["write"];
    if (!target) fail(n, "request must be a map: {0}", "read, write, test, raw, fins");
    auto w = parse_word(text(target, read ? "read" : "write"));
    if (!w) fail(target, "\"{0}\" is not a C-mode word (DM100, CIO10, HR5, LR0, AR3, TC7)", target.Scalar());
    const Area& area = kAreas[w->first];
    if (read) {
      const std::uint32_t count = n["count"] ? static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, 9999)) : 1;
      if (w->second + count > area.size) fail(n, "{0} words from {1} go past the end", count, target.Scalar());
      step->header = area.read;
      step->text = step->header + digits4(w->second) + digits4(count);
      step->reads = Step::Reads::Words;
      step->count = count;
      return step;
    }
    const YAML::Node v = n["values"] ? n["values"] : n["value"];
    if (!v) fail(n, "write needs value or values");
    std::vector<std::uint16_t> values;
    if (v.IsSequence()) {
      for (const auto& x : v) values.push_back(word_value(x));
    } else {
      values.push_back(word_value(v));
    }
    if (values.empty() || values.size() > 9999) fail(v, "{0} must be {1}..{2}", "values", 1, 9999);
    if (w->second + values.size() > area.size) fail(n, "{0} words from {1} go past the end", values.size(), target.Scalar());
    step->header = area.write;
    step->text = step->header + digits4(w->second);
    for (auto x : values) step->text += hex4(x);
    return step;
  }

  // C-mode headers (RD, WD, ...) and FINS commands (memory_read, 0x0101, ...).
  std::optional<std::uint32_t> parse_function(const std::string& t) const override {
    if (auto h = header_code(upper(t))) return h;
    if (auto c = fins::parse_command(t)) return *c;
    return std::nullopt;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (const auto& h : kHeaders) out.push_back(h.name);
    for (auto c : fins::known_commands()) out.push_back(fins::command_name(c));
    return out;
  }
  std::string function_name(std::uint32_t code) const override {
    for (const auto& h : kHeaders) {
      if (h.code == code) return h.name;
    }
    if (code > 0xFF && code <= 0xFFFF) return fins::command_name(static_cast<std::uint16_t>(code));
    return std::to_string(code);
  }
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongUnit, FaultAction::WrongFunction,
                                        FaultAction::BadChecksum});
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<OmronHostLinkProtocol>(); }

}  // namespace sekimori::omron_hostlink
