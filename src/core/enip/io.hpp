#pragma once
// EtherNet/IP implicit (I/O) messaging, the adapter side: a scanner opens a class 1 connection
// with Forward Open, then both sides send cyclic data over UDP (port 2222).
//
//   Forward Open (transport class 1), connection path:
//       20 04  24 <configuration>  2C <O->T point (output)>  2C <T->O point (input)>
//   I/O packet (one UDP datagram, a common packet format with two items):
//       0x8002 sequenced address: connection id (4), encapsulation sequence number (4)
//       0x00B1 connected data:    CIP sequence count (2), [run/idle header (4): O->T], data
//
// Assemblies (class 4) are declared in the server file and made of tags, so their values are the
// tags' values (the Values tab, `data:`, `simulate:` and fault rules work on them):
//   assemblies: { 100: [Status, Speed], 150: Out, 101: 32 }
// Each is the listed tags' bytes one after another (as Read Tag sends them), or a byte count,
// which declares a tag "Assembly101" of SINT[32].
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <asio.hpp>

#include "../fault.hpp"
#include "../log.hpp"
#include "../protocol/memory.hpp"
#include "../transport/channel.hpp"
#include "cip.hpp"
#include "logix.hpp"

namespace sekimori::enip {

// The fault rules' `function: io`: a T->O packet the server is about to send. The rule's `unit`
// is the input assembly's instance.
inline constexpr std::uint32_t kIoFunction = 0x100;

struct Assembly {
  std::uint32_t instance = 0;
  std::vector<std::string> members;           // tag names, in order
  std::vector<Controller::Target> targets;    // resolved
  std::size_t size = 0;                       // bytes
};

struct IoConfig {
  std::map<std::uint32_t, Assembly> assemblies;
  std::uint32_t input_only = 198;   // the O->T point of an input only connection (heartbeat)
  std::uint32_t listen_only = 199;  // and of a listen only one
  bool run_idle = true;             // O->T data starts with the 32-bit run/idle header
  std::uint16_t port = 2222;
  std::uint32_t multicast = 0xEFC00100;  // 239.192.1.0: the first T->O multicast address
  bool log_packets = false;
  bool enabled() const { return !assemblies.empty(); }
};

// Resolves the members of every assembly to the controller's tags. Returns an error, or "".
std::string resolve_assemblies(IoConfig& io, const Controller& c);
// An assembly's bytes, and writing them back (data may be longer; the rest is ignored).
// Hold the memory's mutex.
Bytes assembly_bytes(const protocol::Memory& m, const Controller& c, const Assembly& a);
void write_assembly(protocol::Memory& m, const Controller& c, const Assembly& a, const Bytes& data);

// Network connection parameters, from the 16-bit (Forward Open) or 32-bit (Large) field.
enum class ConnType { Null = 0, Multicast = 1, PointToPoint = 2, Reserved = 3 };
struct NetParams {
  std::uint32_t size = 0;  // bytes, with the sequence count (and run/idle header)
  bool variable = false;
  ConnType type = ConnType::Null;
  std::uint8_t priority = 0;
};
NetParams parse_net_params(std::uint32_t raw, bool large);
std::uint32_t build_net_params(const NetParams& p, bool large);

struct ForwardOpen {
  bool large = false;
  std::uint8_t tick = 0, timeout_ticks = 0;
  std::uint32_t o_t_id = 0, t_o_id = 0;
  std::uint16_t serial = 0, vendor = 0;
  std::uint32_t originator = 0;
  std::uint8_t multiplier = 0;
  std::uint32_t o_t_rpi = 0, t_o_rpi = 0;  // microseconds
  NetParams o_t, t_o;
  std::uint8_t trigger = 0;  // transport class (low 4 bits), production trigger, direction
  Bytes path;
  int transport_class() const { return trigger & 0x0F; }
};
std::optional<ForwardOpen> parse_forward_open(const Bytes& data, bool large);
Bytes build_forward_open(const ForwardOpen& f);

// The application path of a connection: the configuration instance and the connection points.
struct ConnPath {
  std::optional<std::uint32_t> class_id;
  std::optional<std::uint32_t> config;
  std::vector<std::uint32_t> points;
  Bytes config_data;  // a simple data segment (0x80), if any
};
std::optional<ConnPath> parse_connection_path(const Bytes& path);

struct IoPacket {
  std::uint32_t id = 0;        // connection id
  std::uint32_t sequence = 0;  // encapsulation sequence number
  Bytes data;                  // the 0xB1 item: CIP sequence count, [run/idle], data
};
Bytes build_io_packet(const IoPacket& p);
std::optional<IoPacket> parse_io_packet(const Bytes& datagram);

// A Sockaddr Info item (0x8000 O->T, 0x8001 T->O): big-endian family 2, port, IPv4 address.
Bytes sockaddr_data(std::uint32_t ip, std::uint16_t port);
bool parse_sockaddr(const Bytes& data, std::uint32_t& ip, std::uint16_t& port);
std::string ip_text(std::uint32_t ip);

// The connections a scanner opened, their timers and the data on the I/O port.
// Everything runs on the server's io_context thread.
class Adapter : public std::enable_shared_from_this<Adapter> {
 public:
  struct Hooks {
    std::function<void(LogKind, const std::string& peer, const std::string& text)> log;
    // The fault rule for a request (logged by the hook when one is selected).
    std::function<std::optional<FaultRule>(const FaultRequest&, const std::string& peer)> fault;
    // A channel on the I/O port to host:port (protocol::ServerSettings::open_peer).
    std::function<transport::ChannelPtr(const std::string& host, std::uint16_t port, std::string& error)> open_peer;
  };

  Adapter(asio::io_context& io, std::shared_ptr<const IoConfig> config, std::shared_ptr<const Controller> controller,
          protocol::Memory& memory, Hooks hooks);
  ~Adapter();
  Adapter(const Adapter&) = delete;
  Adapter& operator=(const Adapter&) = delete;

  // A Forward Open of transport class 1. scanner: the host it came from (where T->O goes unless
  // the request says otherwise); items: the request's items after the data item; reply_items
  // gets the reply's (the T->O multicast address).
  MrReply open(const MrRequest& request, const ForwardOpen& fo, const std::string& scanner, const std::string& peer,
               const std::vector<CpfItem>& items, std::vector<CpfItem>& reply_items);
  // A Forward Close: true when it named an I/O connection (then closed).
  bool close(std::uint16_t serial, std::uint16_t vendor, std::uint32_t originator, const std::string& peer);
  // A datagram on the I/O port.
  void receive(const Bytes& datagram, const std::string& peer);
  // The Assembly object (class 4): Get / Set Attribute Single, attribute 3 (data) and 4 (size).
  MrReply assembly_service(const MrRequest& request, const Path& path);
  // Closes every connection, without sending.
  void stop();

  std::size_t connection_count() const { return connections_.size(); }

 private:
  struct Producer;
  struct Connection;

  void produce(const std::shared_ptr<Producer>& p);
  void schedule(const std::shared_ptr<Producer>& p);
  void arm_watchdog(const std::shared_ptr<Connection>& c, std::chrono::microseconds after);
  void drop(const std::shared_ptr<Connection>& c, const std::string& why, LogKind kind);
  void drop_producer(const std::shared_ptr<Producer>& p, const std::string& why);
  void log(LogKind kind, const std::string& peer, const std::string& text) const;
  void hold_timer_resolution(bool on);

  asio::io_context& io_;
  std::shared_ptr<const IoConfig> config_;
  std::shared_ptr<const Controller> controller_;
  protocol::Memory& memory_;
  Hooks hooks_;
  std::vector<std::shared_ptr<Connection>> connections_;
  std::vector<std::shared_ptr<Producer>> producers_;
  std::uint32_t next_id_ = 0x30000001;
  std::uint32_t next_multicast_ = 0;
  std::uint32_t last_unknown_id_ = 0;
  bool timer_resolution_ = false;
};

}  // namespace sekimori::enip
