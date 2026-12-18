// Example protocol: server, client and YAML, built on the protocol SDK
// (protocol/server_base.hpp, protocol/frame_cutter.hpp, protocol/request_client.hpp, byte_order.hpp).
// docs/adding-a-protocol.md explains each part. Search for "TODO" for what to change.
#include "protocol.hpp"

#include "byte_order.hpp"
#include "i18n.hpp"
#include "protocol/request_client.hpp"
#include "protocol/server_base.hpp"
#include "yaml_util.hpp"

namespace sekimori::example {

using namespace yaml_util;

namespace {

// TODO: the protocol's numbers.
constexpr std::uint16_t kDefaultPort = 20000;
constexpr std::size_t kHeader = 4;  // id and length: the part before what length counts
constexpr std::uint32_t kMaxCount = 125;
constexpr std::uint32_t kWords = 65536;

namespace fn {
constexpr std::uint8_t read = 0x01;
constexpr std::uint8_t write = 0x02;
}  // namespace fn

namespace status {
constexpr std::uint8_t ok = 0;
constexpr std::uint8_t bad_function = 1;
constexpr std::uint8_t bad_address = 2;
constexpr std::uint8_t bad_length = 3;
}  // namespace status

// TODO: the server's values. A register protocol has fixed areas; a tag protocol declares them
// in the server file (see src/core/enip).
std::vector<protocol::AreaInfo> memory_areas() { return {{"words", protocol::ValueType::UInt, kWords}}; }

// ---------------------------------------------------------------------------------------------
// Frames

// The first frame in a buffer: its length field says how long it is.
protocol::FrameCutter make_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    if (b.size() < kHeader) return protocol::Measured::need_more();
    std::size_t length = get_be16(b, 2);
    if (length < 2 || length > 2 + 4 + 2 * kMaxCount) {
      return protocol::Measured::bad(tr("length {0} is out of range; {1} bytes discarded", length, b.size()));
    }
    return protocol::Measured::frame(kHeader + length);
  });
}

struct Message {
  std::uint16_t id = 0;
  std::uint8_t unit = 0;
  std::uint8_t function = 0;
  Bytes body;  // request: address, count, values; response: status, values
};

// A whole frame, as the cutter cut it.
Message parse_message(const Bytes& f) {
  Message m;
  m.id = get_be16(f, 0);
  m.unit = f[4];
  m.function = f[5];
  m.body.assign(f.begin() + 6, f.end());
  return m;
}

Bytes build_message(const Message& m) {
  Bytes out;
  put_be16(out, m.id);
  put_be16(out, 2 + m.body.size());
  out.push_back(m.unit);
  out.push_back(m.function);
  out.insert(out.end(), m.body.begin(), m.body.end());
  return out;
}

// ---------------------------------------------------------------------------------------------
// Options and requests (what the YAML says)

// Scenario key `unit`: the unit to ask.
struct ClientConfig : protocol::Options {
  std::uint8_t unit = 1;
};

// Server key `unit`: answer only this unit (unset: any).
struct ServerConfig : protocol::Options {
  std::optional<std::uint8_t> unit;
};

// A step's `request:`.
struct Step : protocol::Request {
  std::uint8_t function = fn::read;
  std::uint16_t address = 0;
  std::uint16_t count = 1;
  std::vector<std::uint16_t> values;  // write
};

// ---------------------------------------------------------------------------------------------
// Server

// Does what a request asks with the server's values. Returns the status; read values go to out.
std::uint8_t process(protocol::Memory& m, const Message& req, Bytes& out) {
  if (req.body.size() < 4) return status::bad_length;
  std::uint32_t address = get_be16(req.body, 0), count = get_be16(req.body, 2);
  if (count == 0 || count > kMaxCount) return status::bad_length;
  if (address + count > kWords) return status::bad_address;
  std::lock_guard lock(m.mutex());  // simulate: and the HTTP API change values from other threads
  switch (req.function) {
    case fn::read:
      if (req.body.size() != 4) return status::bad_length;
      for (std::uint32_t i = 0; i < count; ++i) put_be16(out, static_cast<std::uint64_t>(m.get(0, address + i)));
      return status::ok;
    case fn::write:
      if (req.body.size() != 4 + 2 * count) return status::bad_length;
      for (std::uint32_t i = 0; i < count; ++i) m.set(0, address + i, get_be16(req.body, 4 + 2 * i));
      return status::ok;
    default:
      return status::bad_function;
  }
}

// What fault rules match against: the function, the unit, and the values the request touches
// (so `area:` and `address:` in a rule work).
FaultRequest fault_request(const Message& req) {
  FaultRequest q;
  q.function = req.function;
  q.unit = req.unit;
  if ((req.function == fn::read || req.function == fn::write) && req.body.size() >= 4) {
    q.area = "words";
    q.address = get_be16(req.body, 0);
    q.count = get_be16(req.body, 2);
  }
  return q;
}

// Each attached channel (TCP connection, UDP peer, serial port) has its own frame buffer.
struct SessionState {
  protocol::FrameCutter cutter = make_cutter();
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  Server(asio::io_context& io, protocol::ServerSettings s) : ServerBase(io, std::move(s)) {
    if (const auto* o = options<ServerConfig>()) unit_ = o->unit;
  }

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    for (auto& frame : frames(s, s->cutter, data)) on_frame(s, frame);
  }

 private:
  void on_frame(const SessionPtr& s, const Bytes& frame) {
    Message req = parse_message(frame);
    if (unit_ && req.unit != *unit_) {
      info(s, tr("unit {0} is not ours, no response", req.unit));
      return;
    }
    Bytes values;
    std::uint8_t code = process(memory(), req, values);

    Message res{req.id, req.unit, req.function, {}};
    auto rule = select_fault(s, fault_request(req));
    // The protocol's own fault actions: where each one changes the response.
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t c) {
      code = static_cast<std::uint8_t>(c);
      values.clear();
    };
    faults.wrong_transaction_id = [&] { res.id = static_cast<std::uint16_t>(res.id + 1); };
    faults.wrong_unit = [&] { res.unit = static_cast<std::uint8_t>(res.unit + 1); };
    faults.wrong_function = [&] { res.function = static_cast<std::uint8_t>(res.function + 1); };
    faults.bad_checksum = [](Bytes& out) { out[3] = static_cast<std::uint8_t>(out[3] + 1); };  // length one too long
    faults.edit(rule);
    res.body.push_back(code);
    if (code == status::ok) res.body.insert(res.body.end(), values.begin(), values.end());
    Bytes out = build_message(res);
    faults.finish(rule, out);
    reply(s, std::move(out), rule);  // and the byte-level actions: delay, no_response, corrupt, ...
  }

  std::optional<std::uint8_t> unit_;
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
      error = tr("not a {0} request", "Example");
      return std::nullopt;
    }
    Message m{id_ = next_id_++, cfg_.unit, step->function, {}};
    put_be16(m.body, step->address);
    put_be16(m.body, step->count);
    for (auto v : step->values) put_be16(m.body, v);
    return build_message(m);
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
    if (!waiting()) {
      log(LogKind::Info, {}, tr("no request is waiting; discarded"));
      return;
    }
    const auto& step = dynamic_cast<const Step&>(*current().request);
    Message m = parse_message(frame);
    if (m.id != id_) {
      log(LogKind::Info, {}, tr("id {0} is not the one waited for ({1}); discarded", m.id, id_));
      return;
    }
    protocol::Result r;  // status Error unless set below
    r.response = frame;
    if (m.unit != cfg_.unit || m.function != step.function || m.body.empty()) {
      r.message = tr("the response does not match the request (unit {0}, function {1})", m.unit, m.function);
    } else if (m.body[0] != status::ok) {
      r.status = protocol::Status::Exception;
      r.exc_code = m.body[0];
      r.message = tr("status {0}", m.body[0]);
    } else {
      std::size_t need = 1 + (step.function == fn::read ? 2u * step.count : 0u);
      if (m.body.size() != need) {
        r.message = tr("the response has {0} data bytes, expected {1}", m.body.size() - 1, need - 1);
      } else {
        for (std::size_t i = 1; i < need; i += 2) r.values.push_back(get_be16(m.body, i));
        r.status = protocol::Status::Ok;
      }
    }
    complete(std::move(r));
  }

  ClientConfig cfg_;
  protocol::FrameCutter cutter_ = make_cutter();
  std::uint16_t id_ = 0;
  std::uint16_t next_id_ = 1;
};

// ---------------------------------------------------------------------------------------------
// The protocol

class ExampleProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "example"; }  // the YAML name
  std::string title() const override { return "Example"; }  // for people
  std::uint16_t default_port() const override { return kDefaultPort; }
  std::vector<std::string> transports() const override { return {"tcp", "udp"}; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"unit"}; }
  std::vector<std::string> server_keys() const override { return {"unit"}; }
  // The form shows these keys as fields.
  std::vector<protocol::KeyField> client_fields() const override {
    return {protocol::number_field("unit", tr("Unit id"), 0, 255, "1")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {protocol::number_field("unit", tr("Unit id"), 0, 255, tr("any"))};
  }

  protocol::OptionsPtr parse_client_options(const YAML::Node& root) const override {
    auto o = std::make_shared<ClientConfig>();
    if (root["unit"]) o->unit = static_cast<std::uint8_t>(integer_in(root["unit"], "unit", 0, 255));
    return o;
  }
  protocol::OptionsPtr parse_server_options(const YAML::Node& node) const override {
    auto o = std::make_shared<ServerConfig>();
    if (node && node.IsMap() && node["unit"]) o->unit = static_cast<std::uint8_t>(integer_in(node["unit"], "unit", 0, 255));
    return o;
  }

  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  // request: { read: 10, count: 2 } | { write: 10, values: [1, 2] } (write also takes value: 1)
  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map: {0}", "read, write");
    check_keys(n, {"read", "write", "count", "value", "values"});
    auto step = std::make_shared<Step>();
    if (n["read"]) {
      step->function = fn::read;
      step->address = static_cast<std::uint16_t>(integer_in(n["read"], "read", 0, 65535));
      if (n["count"]) step->count = static_cast<std::uint16_t>(integer_in(n["count"], "count", 1, kMaxCount));
    } else if (n["write"]) {
      step->function = fn::write;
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
    if (text == "read") return fn::read;
    if (text == "write") return fn::write;
    return std::nullopt;
  }
  std::vector<std::string> function_names() const override { return {"read", "write"}; }
  std::string function_name(std::uint32_t code) const override {
    return code == fn::read ? "read" : code == fn::write ? "write" : std::to_string(code);
  }
  // The fault actions the server does itself (ResponseFaults above); the byte-level ones are common.
  bool supports(FaultAction a) const override {
    return protocol::supports_fault(a, {FaultAction::Exception, FaultAction::WrongTransactionId, FaultAction::WrongUnit,
                                        FaultAction::WrongFunction, FaultAction::BadChecksum});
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

std::shared_ptr<const protocol::Protocol> make_protocol() { return std::make_shared<ExampleProtocol>(); }

}  // namespace sekimori::example
