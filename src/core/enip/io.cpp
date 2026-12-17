#include "io.hpp"

#include <algorithm>

#include "../byte_order.hpp"
#include "../i18n.hpp"
#include "../protocol/protocol.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
#endif

namespace sekimori::enip {

namespace {

// Connection manager extended status (general status 0x01).
namespace cm {
inline constexpr std::uint16_t in_use = 0x0100;
inline constexpr std::uint16_t transport = 0x0103;
inline constexpr std::uint16_t ownership = 0x0106;
inline constexpr std::uint16_t bad_params = 0x0108;
inline constexpr std::uint16_t bad_size = 0x0109;
inline constexpr std::uint16_t not_configured = 0x0110;
inline constexpr std::uint16_t bad_rpi = 0x0111;
inline constexpr std::uint16_t bad_point = 0x0117;
inline constexpr std::uint16_t no_owner = 0x0119;
inline constexpr std::uint16_t bad_segment = 0x0315;
}  // namespace cm

constexpr std::uint32_t kMinRpi = 1000;          // 1 ms
constexpr std::uint32_t kMaxRpi = 10000000;      // 10 s
constexpr auto kFirstPacket = std::chrono::seconds(10);  // the consumer's first watchdog

MrReply cm_fail(std::uint8_t service, std::uint16_t ext, std::vector<std::uint16_t> more = {}) {
  MrReply r;
  r.service = static_cast<std::uint8_t>(service | 0x80);
  r.general = status::connection_failure;
  r.extended.push_back(ext);
  r.extended.insert(r.extended.end(), more.begin(), more.end());
  return r;
}

MrReply fail(std::uint8_t service, std::uint8_t general) {
  MrReply r;
  r.service = static_cast<std::uint8_t>(service | 0x80);
  r.general = general;
  return r;
}

std::string kind_name(int kind) {
  switch (kind) {
    case 0: return tr("exclusive owner");
    case 1: return tr("input only");
    default: return tr("listen only");
  }
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Assemblies

std::string resolve_assemblies(IoConfig& io, const Controller& c) {
  for (auto& [instance, a] : io.assemblies) {
    a.instance = instance;
    a.targets.clear();
    a.size = 0;
    for (const auto& name : a.members) {
      auto path = parse_path(symbolic_path(name));
      std::uint16_t ext = 0;
      auto t = path ? c.resolve(path->segments, &ext) : std::nullopt;
      if (!t) return tr("assembly {0}: \"{1}\" is not a tag", instance, name);
      a.size += c.element_size(*t) * t->available;
      a.targets.push_back(*t);
    }
  }
  return "";
}

Bytes assembly_bytes(const protocol::Memory& m, const Controller& c, const Assembly& a) {
  Bytes out;
  out.reserve(a.size);
  for (const auto& t : a.targets) {
    for (std::size_t i = 0; i < t.available; ++i) c.encode(m, t, i, out);
  }
  return out;
}

void write_assembly(protocol::Memory& m, const Controller& c, const Assembly& a, const Bytes& data) {
  std::size_t at = 0;
  for (const auto& t : a.targets) {
    std::size_t size = c.element_size(t);
    for (std::size_t i = 0; i < t.available; ++i) {
      if (at + size > data.size()) return;
      c.decode(m, t, i, data, at);
      at += size;
    }
  }
}

// ---------------------------------------------------------------------------------------------
// Frames

NetParams parse_net_params(std::uint32_t raw, bool large) {
  NetParams p;
  if (large) {
    p.size = raw & 0xFFFF;
    p.variable = (raw >> 25) & 1;
    p.priority = static_cast<std::uint8_t>((raw >> 26) & 3);
    p.type = static_cast<ConnType>((raw >> 29) & 3);
  } else {
    p.size = raw & 0x1FF;
    p.variable = (raw >> 9) & 1;
    p.priority = static_cast<std::uint8_t>((raw >> 10) & 3);
    p.type = static_cast<ConnType>((raw >> 13) & 3);
  }
  return p;
}

std::uint32_t build_net_params(const NetParams& p, bool large) {
  auto type = static_cast<std::uint32_t>(p.type);
  if (large) {
    return (p.size & 0xFFFF) | (p.variable ? 1u << 25 : 0) | (static_cast<std::uint32_t>(p.priority & 3) << 26) | (type << 29);
  }
  return (p.size & 0x1FF) | (p.variable ? 1u << 9 : 0) | (static_cast<std::uint32_t>(p.priority & 3) << 10) | (type << 13);
}

std::optional<ForwardOpen> parse_forward_open(const Bytes& d, bool large) {
  std::size_t params = large ? 4 : 2;
  std::size_t fixed = 26 + params + 4 + params + 2;  // up to the path size
  if (d.size() < fixed) return std::nullopt;
  ForwardOpen f;
  f.large = large;
  f.tick = d[0];
  f.timeout_ticks = d[1];
  f.o_t_id = get_le32(d, 2);
  f.t_o_id = get_le32(d, 6);
  f.serial = static_cast<std::uint16_t>(get_le16(d, 10));
  f.vendor = static_cast<std::uint16_t>(get_le16(d, 12));
  f.originator = get_le32(d, 14);
  f.multiplier = d[18];
  std::size_t at = 22;
  f.o_t_rpi = get_le32(d, at);
  at += 4;
  f.o_t = parse_net_params(large ? get_le32(d, at) : get_le16(d, at), large);
  at += params;
  f.t_o_rpi = get_le32(d, at);
  at += 4;
  f.t_o = parse_net_params(large ? get_le32(d, at) : get_le16(d, at), large);
  at += params;
  f.trigger = d[at];
  std::size_t words = d[at + 1];
  at += 2;
  if (at + words * 2 > d.size()) return std::nullopt;
  f.path.assign(d.begin() + static_cast<long>(at), d.begin() + static_cast<long>(at + words * 2));
  return f;
}

Bytes build_forward_open(const ForwardOpen& f) {
  Bytes d{f.tick, f.timeout_ticks};
  put_le32(d, f.o_t_id);
  put_le32(d, f.t_o_id);
  put_le16(d, f.serial);
  put_le16(d, f.vendor);
  put_le32(d, f.originator);
  d.insert(d.end(), {f.multiplier, 0, 0, 0});
  put_le32(d, f.o_t_rpi);
  if (f.large) put_le32(d, build_net_params(f.o_t, true));
  else put_le16(d, build_net_params(f.o_t, false));
  put_le32(d, f.t_o_rpi);
  if (f.large) put_le32(d, build_net_params(f.t_o, true));
  else put_le16(d, build_net_params(f.t_o, false));
  d.push_back(f.trigger);
  d.push_back(static_cast<std::uint8_t>(f.path.size() / 2));
  d.insert(d.end(), f.path.begin(), f.path.end());
  return d;
}

std::optional<ConnPath> parse_connection_path(const Bytes& b) {
  ConnPath p;
  std::vector<std::uint32_t> instances;
  std::size_t at = 0;
  auto need = [&](std::size_t n) { return at + n <= b.size(); };
  while (at < b.size()) {
    std::uint8_t seg = b[at];
    if (seg >= 0x01 && seg <= 0x0F) {  // port segment: port, link address (one byte)
      if (!need(2)) return std::nullopt;
      at += 2;
      continue;
    }
    switch (seg) {
      case 0x34:  // electronic key: format 4, 8 bytes (not checked)
        if (!need(10)) return std::nullopt;
        at += 10;
        break;
      case 0x20: case 0x24: case 0x2C:
        if (!need(2)) return std::nullopt;
        if (seg == 0x20) p.class_id = b[at + 1];
        else if (seg == 0x24) instances.push_back(b[at + 1]);
        else p.points.push_back(b[at + 1]);
        at += 2;
        break;
      case 0x21: case 0x25: case 0x2D:
        if (!need(4)) return std::nullopt;
        if (seg == 0x21) p.class_id = get_le16(b, at + 2);
        else if (seg == 0x25) instances.push_back(get_le16(b, at + 2));
        else p.points.push_back(get_le16(b, at + 2));
        at += 4;
        break;
      case 0x80: {  // simple data segment: word count, data
        if (!need(2)) return std::nullopt;
        std::size_t n = static_cast<std::size_t>(b[at + 1]) * 2;
        if (!need(2 + n)) return std::nullopt;
        p.config_data.assign(b.begin() + static_cast<long>(at + 2), b.begin() + static_cast<long>(at + 2 + n));
        at += 2 + n;
        break;
      }
      default:
        return std::nullopt;
    }
  }
  // Some devices write the connection points as instance segments: config, O->T, T->O.
  if (p.points.empty() && instances.size() > 1) {
    p.config = instances[0];
    p.points.assign(instances.begin() + 1, instances.end());
  } else if (!instances.empty()) {
    p.config = instances[0];
  }
  return p;
}

Bytes build_io_packet(const IoPacket& p) {
  Bytes address;
  put_le32(address, p.id);
  put_le32(address, p.sequence);
  return build_cpf({{0x8002, address}, {0x00B1, p.data}});
}

std::optional<IoPacket> parse_io_packet(const Bytes& datagram) {
  auto items = parse_cpf(datagram, 0);
  if (!items || items->size() != 2) return std::nullopt;
  const auto& a = (*items)[0];
  const auto& d = (*items)[1];
  if (a.type != 0x8002 || a.data.size() != 8 || d.type != 0x00B1) return std::nullopt;
  IoPacket p;
  p.id = get_le32(a.data, 0);
  p.sequence = get_le32(a.data, 4);
  p.data = d.data;
  return p;
}

Bytes sockaddr_data(std::uint32_t ip, std::uint16_t port) {
  Bytes d;
  put_be16(d, 2);
  put_be16(d, port);
  put_be32(d, ip);
  d.resize(16, 0);
  return d;
}

bool parse_sockaddr(const Bytes& d, std::uint32_t& ip, std::uint16_t& port) {
  if (d.size() != 16) return false;
  port = static_cast<std::uint16_t>(get_be16(d, 2));
  ip = get_be32(d, 4);
  return true;
}

std::string ip_text(std::uint32_t ip) {
  return std::to_string(ip >> 24) + "." + std::to_string((ip >> 16) & 0xFF) + "." + std::to_string((ip >> 8) & 0xFF) +
         "." + std::to_string(ip & 0xFF);
}

// ---------------------------------------------------------------------------------------------
// Adapter

// One T->O stream: point to point for one connection, or multicast shared by the connections to
// the same input assembly at the same RPI.
struct Adapter::Producer {
  explicit Producer(asio::io_context& io) : timer(io) {}
  std::uint32_t id = 0;
  const Assembly* input = nullptr;
  transport::ChannelPtr channel;
  std::string to;  // "192.168.0.5:2222" for the log
  bool multicast = false;
  std::uint32_t multicast_ip = 0;
  std::chrono::microseconds rpi{0};
  asio::steady_timer timer;
  std::chrono::steady_clock::time_point next;
  std::uint32_t encap_sequence = 0;
  std::uint16_t cip_sequence = 0;
  bool stopped = false;
};

struct Adapter::Connection {
  explicit Connection(asio::io_context& io) : watchdog(io) {}
  enum Kind { Owner, InputOnly, ListenOnly } kind = Owner;
  std::uint16_t serial = 0, vendor = 0;
  std::uint32_t originator = 0;
  std::uint32_t o_t = 0;
  const Assembly* output = nullptr;
  std::shared_ptr<Producer> producer;
  asio::steady_timer watchdog;
  std::chrono::microseconds timeout{0};
  std::string peer;  // the scanner, for the log
  bool seen = false;
  std::uint32_t last_sequence = 0;
  std::optional<bool> run;
  bool short_logged = false;
  bool closed = false;
};

Adapter::Adapter(asio::io_context& io, std::shared_ptr<const IoConfig> config, std::shared_ptr<const Controller> controller,
                 protocol::Memory& memory, Hooks hooks)
    : io_(io), config_(std::move(config)), controller_(std::move(controller)), memory_(memory), hooks_(std::move(hooks)) {}

Adapter::~Adapter() { hold_timer_resolution(false); }

void Adapter::log(LogKind kind, const std::string& peer, const std::string& text) const {
  if (hooks_.log) hooks_.log(kind, peer, text);
}

// Windows timers tick every 15.6 ms unless asked for 1 ms; an RPI of 10 ms needs it.
void Adapter::hold_timer_resolution(bool on) {
  if (on == timer_resolution_) return;
  timer_resolution_ = on;
#ifdef _WIN32
  if (on) timeBeginPeriod(1);
  else timeEndPeriod(1);
#endif
}

MrReply Adapter::open(const MrRequest& req, const ForwardOpen& fo, const std::string& scanner, const std::string& peer,
                      const std::vector<CpfItem>& items, std::vector<CpfItem>& reply_items) {
  const std::uint8_t svc = req.service;
  auto refuse = [&](std::uint16_t ext, const std::string& why, std::vector<std::uint16_t> more = {}) {
    log(LogKind::Error, peer, tr("Forward Open refused: {0}", why));
    return cm_fail(svc, ext, std::move(more));
  };
  for (const auto& c : connections_) {
    if (c->serial == fo.serial && c->vendor == fo.vendor && c->originator == fo.originator) {
      return refuse(cm::in_use, tr("connection serial {0} is already open", fo.serial));
    }
  }
  auto path = parse_connection_path(fo.path);
  if (!path || (path->class_id && *path->class_id != 0x04u)) {
    return refuse(cm::bad_segment, tr("the connection path is not an assembly path"));
  }
  if (fo.t_o.type != ConnType::Multicast && fo.t_o.type != ConnType::PointToPoint) {
    return refuse(cm::bad_params, tr("the T->O connection must be point to point or multicast"));
  }
  if (fo.o_t.type != ConnType::PointToPoint) {
    return refuse(cm::bad_params, tr("the O->T connection must be point to point"));
  }
  if (path->points.size() != 2) {
    return refuse(cm::bad_segment, tr("the connection path needs two connection points (O->T, T->O)"));
  }
  std::uint32_t out_point = path->points[0], in_point = path->points[1];
  auto in_it = config_->assemblies.find(in_point);
  if (in_it == config_->assemblies.end()) {
    return refuse(cm::bad_point, tr("assembly {0} (T->O) is not declared", in_point));
  }
  const Assembly* input = &in_it->second;
  Connection::Kind kind = Connection::Owner;
  const Assembly* output = nullptr;
  if (out_point == config_->input_only) {
    kind = Connection::InputOnly;
  } else if (out_point == config_->listen_only) {
    kind = Connection::ListenOnly;
  } else {
    auto out_it = config_->assemblies.find(out_point);
    if (out_it == config_->assemblies.end()) {
      return refuse(cm::bad_point, tr("assembly {0} (O->T) is not declared", out_point));
    }
    output = &out_it->second;
  }
  std::uint32_t header = config_->run_idle ? 6 : 2;
  if (output) {
    std::uint32_t want = header + static_cast<std::uint32_t>(output->size);
    if (fo.o_t.variable ? fo.o_t.size < want : fo.o_t.size != want) {
      return refuse(cm::bad_size, tr("O->T size {0}, assembly {1} needs {2}", fo.o_t.size, out_point, want),
                    {static_cast<std::uint16_t>(want)});
    }
  }
  std::uint32_t want_in = 2 + static_cast<std::uint32_t>(input->size);
  if (fo.t_o.variable ? fo.t_o.size < want_in : fo.t_o.size != want_in) {
    return refuse(cm::bad_size, tr("T->O size {0}, assembly {1} needs {2}", fo.t_o.size, in_point, want_in),
                  {static_cast<std::uint16_t>(want_in)});
  }
  for (auto rpi : {fo.o_t_rpi, fo.t_o_rpi}) {
    if (rpi < kMinRpi || rpi > kMaxRpi) {
      return refuse(cm::bad_rpi, tr("RPI {0} us is not supported (1 ms to 10 s)", rpi));
    }
  }
  if (fo.multiplier > 7) return refuse(cm::bad_params, tr("timeout multiplier {0} (0 to 7)", fo.multiplier));
  if (fo.transport_class() != 1) return refuse(cm::transport, tr("transport class {0}", fo.transport_class()));
  if (output) {
    for (const auto& c : connections_) {
      if (c->output == output) return refuse(cm::ownership, tr("assembly {0} already has an owner", out_point));
    }
  }

  // The T->O stream: a multicast one may be shared.
  std::shared_ptr<Producer> producer;
  bool multicast = fo.t_o.type == ConnType::Multicast;
  auto rpi = std::chrono::microseconds(fo.t_o_rpi);
  if (multicast) {
    for (const auto& p : producers_) {
      if (p->multicast && p->input == input) {
        if (p->rpi != rpi) return refuse(cm::bad_rpi, tr("assembly {0} is already sent every {1} us", in_point, p->rpi.count()));
        producer = p;
        break;
      }
    }
  }
  if (kind == Connection::ListenOnly) {
    bool owner = false;
    if (producer) {
      for (const auto& c : connections_) {
        if (c->producer == producer && c->kind != Connection::ListenOnly) owner = true;
      }
    }
    if (!owner) return refuse(cm::no_owner, tr("listen only: no other connection sends assembly {0}", in_point));
  }
  if (!producer) {
    std::string host;
    std::uint16_t port = config_->port;
    std::uint32_t mip = 0;
    if (multicast) {
      mip = config_->multicast + (next_multicast_++ % 32);
      host = ip_text(mip);
    } else {
      host = scanner;
      for (const auto& item : items) {
        std::uint32_t ip = 0;
        std::uint16_t p = 0;
        if (item.type == 0x8001 && parse_sockaddr(item.data, ip, p)) {
          if (ip != 0) host = ip_text(ip);
          if (p != 0) port = p;
        }
      }
    }
    std::string error;
    transport::ChannelPtr channel = hooks_.open_peer ? hooks_.open_peer(host, port, error) : nullptr;
    if (!channel) {
      return refuse(cm::not_configured, tr("cannot send to {0}:{1}: {2}", host, port, error.empty() ? tr("no I/O port") : error));
    }
    producer = std::make_shared<Producer>(io_);
    producer->id = multicast ? next_id_++ : fo.t_o_id;
    producer->input = input;
    producer->channel = channel;
    producer->to = host + ":" + std::to_string(port);
    producer->multicast = multicast;
    producer->multicast_ip = mip;
    producer->rpi = rpi;
    producers_.push_back(producer);
  }

  auto c = std::make_shared<Connection>(io_);
  c->kind = kind;
  c->serial = fo.serial;
  c->vendor = fo.vendor;
  c->originator = fo.originator;
  c->o_t = next_id_++;
  c->output = output;
  c->producer = producer;
  c->peer = peer;
  c->timeout = std::chrono::microseconds(static_cast<std::uint64_t>(fo.o_t_rpi) * (4u << fo.multiplier));
  connections_.push_back(c);
  arm_watchdog(c, std::max<std::chrono::microseconds>(c->timeout, kFirstPacket));

  MrReply r;
  r.service = static_cast<std::uint8_t>(svc | 0x80);
  put_le32(r.data, c->o_t);
  put_le32(r.data, producer->id);
  put_le16(r.data, fo.serial);
  put_le16(r.data, fo.vendor);
  put_le32(r.data, fo.originator);
  put_le32(r.data, fo.o_t_rpi);  // actual packet intervals: as requested
  put_le32(r.data, static_cast<std::uint32_t>(producer->rpi.count()));
  r.data.push_back(0);  // application reply size
  r.data.push_back(0);
  if (multicast) reply_items.push_back({0x8001, sockaddr_data(producer->multicast_ip, config_->port)});

  log(LogKind::Info, peer,
      tr("I/O connection opened ({0}): O->T {1} assembly {2} every {3} ms, T->O {4} assembly {5} every {6} ms to {7}",
         kind_name(kind), c->o_t, out_point, fo.o_t_rpi / 1000.0, producer->id, in_point, fo.t_o_rpi / 1000.0, producer->to));
  if (producer->next == std::chrono::steady_clock::time_point{}) {
    hold_timer_resolution(true);
    producer->next = std::chrono::steady_clock::now();
    produce(producer);
  }
  return r;
}

bool Adapter::close(std::uint16_t serial, std::uint16_t vendor, std::uint32_t originator, const std::string& peer) {
  for (const auto& c : connections_) {
    if (c->serial == serial && c->vendor == vendor && c->originator == originator) {
      drop(c, tr("I/O connection O->T {0} closed by Forward Close", c->o_t), LogKind::Info);
      (void)peer;
      return true;
    }
  }
  return false;
}

void Adapter::arm_watchdog(const std::shared_ptr<Connection>& c, std::chrono::microseconds after) {
  c->watchdog.expires_after(after);
  std::weak_ptr<Adapter> weak = weak_from_this();
  std::weak_ptr<Connection> wc = c;
  c->watchdog.async_wait([weak, wc](std::error_code ec) {
    if (ec) return;
    auto self = weak.lock();
    auto c = wc.lock();
    if (!self || !c || c->closed) return;
    self->drop(c,
               tr("I/O connection O->T {0} timed out: no data from the scanner for {1} ms", c->o_t,
                  std::chrono::duration_cast<std::chrono::milliseconds>(c->seen ? c->timeout : std::max<std::chrono::microseconds>(c->timeout, kFirstPacket)).count()),
               LogKind::Error);
  });
}

// c by value: it may be the element of connections_ that is erased below.
void Adapter::drop(std::shared_ptr<Connection> c, const std::string& why, LogKind kind) {
  if (c->closed) return;
  c->closed = true;
  c->watchdog.cancel();
  connections_.erase(std::remove(connections_.begin(), connections_.end(), c), connections_.end());
  log(kind, c->peer, why);
  auto p = c->producer;
  bool used = false, owner = false;
  for (const auto& o : connections_) {
    if (o->producer != p) continue;
    used = true;
    if (o->kind != Connection::ListenOnly) owner = true;
  }
  if (used && !owner) {
    // Listen only connections end with the last connection that keeps the stream.
    auto left = connections_;
    for (const auto& o : left) {
      if (o->producer == p) drop(o, tr("I/O connection O->T {0} closed: no owner of the stream is left", o->o_t), LogKind::Info);
    }
    return;
  }
  if (!used) {
    p->stopped = true;
    p->timer.cancel();
    producers_.erase(std::remove(producers_.begin(), producers_.end(), p), producers_.end());
    if (producers_.empty()) hold_timer_resolution(false);
  }
}

void Adapter::drop_producer(const std::shared_ptr<Producer>& p, const std::string& why) {
  auto left = connections_;
  for (const auto& c : left) {
    if (c->producer == p) drop(c, why, LogKind::Info);
  }
}

void Adapter::schedule(const std::shared_ptr<Producer>& p) {
  using clock = std::chrono::steady_clock;
  p->next += p->rpi;
  auto now = clock::now();
  if (p->next + p->rpi < now) p->next = now;  // fell behind: do not send a burst
  p->timer.expires_at(p->next);
  std::weak_ptr<Adapter> weak = weak_from_this();
  std::weak_ptr<Producer> wp = p;
  p->timer.async_wait([weak, wp](std::error_code ec) {
    if (ec) return;
    auto self = weak.lock();
    auto p = wp.lock();
    if (self && p && !p->stopped) self->produce(p);
  });
}

void Adapter::produce(const std::shared_ptr<Producer>& p) {
  Bytes data;
  {
    std::lock_guard lock(memory_.mutex());
    data = assembly_bytes(memory_, *controller_, *p->input);
  }
  IoPacket packet;
  packet.id = p->id;
  packet.sequence = ++p->encap_sequence;
  p->cip_sequence = static_cast<std::uint16_t>(p->cip_sequence + 1);
  put_le16(packet.data, p->cip_sequence);
  packet.data.insert(packet.data.end(), data.begin(), data.end());

  std::optional<FaultRule> rule;
  if (hooks_.fault) {
    FaultRequest fr;
    fr.function = kIoFunction;
    fr.unit = p->input->instance;
    rule = hooks_.fault(fr, "udp " + p->to);
  }
  bool close_after = false;
  if (rule) {
    switch (rule->action) {
      case FaultAction::WrongTransactionId:
        packet.id += 1;
        break;
      case FaultAction::WrongUnit:
        packet.sequence = p->encap_sequence - 1;  // the encapsulation sequence number does not advance
        break;
      case FaultAction::Disconnect:
        drop_producer(p, tr("I/O connection to {0} closed by a fault rule (disconnect)", p->to));
        return;
      case FaultAction::CloseAfterReply:
        close_after = true;
        break;
      default:
        break;
    }
  }
  Bytes out = build_io_packet(packet);
  std::optional<FaultRule> byte_rule = rule;
  if (rule) {
    switch (rule->action) {
      case FaultAction::BadChecksum: {
        // The data item's length one byte short: count (2), address item (4 + 8), type (2), length.
        std::uint16_t len = static_cast<std::uint16_t>(get_le16(out, 16) - 1);
        out[16] = static_cast<std::uint8_t>(len);
        out[17] = static_cast<std::uint8_t>(len >> 8);
        byte_rule.reset();
        break;
      }
      case FaultAction::CloseAfterReply:
      case FaultAction::Exception:
      case FaultAction::WrongTransactionId:
      case FaultAction::WrongUnit:
      case FaultAction::WrongFunction:
        byte_rule.reset();
        break;
      default:
        break;
    }
  }
  protocol::send_faulted(io_, p->channel, std::move(out), byte_rule);
  if (close_after) {
    drop_producer(p, tr("I/O connection to {0} closed by a fault rule (close_after_reply)", p->to));
    return;
  }
  schedule(p);
}

void Adapter::receive(const Bytes& datagram, const std::string& peer) {
  auto packet = parse_io_packet(datagram);
  if (!packet) {
    log(LogKind::Error, peer, tr("not an I/O packet (sequenced address and connected data items); ignored"));
    return;
  }
  std::shared_ptr<Connection> c;
  for (const auto& o : connections_) {
    if (o->o_t == packet->id) c = o;
  }
  if (!c) {
    if (packet->id != last_unknown_id_) {
      last_unknown_id_ = packet->id;
      log(LogKind::Info, peer, tr("I/O packet for connection {0}, which is not open; ignored", packet->id));
    }
    return;
  }
  if (c->seen && static_cast<std::int32_t>(packet->sequence - c->last_sequence) <= 0) return;  // old or repeated
  c->seen = true;
  c->last_sequence = packet->sequence;
  arm_watchdog(c, c->timeout);
  if (c->kind != Connection::Owner) return;  // a heartbeat
  const Bytes& d = packet->data;
  std::size_t header = config_->run_idle ? 6 : 2;
  if (d.size() < header + c->output->size) {
    if (!c->short_logged) {
      c->short_logged = true;
      log(LogKind::Error, peer,
          tr("I/O packet with {0} bytes of data for assembly {1}, which has {2}; ignored", d.size() < header ? 0 : d.size() - header,
             c->output->instance, c->output->size));
    }
    return;
  }
  bool run = true;
  if (config_->run_idle) {
    run = (get_le32(d, 2) & 1) != 0;
    if (c->run != run) {
      if (c->run || !run) log(LogKind::Info, peer, run ? tr("scanner: run") : tr("scanner: idle (outputs are kept)"));
      c->run = run;
    }
  }
  if (!run) return;
  Bytes data(d.begin() + static_cast<long>(header), d.end());
  std::lock_guard lock(memory_.mutex());
  write_assembly(memory_, *controller_, *c->output, data);
}

MrReply Adapter::assembly_service(const MrRequest& req, const Path& path) {
  if (!path.instance) return fail(req.service, status::path_unknown);
  auto it = config_->assemblies.find(*path.instance);
  if (it == config_->assemblies.end()) return fail(req.service, status::path_unknown);
  const Assembly& a = it->second;
  MrReply r;
  r.service = static_cast<std::uint8_t>(req.service | 0x80);
  if (req.service == service::get_attribute_single) {
    if (path.attribute == 3u) {
      std::lock_guard lock(memory_.mutex());
      r.data = assembly_bytes(memory_, *controller_, a);
    } else if (path.attribute == 4u) {
      put_le16(r.data, static_cast<std::uint32_t>(a.size));
    } else {
      r.general = 0x14;  // attribute not supported
    }
    return r;
  }
  if (req.service == service::set_attribute_single) {
    if (path.attribute != 3u) {
      r.general = path.attribute == 4u ? 0x0E : 0x14;  // attribute not settable / not supported
      return r;
    }
    if (req.data.size() < a.size) return fail(req.service, status::not_enough_data);
    if (req.data.size() > a.size) return fail(req.service, status::too_much_data);
    std::lock_guard lock(memory_.mutex());
    write_assembly(memory_, *controller_, a, req.data);
    return r;
  }
  return fail(req.service, status::not_supported);
}

void Adapter::stop() {
  for (auto& c : connections_) {
    c->closed = true;
    c->watchdog.cancel();
  }
  for (auto& p : producers_) {
    p->stopped = true;
    p->timer.cancel();
  }
  connections_.clear();
  producers_.clear();
  hold_timer_resolution(false);
}

}  // namespace sekimori::enip
