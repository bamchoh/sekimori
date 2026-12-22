#pragma once
// The interface every protocol implements. Everything else (scenarios and their verdicts, the
// built-in server's listeners, data, simulate and faults, the HTTP API and the UI) uses
// only this, so a new protocol is one class plus one line in the registry (protocol.cpp).
// docs/adding-a-protocol.md walks through it.
//
// What the common parts do, and what a protocol does:
//
//   common                                         protocol
//   ---------------------------------------------  ---------------------------------------------
//   opens channels: TCP / UDP / serial / built-in  cuts frames, encodes and decodes messages
//   listens where the server file says             sessions, handshakes (RegisterSession, ...)
//   holds the values (Memory)                      says which areas there are (fixed or declared)
//   reads scenario keys: name, target, steps, ...  reads its own keys (unit, tags, a step's request)
//   judges a step: status, code, values, time      fills in a Result
//   picks the fault rule for a request             changes the response for its own faults
//   applies the byte-level faults (send_faulted)   (exception, wrong id, bad checksum, ...)
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <asio.hpp>
#include <nlohmann/json.hpp>

#include "../bytes.hpp"
#include "../fault.hpp"
#include "../log.hpp"
#include "../transport/channel.hpp"
#include "memory.hpp"

namespace YAML {
class Node;
}

namespace sekimori::protocol {

// How a client request ended. See README.md "How the client ends a request".
enum class Status { Ok, Exception, Timeout, Error };
const char* status_name(Status s);
std::optional<Status> parse_status(const std::string& text);

struct Result {
  Status status = Status::Error;
  std::string message;
  std::uint32_t exc_code = 0;  // the protocol's error code (Modbus exception code, CIP general status)
  nlohmann::json values = nlohmann::json::array();  // numbers read (empty for writes)
  Bytes request;   // the bytes sent
  Bytes response;  // the bytes received (empty if none)
  double elapsed_ms = 0;
};

// What a protocol read from YAML. Each protocol derives its own and casts back.
struct Options {
  virtual ~Options() = default;
};
using OptionsPtr = std::shared_ptr<const Options>;

struct Request {
  virtual ~Request() = default;
};
using RequestPtr = std::shared_ptr<const Request>;

// A channel besides the main one. EtherNet/IP, for example, adds implicit I/O on UDP 2222.
struct ChannelSpec {
  std::string role;  // the protocol's name for it; the main channel's role is "main"
  std::string type;  // tcp | udp
  std::uint16_t port = 0;  // a listener's 0: the main endpoint's port
  // A listener the server can do without: when the port cannot be opened, that is logged and the
  // server starts all the same.
  bool optional = false;
};

// Opens one of the client's extra channels: at the target's host (or to the built-in server).
using OpenChannel =
    std::function<void(const ChannelSpec&, std::function<void(transport::ChannelPtr, const std::string& error)>)>;

class Client {
 public:
  virtual ~Client() = default;
  // One request; done runs on the io_context's thread, exactly once.
  virtual void request(const RequestPtr& request, std::function<void(Result)> done) = 0;
  virtual void close() = 0;
  virtual void set_log(LogSink sink) = 0;
};

struct ClientSettings {
  OptionsPtr options;  // from parse_client_options
  int timeout_ms = 1000;
  OpenChannel open_channel;  // for extra channels
};

class Server {
 public:
  virtual ~Server() = default;
  // A connection, a UDP peer or a serial port to answer on. role: "main" or a ChannelSpec role.
  virtual void attach(transport::ChannelPtr channel, const std::string& role) = 0;
  // Closes every attached channel.
  virtual void stop() = 0;
  virtual void set_log(LogSink sink) = 0;
};

// Opens a channel from one of the server's UDP listeners (named by its role, as in
// extra_listeners) to host:port, for a protocol that sends first: EtherNet/IP sends its I/O data
// to the scanner. The channel is attached to the server as that role before this returns (or is
// the one already attached for that address). nullptr and an error when there is no such listener.
using OpenPeer = std::function<transport::ChannelPtr(const std::string& role, const std::string& host,
                                                     std::uint16_t port, std::string& error)>;

struct ServerSettings {
  OptionsPtr options;                     // from parse_server_options
  std::shared_ptr<Memory> memory;         // laid out as areas() said
  std::shared_ptr<FaultInjector> faults;  // select() a rule per request, then apply it
  OpenPeer open_peer;                     // may be empty (the built-in target of a scenario)
  std::function<void(bool connected)> on_connection;  // a main channel came / went; may be empty
};

// A protocol key the form shows as a field (GET /api/protocols tells the UI). Keys without one
// (lists and maps such as tags) are written in the YAML or have an editor of their own.
// Labels are made with tr() when the fields are asked for, so they follow the request's language.
struct KeyField {
  enum class Kind { Number, Choice, Switch, Text };
  std::string name;
  Kind kind = Kind::Number;
  std::string label;
  std::string hint;  // Number / Text: shown in the empty box (the default, or "any")
  std::vector<std::pair<std::string, std::string>> choices;  // Choice: value, label; the first is the default
  std::int64_t min = 0, max = 0;  // Number (min == max: no limit)
  bool on = false;                // Switch: the value when the key is left out
};

KeyField number_field(std::string name, std::string label, std::int64_t min, std::int64_t max, std::string hint);
KeyField choice_field(std::string name, std::string label, std::vector<std::pair<std::string, std::string>> choices);
KeyField switch_field(std::string name, std::string label, bool on);
KeyField text_field(std::string name, std::string label, std::string hint);

// How the UI shows the values: by address in a few big areas, or as a list of named tags.
enum class AddressStyle { Registers, Tags };

class Protocol {
 public:
  virtual ~Protocol() = default;

  virtual std::string name() const = 0;   // the YAML name: "modbus-tcp"
  virtual std::string title() const = 0;  // for people: "Modbus TCP"
  virtual std::uint16_t default_port() const = 0;
  virtual AddressStyle address_style() const = 0;
  // The channels the protocol runs over ("tcp", "udp", "serial"), the usual one first: the UI
  // offers only these and picks the first for a new server; a server or target on another is
  // refused. A scenario's built-in target is always allowed.
  virtual std::vector<std::string> transports() const { return {"tcp", "udp", "serial"}; }

  // Keys the protocol adds at the top of a scenario (client side) and in a server section,
  // and reading them. A missing key takes the protocol's default.
  virtual std::vector<std::string> client_keys() const { return {}; }
  virtual std::vector<std::string> server_keys() const { return {}; }
  // The keys above that the form shows as fields, in the order shown. Only keys in the lists above.
  virtual std::vector<KeyField> client_fields() const { return {}; }
  virtual std::vector<KeyField> server_fields() const { return {}; }
  virtual OptionsPtr parse_client_options(const YAML::Node& scenario) const = 0;
  virtual OptionsPtr parse_server_options(const YAML::Node& server) const = 0;

  // The server's values: fixed (Modbus) or declared in the server options (tags).
  virtual std::vector<AreaInfo> areas(const Options& server_options) const = 0;
  // Names for people (tr()) beside the YAML names of areas and functions: "Holding registers",
  // "Data register". Empty: the UI shows the YAML name only.
  virtual std::string area_title(const std::string&) const { return {}; }
  virtual std::string function_title(const std::string&) const { return {}; }
  // Channels the server listens on besides the main endpoint, at the same host.
  virtual std::vector<ChannelSpec> extra_listeners(const Options&) const { return {}; }

  // A step's `request:`. Throws ConfigError (yaml_util::fail) with the line.
  // request_form: which form the UI shows for it ("modbus"); "yaml" (the default) is a text box.
  virtual RequestPtr parse_request(const YAML::Node& request, const Options& client_options) const = 0;
  virtual std::string request_form() const { return "yaml"; }

  // Fault rules: `function:` names a command (Modbus function code, CIP service, ...).
  virtual std::optional<std::uint32_t> parse_function(const std::string& text) const = 0;
  virtual std::vector<std::string> function_names() const = 0;  // for the UI's choices
  virtual std::string function_name(std::uint32_t code) const { return std::to_string(code); }
  // Byte-level actions are common (is_common_fault_action); the rest only where the protocol says.
  virtual bool supports(FaultAction action) const { return is_common_fault_action(action); }

  virtual std::shared_ptr<Server> create_server(asio::io_context& io, ServerSettings settings) const = 0;
  // main is open (TCP connected, UDP or serial opened, or the built-in server's loopback end).
  virtual std::shared_ptr<Client> create_client(asio::io_context& io, transport::ChannelPtr main,
                                                ClientSettings settings) const = 0;

  // For the UI: name, title, style, functions, fault actions, keys, request form, and the
  // areas of a server with no options of its own (the fixed areas of a register protocol).
  nlohmann::json describe() const;
};

// All protocols, in the order the UI lists them. modbus-tcp first (the default).
const std::vector<const Protocol*>& protocols();
const Protocol* find(const std::string& name);
const Protocol& default_protocol();
// "modbus-tcp, modbus-rtu" for messages.
std::string protocol_names();
// Adds a protocol (tests add their own). Not thread-safe: call before using the registry elsewhere.
void add_protocol(std::shared_ptr<const Protocol> protocol);

// The byte-level part of a fault rule, for a protocol server's response: delay, no_response,
// corrupt, truncate, garbage, duplicate, split, disconnect, close_after_reply. A protocol applies
// its own actions to the response first, then calls this. Without a rule it just sends.
void send_faulted(asio::io_context& io, const transport::ChannelPtr& channel, Bytes bytes,
                  const std::optional<FaultRule>& rule);

}  // namespace sekimori::protocol
