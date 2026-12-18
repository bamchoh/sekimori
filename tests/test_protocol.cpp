// A small tag-based protocol, defined here only through the public interface and the protocol SDK
// (protocol/protocol.hpp, protocol/server_base.hpp), to show that everything common works for a protocol that is not
// Modbus: named tags of any type instead of register areas, its own YAML keys, an extra channel
// besides the main one (like EtherNet/IP's implicit I/O), and its own fault action.
//
// Wire format (text lines): "R <tag> <index>" -> "OK <value>" | "ERR <code>"
//                           "W <tag> <index> <value>" -> "OK" | "ERR <code>"
// On the "io" channel (a datagram): "PING" -> "PONG".
#include <doctest/doctest.h>

#include <sstream>
#include <thread>

#include <algorithm>

#include "protocol/protocol.hpp"
#include "protocol/server_base.hpp"
#include "scenario/scenario.hpp"
#include "scenario/server_host.hpp"
#include "yaml_util.hpp"

using namespace sekimori;
using namespace sekimori::yaml_util;

namespace {

struct TagOptions : protocol::Options {
  std::vector<protocol::AreaInfo> tags;
};

struct TagRequest : protocol::Request {
  std::string line;    // what to send on the main channel
  bool ping_io = false;
};

std::string format_number(const nlohmann::json& v) { return v.dump(); }

// A line is a frame: the SDK's cutter with a measure that finds the newline.
protocol::FrameCutter line_cutter() {
  return protocol::FrameCutter([](const Bytes& b) {
    auto nl = std::find(b.begin(), b.end(), '\n');
    return nl == b.end() ? protocol::Measured::need_more() : protocol::Measured::frame(static_cast<std::size_t>(nl - b.begin()) + 1);
  });
}

struct TagSession {
  protocol::FrameCutter cutter = line_cutter();
};

class TagServer : public protocol::ServerBase<TagSession> {
 public:
  using ServerBase::ServerBase;

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    if (s->role == "io") {
      if (std::string(data.begin(), data.end()) == "PING") reply(s, Bytes{'P', 'O', 'N', 'G'});
      return;
    }
    std::vector<Bytes> lines;
    std::string error;
    s->cutter.feed(data, lines, error);
    for (auto& line : lines) answer(s, std::string(line.begin(), line.end() - 1));
  }

 private:
  void answer(const SessionPtr& s, const std::string& line) {
    std::istringstream in(line);
    std::string op, tag;
    std::size_t index = 0;
    in >> op >> tag >> index;
    std::string answer;
    auto& mem = memory();
    int area = mem.find(tag);
    if (area < 0 || index >= mem.areas()[static_cast<std::size_t>(area)].size) {
      answer = "ERR 4";
    } else if (op == "R") {
      std::lock_guard lock(mem.mutex());
      answer = "OK " + format_number(mem.get_json(static_cast<std::size_t>(area), index));
    } else if (op == "W") {
      std::string value;
      in >> value;
      std::lock_guard lock(mem.mutex());
      answer = mem.set_json(static_cast<std::size_t>(area), index, nlohmann::json::parse(value)).empty() ? "OK" : "ERR 9";
    } else {
      answer = "ERR 8";
    }
    auto rule = select_fault(s, FaultRequest{op == "R" ? 1u : 2u, std::nullopt, tag, static_cast<std::uint32_t>(index), 1});
    protocol::ResponseFaults faults;
    faults.exception = [&](std::uint32_t code) { answer = "ERR " + std::to_string(code); };
    faults.edit(rule);
    answer += "\n";
    reply(s, Bytes(answer.begin(), answer.end()), rule);
  }
};

class TagClient : public protocol::Client, public std::enable_shared_from_this<TagClient> {
 public:
  TagClient(asio::io_context& io, transport::ChannelPtr ch, protocol::ClientSettings s)
      : io_(io), ch_(std::move(ch)), s_(std::move(s)), timer_(io) {}

  void start() {
    std::weak_ptr<TagClient> weak = shared_from_this();
    transport::ChannelEvents ev;
    ev.on_data = [weak](const Bytes& d) {
      if (auto self = weak.lock()) self->on_data(d);
    };
    ch_->start(std::move(ev));
  }

  void request(const protocol::RequestPtr& r, std::function<void(protocol::Result)> done) override {
    const auto& req = dynamic_cast<const TagRequest&>(*r);
    done_ = std::move(done);
    started_ = std::chrono::steady_clock::now();
    timer_.expires_after(std::chrono::milliseconds(s_.timeout_ms));
    std::weak_ptr<TagClient> weak = shared_from_this();
    timer_.async_wait([weak](std::error_code ec) {
      auto self = weak.lock();
      if (ec || !self) return;
      protocol::Result res;
      res.status = protocol::Status::Timeout;
      self->finish(std::move(res));
    });
    if (req.ping_io) {
      s_.open_channel({"io", "udp", 2222}, [weak](transport::ChannelPtr io, const std::string& error) {
        auto self = weak.lock();
        if (!self) return;
        if (!io) {
          protocol::Result res;
          res.message = error;
          self->finish(std::move(res));
          return;
        }
        self->io_ch_ = io;
        transport::ChannelEvents ev;
        ev.on_data = [weak](const Bytes& d) {
          auto self = weak.lock();
          if (!self) return;
          protocol::Result res;
          res.status = std::string(d.begin(), d.end()) == "PONG" ? protocol::Status::Ok : protocol::Status::Error;
          res.response = d;
          self->finish(std::move(res));
        };
        io->start(std::move(ev));
        io->send(Bytes{'P', 'I', 'N', 'G'});
      });
      return;
    }
    sent_ = Bytes(req.line.begin(), req.line.end());
    ch_->send(sent_);
  }
  void close() override {
    ch_->close();
    if (io_ch_) io_ch_->close();
  }
  void set_log(LogSink) override {}

 private:
  void on_data(const Bytes& d) {
    buffer_.append(d.begin(), d.end());
    auto nl = buffer_.find('\n');
    if (nl == std::string::npos || !done_) return;
    std::string line = buffer_.substr(0, nl);
    buffer_.erase(0, nl + 1);
    protocol::Result res;
    res.response = Bytes(line.begin(), line.end());
    if (line.rfind("OK", 0) == 0) {
      res.status = protocol::Status::Ok;
      if (line.size() > 3) res.values.push_back(nlohmann::json::parse(line.substr(3)));
    } else if (line.rfind("ERR ", 0) == 0) {
      res.status = protocol::Status::Exception;
      res.exc_code = static_cast<std::uint32_t>(std::stoul(line.substr(4)));
    } else {
      res.message = "not a response";
    }
    finish(std::move(res));
  }
  void finish(protocol::Result res) {
    if (!done_) return;
    timer_.cancel();
    res.request = sent_;
    res.elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started_).count();
    auto done = std::move(done_);
    done_ = nullptr;
    done(std::move(res));
  }

  asio::io_context& io_;
  transport::ChannelPtr ch_, io_ch_;
  protocol::ClientSettings s_;
  asio::steady_timer timer_;
  std::function<void(protocol::Result)> done_;
  std::chrono::steady_clock::time_point started_;
  std::string buffer_;
  Bytes sent_;
};

class TagProtocol : public protocol::Protocol {
 public:
  std::string name() const override { return "test-tags"; }
  std::string title() const override { return "Test tags"; }
  std::uint16_t default_port() const override { return 7000; }
  protocol::AddressStyle address_style() const override { return protocol::AddressStyle::Tags; }
  std::vector<std::string> server_keys() const override { return {"tags"}; }

  protocol::OptionsPtr parse_client_options(const YAML::Node&) const override { return std::make_shared<TagOptions>(); }
  protocol::OptionsPtr parse_server_options(const YAML::Node& server) const override {
    auto o = std::make_shared<TagOptions>();
    if (!server || !server.IsMap() || !server["tags"]) return o;
    for (const auto& kv : server["tags"]) {
      std::string type = text(kv.second, "type");
      std::uint32_t size = 1;
      if (auto b = type.find('['); b != std::string::npos) {
        size = static_cast<std::uint32_t>(std::stoul(type.substr(b + 1)));
        type = type.substr(0, b);
      }
      auto t = protocol::parse_value_type(type);
      if (!t) fail(kv.second, "unknown type \"{0}\"", type);
      o->tags.push_back({kv.first.as<std::string>(), *t, size});
    }
    return o;
  }
  std::vector<protocol::AreaInfo> areas(const protocol::Options& o) const override {
    return dynamic_cast<const TagOptions&>(o).tags;
  }
  std::vector<protocol::ChannelSpec> extra_listeners(const protocol::Options&) const override { return {{"io", "udp", 0}}; }

  protocol::RequestPtr parse_request(const YAML::Node& n, const protocol::Options&) const override {
    auto r = std::make_shared<TagRequest>();
    if (n["ping_io"]) {
      r->ping_io = true;
      return r;
    }
    std::string index = n["index"] ? n["index"].Scalar() : "0";
    if (n["read"]) r->line = "R " + text(n["read"], "read") + " " + index + "\n";
    else if (n["write"]) r->line = "W " + text(n["write"], "write") + " " + index + " " + number_value(n["value"]).dump() + "\n";
    else fail(n, "request needs read or write");
    return r;
  }

  std::optional<std::uint32_t> parse_function(const std::string& t) const override {
    if (t == "read") return 1;
    if (t == "write") return 2;
    return std::nullopt;
  }
  std::vector<std::string> function_names() const override { return {"read", "write"}; }
  bool supports(FaultAction a) const override { return is_common_fault_action(a) || a == FaultAction::Exception; }

  std::shared_ptr<protocol::Server> create_server(asio::io_context& io, protocol::ServerSettings s) const override {
    return std::make_shared<TagServer>(io, std::move(s));
  }
  std::shared_ptr<protocol::Client> create_client(asio::io_context& io, transport::ChannelPtr main,
                                                  protocol::ClientSettings s) const override {
    auto c = std::make_shared<TagClient>(io, std::move(main), std::move(s));
    c->start();
    return c;
  }
};

void register_tags() { protocol::add_protocol(std::make_shared<TagProtocol>()); }

}  // namespace

TEST_CASE("a tag-based protocol runs on the common parts") {
  register_tags();
  auto sc = scenario::parse_scenario(R"(
name: tags
protocol: test-tags
target: { type: builtin }
timeout_ms: 200
server:
  tags: { Counter: DINT, Speed: "REAL[3]", Flag: BOOL }
  data: { Counter: 5, Speed: { 1: [2.5] } }
steps:
  - name: read a REAL
    request: { read: Speed, index: 1 }
    expect: { values: [2.5] }
  - name: write and read back a negative DINT
    request: { write: Counter, value: -7 }
  - request: { read: Counter }
    expect: { values: [-7] }
  - name: its own fault
    faults: [ { action: exception, function: read, exception_code: 5 } ]
    request: { read: Counter }
    expect: { exception: 5 }
  - name: a common fault
    faults: [ { action: no_response } ]
    request: { read: Counter }
    expect: { status: timeout }
  - name: a fault for one tag only
    faults: [ { action: no_response, area: Counter } ]
    request: { read: Speed, index: 1 }
    expect: { values: [2.5] }
  - faults: [ { action: no_response, area: Counter } ]
    request: { read: Counter }
    expect: { status: timeout }
  - name: a common fault that changes bytes
    faults: [ { action: garbage, data: "58 0A" } ]
    request: { read: Counter }
    expect: { status: error }
  - name: an extra channel
    request: { ping_io: true }
)");
  auto result = scenario::run_scenario(sc);
  INFO(scenario::to_text(result));
  CHECK(result.passed);
  CHECK(result.steps.size() == 9);
}

TEST_CASE("a tag-based protocol's config is checked by the common parts") {
  register_tags();
  auto server = [](const std::string& body) {
    return scenario::parse_scenario("protocol: test-tags\ntarget: { type: builtin }\nserver:\n" + body + "\nsteps: []");
  };
  CHECK_NOTHROW(server("  tags: { A: INT }\n  data: { A: -5 }"));
  CHECK_THROWS_WITH_AS(server("  tags: { A: INT }\n  data: { A: 40000 }"), doctest::Contains("does not fit"), ConfigError);
  CHECK_THROWS_WITH_AS(server("  tags: { A: INT }\n  data: { B: 1 }"), doctest::Contains("unknown area"), ConfigError);
  CHECK_THROWS_WITH_AS(server("  tags: { A: \"INT[2]\" }\n  data: { A: [1, 2, 3] }"), doctest::Contains("past its end"), ConfigError);
  CHECK_THROWS_WITH_AS(server("  tags: { A: INT }\n  faults: [ { action: wrong_unit } ]"), doctest::Contains("does not support"), ConfigError);
  CHECK_THROWS_WITH_AS(server("  tags: { A: INT }\n  unit: 1"), doctest::Contains("unknown key"), ConfigError);
  CHECK_THROWS_WITH_AS(server("  tags: { R: REAL }\n  simulate: [ { action: increment, area: R, max: 1e40 } ]"),
                       doctest::Contains("REAL"), ConfigError);
}

TEST_CASE("a tag-based server runs as a server: values, simulate, extra listener") {
  register_tags();
  LogBuffer log;
  scenario::ServerHost host(log);
  auto cfg = scenario::parse_server_text(R"(
protocol: test-tags
listen: { type: tcp, host: 127.0.0.1, port: 0 }
tags: { Level: REAL, Count: UDINT }
data: { Level: 1.5 }
simulate: [ { action: increment, area: Count, every_ms: 10 } ]
)");
  REQUIRE(host.start(cfg) == "");
  CHECK(host.listen_text().find("udp 127.0.0.1:") != std::string::npos);  // the extra listener
  CHECK(host.areas().size() == 2);
  std::vector<nlohmann::json> v;
  CHECK(host.read_memory("Level", 0, 1, v) == "");
  CHECK(v.at(0).get<double>() == 1.5);
  CHECK(host.write_memory("Level", 0, {-0.25}) == "");
  CHECK(host.read_memory("Level", 0, 1, v) == "");
  CHECK(v.at(0).get<double>() == -0.25);
  CHECK(host.write_memory("Count", 0, {5000000000LL}) != "");  // past UDINT
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  CHECK(host.read_memory("Count", 0, 1, v) == "");
  CHECK(v.at(0).get<long long>() > 0);
  host.stop();
}

TEST_CASE("every protocol's form fields are its own keys, with what the form needs") {
  using sekimori::protocol::KeyField;
  for (const auto* p : sekimori::protocol::protocols()) {
    auto check = [&](const std::vector<KeyField>& fields, const std::vector<std::string>& keys) {
      for (const auto& f : fields) {
        CAPTURE(p->name());
        CAPTURE(f.name);
        CHECK(std::find(keys.begin(), keys.end(), f.name) != keys.end());
        CHECK_FALSE(f.label.empty());
        if (f.kind == KeyField::Kind::Choice) CHECK(f.choices.size() >= 2);
        if (f.kind == KeyField::Kind::Number) CHECK(f.min <= f.max);
      }
    };
    check(p->client_fields(), p->client_keys());
    check(p->server_fields(), p->server_keys());
    auto j = p->describe();
    CHECK(j["client_fields"].size() == p->client_fields().size());
    CHECK(j["server_fields"].size() == p->server_fields().size());
  }
}

TEST_CASE("a protocol's choices are its own: Memory Link's frame is Ethernet or serial") {
  const auto* p = sekimori::protocol::find("memlink");
  REQUIRE(p != nullptr);
  auto fields = p->server_fields();
  auto it = std::find_if(fields.begin(), fields.end(), [](const auto& f) { return f.name == "frame"; });
  REQUIRE(it != fields.end());
  REQUIRE(it->choices.size() == 2);
  CHECK(it->choices[0].first == "ethernet");
  CHECK(it->choices[1].first == "serial");
}

TEST_CASE("areas and functions have names for people where the protocol gives them") {
  const auto* modbus = sekimori::protocol::find("modbus-tcp");
  REQUIRE(modbus != nullptr);
  CHECK(modbus->area_title("holding_registers") == "Holding registers");
  CHECK(modbus->function_title("read_holding_registers") == "Read holding registers (03)");
  CHECK(modbus->area_title("nope").empty());
  auto j = modbus->describe();
  CHECK(j["areas"][2]["title"] == "Holding registers");
  CHECK(j["function_titles"]["write_single_coil"] == "Write single coil (05)");
  // Every fixed area and every function of these protocols has a title.
  for (const char* name : {"modbus-tcp", "fins", "slmp", "mc-1e", "keyence-kv", "mewtocol", "fa-m3", "ls-xgt", "fatek", "saia-sbus", "bacnet-ip"}) {
    const auto* p = sekimori::protocol::find(name);
    REQUIRE(p != nullptr);
    auto d = p->describe();
    for (const auto& a : d["areas"]) {
      CAPTURE(name);
      CAPTURE(a["name"].get<std::string>());
      CHECK(a.contains("title"));
    }
    for (const auto& f : d["functions"]) {
      CAPTURE(name);
      CAPTURE(f.get<std::string>());
      CHECK(d["function_titles"].contains(f.get<std::string>()));
    }
  }
}
