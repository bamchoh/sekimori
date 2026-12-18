// Example ASCII protocol: server, client and YAML, built on the protocol SDK
// (protocol/server_base.hpp, protocol/frame_cutter.hpp, protocol/request_client.hpp, hex_text.hpp,
// checksum.hpp). docs/adding-a-protocol.md explains each part. Search for "TODO" for what to change.
#include "protocol.hpp"

#include "checksum.hpp"
#include "hex_text.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::example_ascii {

using namespace yaml_util;

namespace {

// TODO: the protocol's numbers.
constexpr std::uint16_t kDefaultPort = 20001;  // when it runs over TCP or UDP
constexpr std::size_t kMaxFrame = 1024;        // longer without CR: not this protocol
constexpr std::uint32_t kMaxCount = 64;
constexpr std::uint32_t kWords = 65536;

namespace cmd {
constexpr const char* read = "RD";
constexpr const char* write = "WR";
}  // namespace cmd
// Fault rules' `function:` numbers for the commands.
constexpr std::uint32_t kRead = 0, kWrite = 1;

namespace status {
constexpr std::uint8_t ok = 0x00;
constexpr std::uint8_t bad_command = 0x01;
constexpr std::uint8_t bad_address = 0x02;
constexpr std::uint8_t bad_format = 0x03;
constexpr std::uint8_t bad_fcs = 0x04;
}  // namespace status

// TODO: the server's values. A register protocol has fixed areas; a tag protocol declares them
// in the server file (see src/core/enip).
std::vector<protocol::AreaInfo> memory_areas() { return {{"words", protocol::ValueType::UInt, kWords}}; }

// ---------------------------------------------------------------------------------------------
// Frames

// A frame is '@' ... CR. Bytes before '@' are cut off as a frame of their own (and discarded);
// an '@' before the CR starts a new frame (the one before was cut short).
protocol::FrameCutter make_cutter() { return protocol::FrameCutter(protocol::Delimited("\r", kMaxFrame).starts("@").restart()); }

struct Message {
  std::uint8_t station = 0;
  std::string command;  // "RD", "WR"
  std::string body;     // request: address, count, values; response: status, values (hex text)
};

// '@' station command body FCS '*' CR
Bytes build_message(const Message& m) {
  std::string text = "@" + hex_text(m.station, 2) + m.command + m.body;
  text += hex_text(xor8(text), 2) + "*\r";
  return Bytes(text.begin(), text.end());
}

// A whole frame, as the cutter cut it. Returns status::ok, bad_format or bad_fcs.
std::uint8_t parse_message(const Bytes& f, Message& m) {
  const std::size_t n = f.size();
  if (n < 9 || f[0] != '@' || f[n - 2] != '*' || f[n - 1] != '\r') return status::bad_format;
  auto fcs = get_hex(f, n - 4, 2);
  auto station = get_hex(f, 1, 2);
  if (!fcs || !station) return status::bad_format;
  m.station = static_cast<std::uint8_t>(*station);
  m.command.assign(f.begin() + 3, f.begin() + 5);
  m.body.assign(f.begin() + 5, f.begin() + static_cast<std::ptrdiff_t>(n - 4));
  return *fcs == xor8(f, 0, n - 4) ? status::ok : status::bad_fcs;
}

// ---------------------------------------------------------------------------------------------
// Options and requests (what the YAML says)

// Scenario key `station`: the station to ask.
struct ClientConfig : protocol::Options {
  std::uint8_t station = 0;
};

// Server key `station`: answer only this station (unset: any).
struct ServerConfig : protocol::Options {
  std::optional<std::uint8_t> station;
};

// A step's `request:`.
struct Step : protocol::Request {
  bool write = false;
  std::uint16_t address = 0;
  std::uint16_t count = 1;
  std::vector<std::uint16_t> values;  // write
};

// ---------------------------------------------------------------------------------------------
// Server

// Does what a request asks with the server's values. Returns the status; read values go to out.
std::uint8_t process(protocol::Memory& m, const Message& req, std::string& out) {
  if (req.command != cmd::read && req.command != cmd::write) return status::bad_command;
  auto address = get_hex(req.body, 0, 4), count = get_hex(req.body, 4, 2);
  if (!address || !count || *count == 0 || *count > kMaxCount) return status::bad_format;
  if (*address + *count > kWords) return status::bad_address;
  const bool write = req.command == cmd::write;
  if (req.body.size() != 6 + (write ? 4 * *count : 0)) return status::bad_format;
  std::vector<std::uint16_t> values;
  for (std::uint32_t i = 0; write && i < *count; ++i) {
    auto v = get_hex<std::uint16_t>(req.body, 6 + 4 * i, 4);
    if (!v) return status::bad_format;
    values.push_back(*v);
  }
  std::lock_guard lock(m.mutex());  // simulate: and the HTTP API change values from other threads
  for (std::uint32_t i = 0; i < *count; ++i) {
    if (write) m.set(0, *address + i, values[i]);
    else out += hex_text(static_cast<std::uint64_t>(m.get(0, *address + i)), 4);
  }
  return status::ok;
}

// What fault rules match against: the command, the station, and the values the request touches
// (so `area:` and `address:` in a rule work).
FaultRequest fault_request(const Message& req) {
  FaultRequest q;
  q.function = req.command == cmd::write ? kWrite : kRead;
  q.unit = req.station;
  auto address = get_hex(req.body, 0, 4), count = get_hex(req.body, 4, 2);
  if (address && count) {
    q.area = "words";
    q.address = *address;
    q.count = *count;
  }
  return q;
}

// Each attached channel (serial port, TCP connection, UDP peer) has its own frame buffer.
struct SessionState {
  protocol::FrameCutter cutter = make_cutter();
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) station_ = o->station;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    for (auto& frame : frames(s, s->cutter, data)) on_frame(s, frame);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& frame) {
    if (frame[0] != '@') {
      info(s, tr("{0} bytes that are not a {1} frame; discarded", frame.size(), "Example ASCII"));
      return;
    }
    Message req;
    std::uint8_t code = parse_message(frame, req);
    if (code == status::bad_format) {
      error(s, tr("a broken frame; no response"));
      return;
    }
    if (station_ && req.station != *station_) {
      info(s, tr("station {0} is not ours, no response", req.station));
      return;
    }
    std::string values;
    if (code == status::ok) code = process(memory(), req, values);

    Message res{req.station, req.command, {}};
    auto rule = select_fault(s, fault_request(req));
    // The protocol's own fault actions: where each one changes the response.
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      code = static_cast<std::uint8_t>(c);
      values.clear();
    };
    faults.wrong_unit = [&] { res.station = static_cast<std::uint8_t>(res.station + 1); };
    faults.wrong_function = [&] { res.command = res.command == cmd::read ? cmd::write : cmd::read; };
    faults.bad_checksum = [](Bytes& out) { out[out.size() - 3] ^= 0x01; };  // the FCS's last digit
    faults.edit(rule);
    res.body = hex_text(code, 2);
    if (code == status::ok) res.body += values;
    Bytes out = build_message(res);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);  // and the byte-level actions: delay, no_response, corrupt, ...
  }

  std::optional<std::uint8_t> station_;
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
      error = tr("not a {0} request", "Example ASCII");
      return std::nullopt;
    }
    Message m{cfg_.station, step->write ? cmd::write : cmd::read, {}};
    m.body = hex_text(step->address, 4) + hex_text(step->count, 2);
    for (auto v : step->values) m.body += hex_text(v, 4);
    return build_message(m);
  }

  // Cuts the bytes into frames (or ends the request with Error when they are not this protocol).
  void on_data(const Bytes& data) override {
    frames(cutter_, data, [&](const Bytes& f) { on_frame(f); });
  }

 private:
  void on_frame(const Bytes& frame) {
    if (frame[0] != '@') {
      log(LogKind::Info, {}, tr("{0} bytes that are not a {1} frame; discarded", frame.size(), "Example ASCII"));
      return;
    }
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    protocol::Result r;  // status Error unless set below
    r.response = frame;
    Message m;
    std::uint8_t parsed = parse_message(frame, m);
    auto code = get_hex(m.body, 0, 2);
    if (parsed == status::bad_fcs) {
      r.message = tr("the FCS does not match");
    } else if (parsed != status::ok || !code) {
      r.message = tr("a broken frame");
    } else if (m.station != cfg_.station || m.command != (step.write ? cmd::write : cmd::read)) {
      r.message = tr("the response does not match the request (station {0}, command {1})", m.station, m.command);
    } else if (*code != status::ok) {
      r.status = protocol::Status::Exception;
      r.exc_code = *code;
      r.message = tr("status {0}", hex_text(*code, 2));
    } else {
      std::size_t need = 2 + (step.write ? 0u : 4u * step.count);
      if (m.body.size() != need) {
        r.message = tr("the response has {0} data characters, expected {1}", m.body.size() - 2, need - 2);
      } else {
        for (std::size_t i = 2; i < need; i += 4) r.values.push_back(*get_hex(m.body, i, 4));
        r.status = protocol::Status::Ok;
      }
    }
    complete(std::move(r));
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_ = make_cutter();
};

// ---------------------------------------------------------------------------------------------
// The protocol

class ExampleAsciiProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "example-ascii"; }  // the YAML name
  std::string title() const override { return "Example ASCII"; }  // for people
  std::uint16_t default_port() const override { return kDefaultPort; }
  // Serial first: the usual channel. TCP and UDP for serial-to-Ethernet converters.
  std::vector<std::string> transports() const override { return {"serial", "tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"station"}; }
  std::vector<std::string> server_keys() const override { return {"station"}; }
  // The form shows these keys as fields.
  std::vector<protocol::KeyField> client_fields() const override {
    return {protocol::number_field("station", tr("Station"), 0, 255, "0")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {protocol::number_field("station", tr("Station"), 0, 255, tr("any"))};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["station"]) o->station = static_cast<std::uint8_t>(integer_in(root["station"], "station", 0, 255));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap() && node["station"]) o->station = static_cast<std::uint8_t>(integer_in(node["station"], "station", 0, 255));
    return o;
  }

  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  // request: { read: 10, count: 2 } | { write: 10, values: [1, 2] } (write also takes value: 1)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: {0}", "read, write");
    check_keys(n, {"read", "write", "count", "value", "values"});
    auto step = std::make_shared<Step>();
    if (n["read"]) {
      step->address = static_cast<std::uint16_t>(integer_in(n["read"], "read", 0, 65535));
      if (n["count"]) step->count = static_cast<std::uint16_t>(integer_in(n["count"], "count", 1, kMaxCount));
    } else if (n["write"]) {
      step->write = true;
      step->address = static_cast<std::uint16_t>(integer_in(n["write"], "write", 0, 65535));
      const YAML::Node v = n["values"] ? n["values"] : n["value"];
      if (!v) fail(n, "write needs value or values");
      if (v.IsSequence()) {
        for (const auto& x : v) step->values.push_back(word_value(x));
      } else {
        step->values.push_back(word_value(v));
      }
      if (step->values.empty() || step->values.size() > kMaxCount) fail(v, "{0} must be {1}..{2}", "values", 1, kMaxCount);
      step->count = static_cast<std::uint16_t>(step->values.size());
    } else {
      fail(n, "request must be a map: {0}", "read, write");
    }
    return step;
  }

  // Fault rules' `function:`.
  std::optional<std::uint32_t> parse_function(const std::string& text) const override {
    if (text == "read") return kRead;
    if (text == "write") return kWrite;
    return std::nullopt;
  }
  std::vector<std::string> function_names() const override { return {"read", "write"}; }
  std::string function_name(std::uint32_t code) const override {
    return code == kRead ? "read" : code == kWrite ? "write" : std::to_string(code);
  }
  // The fault actions the server does itself (ResponseFaults above); the byte-level ones are common.
  // No wrong_transaction_id: the frames have no id.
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<ExampleAsciiProtocol>(); }

}  // namespace sekimori::example_ascii
