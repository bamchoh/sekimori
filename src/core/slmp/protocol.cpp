#include "protocol.hpp"

#include <cstdio>

#include "../byte_order.hpp"
#include "../i18n.hpp"
#include "../protocol/request_client.hpp"
#include "../protocol/server_base.hpp"
#include "../yaml_util.hpp"
#include "ascii.hpp"
#include "request.hpp"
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

using Step = Request;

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
    if (!read_values(step, f->body, r.values, error)) {
      r.message = error;
      r.values = nlohmann::json::array();
      complete(std::move(r));
      return;
    }
    r.status = protocol::Status::Ok;
    complete(std::move(r));
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_ = make_cutter(true);
  std::uint16_t serial_ = 0;
  std::uint16_t next_serial_ = 1;
};

class SlmpProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "slmp"; }
  std::string title() const override { return "SLMP"; }
  std::uint16_t default_port() const override { return 5007; }
  std::vector<std::string> transports() const override { return {"tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"frame", "code", "network", "pc"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::choice_field("frame", tr("Frame"), {{"3e", "3E"}, {"4e", "4E"}}),
      protocol::choice_field("code", tr("Code"), {{"binary", "Binary"}, {"ascii", "ASCII"}}),
      protocol::number_field("network", tr("Network"), 0, 255, "0"),
      protocol::number_field("pc", tr("PC"), 0, 255, "255")};
  }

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

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "X") return tr("Input");
    if (n == "Y") return tr("Output");
    if (n == "M") return tr("Internal relay");
    if (n == "L") return tr("Latch relay");
    if (n == "F") return tr("Annunciator");
    if (n == "V") return tr("Edge relay");
    if (n == "B") return tr("Link relay");
    if (n == "SM") return tr("Special relay");
    if (n == "SB") return tr("Link special relay");
    if (n == "DX") return tr("Direct input");
    if (n == "DY") return tr("Direct output");
    if (n == "TS") return tr("Timer contact");
    if (n == "TC") return tr("Timer coil");
    if (n == "SS") return tr("Retentive timer contact");
    if (n == "SC") return tr("Retentive timer coil");
    if (n == "CS") return tr("Counter contact");
    if (n == "CC") return tr("Counter coil");
    if (n == "D") return tr("Data register");
    if (n == "W") return tr("Link register");
    if (n == "R") return tr("File register");
    if (n == "ZR") return tr("File register (serial numbers)");
    if (n == "SD") return tr("Special register");
    if (n == "SW") return tr("Link special register");
    if (n == "TN") return tr("Timer current value");
    if (n == "SN") return tr("Retentive timer current value");
    if (n == "CN") return tr("Counter current value");
    if (n == "Z") return tr("Index register");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "batch_read") return tr("Batch read");
    if (n == "batch_write") return tr("Batch write");
    if (n == "random_read") return tr("Random read");
    if (n == "random_write") return tr("Random write");
    if (n == "read_type_name") return tr("Read the model name");
    if (n == "loopback") return tr("Loopback test");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    return slmp::parse_request(n);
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
