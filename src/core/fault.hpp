#pragma once
// Fault injection: rules that make a server misbehave on purpose, so a client's
// handling of timeouts and errors can be tested.
//
// A rule matches requests (by function, unit, area and address, whatever the protocol calls them),
// and for the
// matches it selects (skip / count / probability) it changes the response.
// Only the first rule that selects a request applies.
//
// Byte-level actions work the same for every protocol (protocol::send_faulted). The others change
// the content and are done by each protocol that supports them (Protocol::supports).
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "bytes.hpp"

namespace sekimori {

enum class FaultAction {
  Delay,               // answer normally, after delay_ms
  NoResponse,          // do not answer
  Exception,           // protocol: answer with error code exc_code (YAML: exception_code) instead
  Corrupt,             // XOR one byte of the response with xor_mask
  Truncate,            // send only the first `length` bytes
  BadChecksum,         // protocol: a wrong checksum or length field (Modbus RTU: CRC, TCP: MBAP length)
  WrongTransactionId,  // protocol: the id that pairs a response with its request + 1
  WrongUnit,           // protocol: unit / station + 1
  WrongFunction,       // protocol: a different function / service in the response
  Garbage,             // send `data` instead of the response
  Duplicate,           // send the response twice
  Split,               // send the first split_at bytes, wait split_delay_ms, send the rest
  Disconnect,          // close the connection instead of answering
  CloseAfterReply,     // answer, then close the connection
};

std::optional<FaultAction> parse_fault_action(const std::string& text);
const char* fault_action_name(FaultAction action);
const std::vector<FaultAction>& all_fault_actions();
// Done by protocol::send_faulted for every protocol.
bool is_common_fault_action(FaultAction action);

struct FaultRule {
  FaultAction action = FaultAction::Delay;
  // Which requests (unset = any).
  std::optional<std::uint32_t> function;
  std::optional<std::uint32_t> unit;
  std::optional<std::string> area;     // a memory area or tag name
  std::optional<std::uint32_t> first;  // addresses first..last: a request touching any of them
  std::optional<std::uint32_t> last;
  // Which of the matching requests: skip the first `skip`, then apply to `count` (-1 = all),
  // each with `probability`.
  int skip = 0;
  int count = -1;
  double probability = 1.0;
  // Parameters.
  int delay_ms = 0;  // for every action: wait this long before acting
  std::uint32_t exc_code = 0x04;
  int offset = -1;   // Corrupt: byte index, negative counts from the end
  std::uint8_t xor_mask = 0xFF;
  int length = -1;   // Truncate: bytes to keep (-1 = all but the last)
  Bytes data;        // Garbage
  int split_at = 1;
  int split_delay_ms = 50;
};

// What a server tells the injector about a request. A protocol fills in area and address when
// the request reads or writes values; a rule with area / addresses never matches one without.
struct FaultRequest {
  std::uint32_t function = 0;
  std::optional<std::uint32_t> unit;
  std::string area;
  std::optional<std::uint32_t> address;
  std::uint32_t count = 1;
};

bool fault_matches(const FaultRule& rule, const FaultRequest& request);

class FaultInjector {
 public:
  void set_rules(std::vector<FaultRule> rules);
  void clear() { set_rules({}); }
  std::vector<FaultRule> rules() const;
  void seed(std::uint32_t s);

  // Called with every request the server asks a rule for, after it was carried out. Set it before
  // the server runs.
  void set_on_request(std::function<void(const FaultRequest&)> on_request) { on_request_ = std::move(on_request); }

  // The rule to apply to a request, if any. Counts the match.
  std::optional<FaultRule> select(const FaultRequest& request);
  std::optional<FaultRule> select(std::uint32_t function, std::optional<std::uint32_t> unit = std::nullopt) {
    return select(FaultRequest{function, unit, {}, std::nullopt, 1});
  }

 private:
  struct State {
    FaultRule rule;
    int matched = 0;
    int applied = 0;
  };
  std::function<void(const FaultRequest&)> on_request_;
  mutable std::mutex mutex_;
  std::vector<State> rules_;
  std::mt19937 rng_{std::random_device{}()};
};

// Byte-level actions shared by protocols.
Bytes corrupt_bytes(Bytes data, int offset, std::uint8_t xor_mask);
Bytes truncate_bytes(Bytes data, int length);

}  // namespace sekimori
