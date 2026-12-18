#include "protocol.hpp"

#include "../i18n.hpp"
#include "../yaml_util.hpp"
#include "client.hpp"
#include "server.hpp"

namespace sekimori::modbus {

using namespace yaml_util;

namespace {

std::vector<std::uint16_t> word_list(const YAML::Node& node) {
  std::vector<std::uint16_t> out;
  auto one = [&](const YAML::Node& v) {
    auto j = number_value(v);
    if (!j.is_number_integer() || j.get<long long>() < -32768 || j.get<long long>() > 65535) {
      fail(v, "{0} must be {1}..{2}", "value", -32768, 65535);
    }
    out.push_back(static_cast<std::uint16_t>(j.get<long long>()));
  };
  if (node.IsSequence()) {
    for (const auto& v : node) one(v);
  } else {
    one(node);
  }
  return out;
}

protocol::Result to_result(Result r) {
  protocol::Result out;
  out.status = r.status;
  out.message = std::move(r.message);
  out.exc_code = r.exc_code;
  for (auto w : r.words) out.values.push_back(w);
  for (bool b : r.bits) out.values.push_back(b ? 1 : 0);
  out.request = std::move(r.request);
  out.response = std::move(r.response);
  out.elapsed_ms = r.elapsed_ms;
  return out;
}

class ClientAdapter : public protocol::Client {
 public:
  ClientAdapter(asio::io_context& io, std::shared_ptr<modbus::Client> client) : io_(io), client_(std::move(client)) {}
  ~ClientAdapter() override { client_->close(); }

  void request(const protocol::RequestPtr& request, std::function<void(protocol::Result)> done) override {
    const auto* step = dynamic_cast<const RequestStep*>(request.get());
    if (!step) {
      asio::post(io_, [done = std::move(done)] {
        protocol::Result r;
        r.message = tr("not a Modbus request");
        done(std::move(r));
      });
      return;
    }
    client_->request(step->request, [done = std::move(done)](Result r) { done(to_result(std::move(r))); });
  }
  void close() override { client_->close(); }
  void set_log(LogSink sink) override { client_->set_log(std::move(sink)); }

 private:
  asio::io_context& io_;
  std::shared_ptr<modbus::Client> client_;
};

class ModbusProtocol : public protocol::Protocol {
 public:
  explicit ModbusProtocol(Mode mode) : mode_(mode) {}

  std::string name() const override { return mode_name(mode_); }
  std::string title() const override {
    switch (mode_) {
      case Mode::Tcp: return "Modbus TCP";
      case Mode::Rtu: return "Modbus RTU";
      case Mode::Ascii: return "Modbus ASCII";
    }
    return "Modbus";
  }
  std::uint16_t default_port() const override { return 502; }
  // RTU and ASCII frames also go over TCP or UDP (through a serial gateway); TCP frames have no
  // serial form.
  std::vector<std::string> transports() const override {
    if (mode_ == Mode::Tcp) return {"tcp", "udp"};
    return {"serial", "tcp", "udp"};
  }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Registers; }

  std::vector<std::string> client_keys() const override { return {"unit"}; }
  std::vector<std::string> server_keys() const override { return {"unit"}; }
  std::vector<protocol::KeyField> client_fields() const override {
    return {
      protocol::number_field("unit", tr("Unit id"), 0, 255, "1")};
  }
  std::vector<protocol::KeyField> server_fields() const override {
    return {
      protocol::number_field("unit", tr("Unit id"), 0, 255, tr("any"))};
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

  // Names for people, shown beside the YAML names.
  std::string area_title(const std::string& n) const override {
    if (n == "coils") return tr("Coils");
    if (n == "discrete_inputs") return tr("Discrete inputs");
    if (n == "holding_registers") return tr("Holding registers");
    if (n == "input_registers") return tr("Input registers");
    return {};
  }
  std::string function_title(const std::string& n) const override {
    if (n == "read_coils") return tr("Read coils (01)");
    if (n == "read_discrete_inputs") return tr("Read discrete inputs (02)");
    if (n == "read_holding_registers") return tr("Read holding registers (03)");
    if (n == "read_input_registers") return tr("Read input registers (04)");
    if (n == "write_single_coil") return tr("Write single coil (05)");
    if (n == "write_single_register") return tr("Write single register (06)");
    if (n == "write_multiple_coils") return tr("Write multiple coils (15)");
    if (n == "write_multiple_registers") return tr("Write multiple registers (16)");
    return {};
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options&) const override { return memory_areas(); }

  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    if (!n.IsMap()) fail(n, "request must be a map (function, address, count / value / values) or { raw: \"hex\" }");
    check_keys(n, {"function", "address", "count", "value", "values", "raw"});
    auto step = std::make_shared<RequestStep>();
    modbus::Request& r = step->request;
    if (n["raw"]) {
      auto bytes = parse_hex(text(n["raw"], "raw"));
      if (!bytes || bytes->empty()) fail(n["raw"], "raw must be hex bytes of the PDU (\"03 00 00 00 01\")");
      r.raw_pdu = *bytes;
      r.function = (*bytes)[0];
      return step;
    }
    if (!n["function"]) fail(n, "request needs function (or raw)");
    auto f = parse_function(text(n["function"], "function"));
    if (!f) fail(n["function"], "unknown function \"{0}\"", n["function"].Scalar());
    r.function = static_cast<std::uint8_t>(*f);
    if (n["address"]) r.address = static_cast<std::uint16_t>(integer_in(n["address"], "address", 0, 65535));
    if (n["count"]) r.count = static_cast<std::uint16_t>(integer_in(n["count"], "count", 0, 65535));
    std::vector<std::uint16_t> values;
    if (n["value"]) values = word_list(n["value"]);
    if (n["values"]) values = word_list(n["values"]);
    switch (r.function) {
      case fc::write_single_coil:
      case fc::write_multiple_coils:
        for (auto v : values) r.bits.push_back(v != 0);
        break;
      case fc::write_single_register:
      case fc::write_multiple_registers:
        r.words = values;
        break;
      default:
        if (!values.empty()) fail(n, "this function takes no values");
    }
    std::string error;
    if (!encode_request(r, error)) fail_text(n, error);
    return step;
  }

  std::string request_form() const override { return "modbus"; }

  std::optional<std::uint32_t> parse_function(const std::string& text) const override {
    auto f = modbus::parse_function(text);
    if (!f) return std::nullopt;
    return *f;
  }
  std::vector<std::string> function_names() const override {
    std::vector<std::string> out;
    for (std::uint8_t f : {fc::read_coils, fc::read_discrete_inputs, fc::read_holding_registers, fc::read_input_registers,
                           fc::write_single_coil, fc::write_single_register, fc::write_multiple_coils,
                           fc::write_multiple_registers}) {
      out.push_back(modbus::function_name(f));
    }
    return out;
  }
  std::string function_name(std::uint32_t code) const override {
    // A name parse_function reads back; a number for codes without a name.
    if (code <= 0xFF) {
      std::string n = modbus::function_name(static_cast<std::uint8_t>(code));
      if (n.find(' ') == std::string::npos) return n;
    }
    return std::to_string(code);
  }
  bool supports(FaultAction) const override { return true; }

  std::shared_ptr<protocol::Server> create_server(asio::io_context& io, protocol::ServerSettings s) const override {
    ServerOptions opt;
    opt.mode = mode_;
    if (const auto* o = dynamic_cast<const ServerConfig*>(s.options.get())) opt.unit = o->unit;
    return Server::create(io, opt, std::move(s.memory), std::move(s.faults));
  }

  std::shared_ptr<protocol::Client> create_client(asio::io_context& io, transport::ChannelPtr main,
                                                  protocol::ClientSettings s) const override {
    ClientOptions opt;
    opt.mode = mode_;
    opt.timeout_ms = s.timeout_ms;
    if (const auto* o = dynamic_cast<const ClientConfig*>(s.options.get())) opt.unit = o->unit;
    return std::make_shared<ClientAdapter>(io, modbus::Client::create(io, std::move(main), opt));
  }

 private:
  Mode mode_;
};

}  // namespace

std::vector<std::shared_ptr<const protocol::Protocol>> make_protocols() {
  return {std::make_shared<ModbusProtocol>(Mode::Tcp), std::make_shared<ModbusProtocol>(Mode::Rtu),
          std::make_shared<ModbusProtocol>(Mode::Ascii)};
}

}  // namespace sekimori::modbus
