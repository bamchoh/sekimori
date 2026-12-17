#include "protocol.hpp"

#include <cstdio>

#include "../byte_order.hpp"
#include "../i18n.hpp"
#include "../protocol/request_client.hpp"
#include "../protocol/server_base.hpp"
#include "../yaml_util.hpp"
#include "ascii.hpp"
#include "slmp.hpp"

namespace sekimori::slmp {

using namespace yaml_util;

namespace {

// Scenario keys: `frame` (3e / 4e), `code` (binary / ascii), `network` and `pc` (the request's route).
struct ClientConfig : protocol::Options {
  bool four_e = false;
  bool ascii = false;
  std::uint8_t network = 0;
  std::uint8_t pc = 0xFF;
};

struct Step : protocol::Request {
  Bytes body;  // command, subcommand, data
  // What the response holds, to read its values.
  enum class Reads { Nothing, Words, Bits, Random } reads = Reads::Nothing;
  std::uint32_t count = 0;   // words or bits; random: words
  std::uint32_t dwords = 0;  // random
};

// SLMP frames say their length, in binary or ASCII code; a byte that cannot start one drops the
// buffer.
protocol::FrameCutter make_cutter(bool response) {
  return protocol::FrameCutter([response](const Bytes& b) {
    long n = ascii::starts_frame(b) ? ascii::frame_length(b, response) : frame_length(b, response);
    if (n < 0) return protocol::Measured::bad(tr("not an SLMP frame; {0} bytes discarded", b.size()));
    return protocol::Measured::frame(static_cast<std::size_t>(n));
  });
}

// ---------------------------------------------------------------------------------------------
// Server

struct SessionState {
  protocol::FrameCutter cutter = make_cutter(false);
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  using ServerBase::ServerBase;

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    for (auto& f : frames(s, s->cutter, data)) on_frame(s, f);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& bytes) {
    std::string error;
    // Binary or ASCII code, whichever the request is in; the answer is in the same.
    const bool text = ascii::starts_frame(bytes);
    auto req = text ? ascii::parse_frame(bytes, false, error) : parse_frame(bytes, false, error);
    if (!req) {
      this->error(s, tr("{0}, no response", error));
      return;
    }
    Bytes text_body;
    Bytes data;
    std::uint16_t code = 0;
    if (text) {
      text_body = req->body;
      auto bin = ascii::request_from_text(text_body, code);
      if (bin) req->body = *bin;
      else req->body.clear();
    }
    if (code == 0) code = process(memory(), req->body, data);
    Frame r;
    r.four_e = req->four_e;
    r.serial = req->serial;
    r.route = req->route;
    r.end_code = code;
    auto rule = select_fault(s, fault_request(req->body, req->route.pc));
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) { r.end_code = static_cast<std::uint16_t>(c); };
    faults.wrong_transaction_id = [&] { r.serial = static_cast<std::uint16_t>(r.serial + 1); };
    faults.wrong_unit = [&] { r.route.pc = static_cast<std::uint8_t>(r.route.pc + 1); };
    faults.bad_checksum = [&](Bytes& out) {
      // The length: one too small.
      if (text) {
        std::size_t at = r.four_e ? 22 : 14;
        char buf[8];
        std::snprintf(buf, sizeof buf, "%04X", static_cast<unsigned>((r.body.size() + 4 - 1) & 0xFFFF));
        for (int i = 0; i < 4; ++i) out[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(buf[i]);
        return;
      }
      std::size_t at = r.four_e ? 11 : 7;
      std::uint16_t len = static_cast<std::uint16_t>(get_le16(out, at) - 1);
      out[at] = static_cast<std::uint8_t>(len);
      out[at + 1] = static_cast<std::uint8_t>(len >> 8);
    };
    faults.edit(rule);
    if (text) {
      r.body = r.end_code != 0 ? ascii::error_info_text(r.route, text_body) : ascii::response_to_text(req->body, data);
      Bytes out = ascii::build_response(r);
      faults.finish(rule, out);
      reply(s, std::move(out), rule);
      return;
    }
    if (r.end_code != 0) {
      // An error answer carries the request's route and command.
      Bytes info{r.route.network, r.route.pc};
      put_le16(info, r.route.io);
      info.push_back(r.route.station);
      info.insert(info.end(), req->body.begin(), req->body.begin() + static_cast<long>(std::min<std::size_t>(4, req->body.size())));
      r.body = info;
    } else {
      r.body = std::move(data);
    }
    Bytes out = build_response(r);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);
  }
};

// ---------------------------------------------------------------------------------------------
// Client

class Client : public protocol::RequestClient {
 public:
  Client(asio::io_context& io, transport::ChannelPtr ch, int timeout_ms, ClientConfig cfg)
      : RequestClient(io, std::move(ch), timeout_ms), cfg_(cfg) {}

 protected:
  void reset() override { cutter_.reset(); }

  std::optional<Bytes> encode(Pending& p, std::string& error) override {
    const auto* step = dynamic_cast<const Step*>(p.request.get());
    if (!step) {
      error = tr("not an SLMP request");
      return std::nullopt;
    }
    Frame f;
    f.four_e = cfg_.four_e;
    f.serial = serial_ = next_serial_++;
    f.route.network = cfg_.network;
    f.route.pc = cfg_.pc;
    f.timer = static_cast<std::uint16_t>(std::clamp(timeout_ms_ / 250, 1, 0xFFFF));
    if (cfg_.ascii) {
      auto text = ascii::request_to_text(step->body, error);
      if (!text) return std::nullopt;
      f.body = *text;
      return ascii::build_request(f);
    }
    f.body = step->body;
    return build_request(f);
  }

  void on_data(const Bytes& data) override {
    if (channel_->is_datagram()) {
      on_frame(data);
      return;
    }
    std::vector<Bytes> frames;
    std::string error;
    bool ok = cutter_.feed(data, frames, error);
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
  void on_frame(const Bytes& bytes) {
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;
    r.response = bytes;
    std::string error;
    auto f = cfg_.ascii ? ascii::parse_frame(bytes, true, error) : parse_frame(bytes, true, error);
    if (!f) {
      r.message = error;
      complete(std::move(r));
      return;
    }
    if (f->four_e != cfg_.four_e) {
      r.message = tr("a {0} response to a {1} request", f->four_e ? "4E" : "3E", cfg_.four_e ? "4E" : "3E");
      complete(std::move(r));
      return;
    }
    if (f->four_e && f->serial != serial_) {
      log(LogKind::Info, {}, tr("serial number {0} is not the one waited for ({1}); discarded", f->serial, serial_));
      return;
    }
    if (f->route.network != cfg_.network || f->route.pc != cfg_.pc) {
      r.message = tr("the response is for network {0} PC {1}, expected {2} PC {3}", f->route.network, f->route.pc, cfg_.network, cfg_.pc);
      complete(std::move(r));
      return;
    }
    if (f->end_code != 0) {
      r.status = protocol::Status::Exception;
      r.exc_code = f->end_code;
      r.message = end_code_text(f->end_code);
      complete(std::move(r));
      return;
    }
    if (cfg_.ascii) {
      auto bin = ascii::response_from_text(step.body, f->body, error);
      if (!bin) {
        r.message = error;
        complete(std::move(r));
        return;
      }
      f->body = *bin;
    }
    const Bytes& d = f->body;
    std::size_t need = 0;
    switch (step.reads) {
      case Step::Reads::Words: need = step.count * 2; break;
      case Step::Reads::Bits: need = (step.count + 1) / 2; break;
      case Step::Reads::Random: need = step.count * 2 + step.dwords * 4; break;
      case Step::Reads::Nothing: need = d.size(); break;
    }
    if (d.size() != need) {
      r.message = tr("the response has {0} data bytes, expected {1}", d.size(), need);
      complete(std::move(r));
      return;
    }
    auto w = [&](std::size_t at) { return static_cast<std::uint32_t>(get_le16(d, at)); };
    switch (step.reads) {
      case Step::Reads::Words:
        for (std::size_t i = 0; i < step.count; ++i) r.values.push_back(w(2 * i));
        break;
      case Step::Reads::Bits:
        for (std::size_t i = 0; i < step.count; ++i) r.values.push_back((i % 2 == 0 ? d[i / 2] >> 4 : d[i / 2]) & 1);
        break;
      case Step::Reads::Random:
        for (std::size_t i = 0; i < step.count; ++i) r.values.push_back(w(2 * i));
        for (std::size_t i = 0; i < step.dwords; ++i) {
          std::size_t at = step.count * 2 + i * 4;
          r.values.push_back(get_le32(d, at));
        }
        break;
      case Step::Reads::Nothing:
        break;
    }
    r.status = protocol::Status::Ok;
    complete(std::move(r));
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_ = make_cutter(true);
  std::uint16_t serial_ = 0;
  std::uint16_t next_serial_ = 1;
};

// ---------------------------------------------------------------------------------------------
// YAML

Address address_of(const YAML::Node& n, const std::string& what) {
  auto a = parse_address(text(n, what));
  if (!a) fail(n, "\"{0}\" is not an SLMP device (D100, M0, X1F, W10, ZR0, ...)", n.Scalar());
  return *a;
}

std::vector<std::int64_t> value_list(const YAML::Node& node, long long lo, long long hi) {
  std::vector<std::int64_t> out;
  auto one = [&](const YAML::Node& v) {
    auto j = number_value(v);
    if (!j.is_number_integer() || j.get<long long>() < lo || j.get<long long>() > hi) fail(v, "{0} must be {1}..{2}", "value", lo, hi);
    out.push_back(j.get<long long>());
  };
  if (node.IsSequence()) {
    for (const auto& v : node) one(v);
  } else {
    one(node);
  }
  return out;
}

void command_head(Bytes& b, std::uint16_t command, std::uint16_t sub) {
  put_le16(b, command);
  put_le16(b, sub);
}

class SlmpProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "slmp"; }
  std::string title() const override { return "SLMP"; }
  std::uint16_t default_port() const override { return 5007; }
  std::vector<std::string> transports() const override { return {"tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"frame", "code", "network", "pc"}; }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["frame"]) {
      std::string f = text(root["frame"], "frame");
      if (f != "3e" && f != "4e" && f != "3E" && f != "4E") fail(root["frame"], "frame must be 3e or 4e");
      o->four_e = f == "4e" || f == "4E";
    }
    if (root["code"]) {
      std::string c = text(root["code"], "code");
      if (c != "binary" && c != "ascii") fail(root["code"], "code must be binary or ascii");
      o->ascii = c == "ascii";
    }
    if (root["network"]) o->network = static_cast<std::uint8_t>(integer_in(root["network"], "network", 0, 255));
    if (root["pc"]) o->pc = static_cast<std::uint8_t>(integer_in(root["pc"], "pc", 0, 255));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node&) const override { return std::make_shared<protocol::Options>(); }

  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: read, write, read_random, write_random, command or raw");
    check_keys(n, {"read", "write", "read_random", "dwords", "write_random", "command", "count", "value", "values", "units", "data", "raw"});
    auto step = std::make_shared<Step>();
    Bytes& b = step->body;
    auto units_words = [&](const Address& a) {
      bool bit_dev = devices()[a.device].bit;
      if (!n["units"]) return !bit_dev;
      std::string u = text(n["units"], "units");
      if (u != "word" && u != "bit") fail(n["units"], "units must be word or bit");
      if (u == "bit" && !bit_dev) fail(n["units"], "{0} is a word device: use units: word", format_address(a));
      return u == "word";
    };
    if (n["raw"]) {
      auto bytes = parse_hex(text(n["raw"], "raw"));
      if (!bytes || bytes->size() < 4) fail(n["raw"], "raw must be hex bytes: command, subcommand and data as sent (\"01 04 00 00 64 00 00 A8 01 00\")");
      b = *bytes;
      return step;
    }
    if (n["read"]) {
      Address a = address_of(n["read"], "read");
      bool words = units_words(a);
      std::uint32_t count = n["count"] ? static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, words ? max_words : max_bits)) : 1;
      command_head(b, cmd::batch_read, words ? 0x0000 : 0x0001);
      Bytes dev = encode_device(a);
      b.insert(b.end(), dev.begin(), dev.end());
      put_le16(b, count);
      step->reads = words ? Step::Reads::Words : Step::Reads::Bits;
      step->count = count;
    } else if (n["write"]) {
      Address a = address_of(n["write"], "write");
      bool words = units_words(a);
      if (!n["value"] && !n["values"]) fail(n, "write needs value or values");
      auto values = value_list(n["values"] ? n["values"] : n["value"], words ? -32768 : 0, words ? 65535 : 1);
      if (values.size() > (words ? max_words : max_bits)) fail(n, "{0} must be {1}..{2}", "values", 1, words ? max_words : max_bits);
      command_head(b, cmd::batch_write, words ? 0x0000 : 0x0001);
      Bytes dev = encode_device(a);
      b.insert(b.end(), dev.begin(), dev.end());
      put_le16(b, static_cast<std::uint32_t>(values.size()));
      if (words) {
        for (auto v : values) put_le16(b, static_cast<std::uint32_t>(v));
      } else {
        for (std::size_t i = 0; i < values.size(); i += 2) {
          std::uint8_t byte = static_cast<std::uint8_t>(values[i] << 4);
          if (i + 1 < values.size()) byte |= static_cast<std::uint8_t>(values[i + 1]);
          b.push_back(byte);
        }
      }
    } else if (n["read_random"] || n["dwords"]) {
      std::vector<Address> words, dwords;
      auto list = [&](const char* key, std::vector<Address>& out) {
        if (!n[key]) return;
        if (!n[key].IsSequence()) fail(n[key], "{0} must be a list of devices ([D0, M16])", key);
        for (const auto& item : n[key]) out.push_back(address_of(item, key));
      };
      list("read_random", words);
      list("dwords", dwords);
      if (words.size() + dwords.size() == 0 || words.size() + dwords.size() > 192) fail(n, "{0} must be {1}..{2}", "devices", 1, 192);
      command_head(b, cmd::random_read, 0x0000);
      b.push_back(static_cast<std::uint8_t>(words.size()));
      b.push_back(static_cast<std::uint8_t>(dwords.size()));
      for (auto* l : {&words, &dwords}) {
        for (const auto& a : *l) {
          Bytes dev = encode_device(a);
          b.insert(b.end(), dev.begin(), dev.end());
        }
      }
      step->reads = Step::Reads::Random;
      step->count = static_cast<std::uint32_t>(words.size());
      step->dwords = static_cast<std::uint32_t>(dwords.size());
    } else if (n["write_random"]) {
      const auto& map = n["write_random"];
      if (!map.IsMap() || map.size() == 0) fail(map, "write_random must be a map of devices and values ({ D0: 1, D5: 2 })");
      std::vector<std::pair<Address, std::int64_t>> items;
      bool all_bits = true, any_bits = false;
      for (const auto& kv : map) {
        Address a = address_of(kv.first, "write_random");
        bool bit = devices()[a.device].bit;
        all_bits = all_bits && bit;
        any_bits = any_bits || bit;
        items.push_back({a, value_list(kv.second, bit ? 0 : -32768, bit ? 1 : 65535).at(0)});
      }
      if (any_bits && !all_bits) fail(map, "write_random takes bit devices only or word devices only");
      command_head(b, cmd::random_write, all_bits ? 0x0001 : 0x0000);
      b.push_back(static_cast<std::uint8_t>(items.size()));
      if (!all_bits) b.push_back(0);  // no double words
      for (const auto& [a, v] : items) {
        Bytes dev = encode_device(a);
        b.insert(b.end(), dev.begin(), dev.end());
        if (all_bits) b.push_back(static_cast<std::uint8_t>(v));
        else put_le16(b, static_cast<std::uint32_t>(v));
      }
    } else if (n["command"]) {
      auto c = parse_command(text(n["command"], "command"));
      if (!c || (*c != cmd::read_type_name && *c != cmd::loopback)) {
        fail(n["command"], "command is read_type_name or loopback (use read, write, read_random, write_random or raw for others)");
      }
      command_head(b, *c, 0x0000);
      if (*c == cmd::loopback) {
        std::string data = n["data"] ? text(n["data"], "data") : "ABCDE";
        if (data.empty() || data.size() > 960) fail(n, "{0} must be {1}..{2}", "data", 1, 960);
        put_le16(b, static_cast<std::uint32_t>(data.size()));
        b.insert(b.end(), data.begin(), data.end());
      }
    } else {
      fail(n, "request needs read, write, read_random, write_random, command or raw");
    }
    return step;
  }

  std::optional<std::uint32_t> parse_function(const std::string& text) const override {
    auto c = parse_command(text);
    if (!c) return std::nullopt;
    return *c;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (auto c : known_commands()) out.push_back(command_name(c));
    return out;
  }
  std::string function_name(std::uint32_t code) const override {
    return code <= 0xFFFF ? command_name(static_cast<std::uint16_t>(code)) : std::to_string(code);
  }
  // A normal response has no command code: wrong_function does not apply.
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongTransactionId, FaultAction::WrongUnit,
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<SlmpProtocol>(); }

}  // namespace sekimori::slmp
