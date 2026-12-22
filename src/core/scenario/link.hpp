#pragma once
// Values of the built-in server that follow another value: when a coil turns on, a register is set,
// counts up, ... Works on any protocol's memory (protocol::Memory), whoever changes the source:
// a client, the UI, a simulate rule or another link.
#include <cstdint>
#include <list>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include <asio.hpp>
#include <nlohmann/json.hpp>

#include "../fault.hpp"
#include "../protocol/memory.hpp"
#include "simulate.hpp"

namespace sekimori::scenario {

enum class LinkWhen {
  // The source value (from, from_address, from_bit):
  Change,     // gets another value
  On,         // from 0 to not 0
  Off,        // from not 0 to 0
  Equals,     // becomes `from_value`
  Not,        // was `from_value` and becomes another
  Above,      // becomes more than `from_value`
  Below,      // becomes less than `from_value`
  Increase,   // gets a larger value
  Decrease,   // gets a smaller value
  Write,      // is written, also with the same value
  Unchanged,  // has not changed for for_ms
  // The clients and the server:
  Request,     // a client's request that touches the source was carried out
  Connect,     // a client connected
  Disconnect,  // a client's connection closed
  Start,       // the server started
};

enum class LinkAction {
  Set,     // `value`
  Copy,    // the source's value
  Change,  // as a simulate rule does in one tick (`change.action`)
};

struct LinkRule {
  LinkWhen when = LinkWhen::Change;
  std::string from = "coils";
  std::uint32_t from_address = 0;
  std::optional<int> from_bit;  // only this bit of the source (0: the lowest)
  nlohmann::json from_value;    // Equals, Not, Above, Below
  int for_ms = 0;               // On, Off, Equals, Not, Above, Below: only after it stayed so this long
  bool any_request = false;     // Request: no `from`, every request
  std::optional<std::uint32_t> function;  // Request: only this function
  LinkAction action = LinkAction::Set;
  nlohmann::json value;    // Set
  std::optional<int> bit;  // change only this bit of the target (Set, Copy, Toggle)
  int delay_ms = 0;
  SimRule change;  // the addresses that change, how, and `if` (looked at when the rule is triggered)
};

std::optional<LinkWhen> parse_link_when(const std::string& text);
std::string link_when_names();  // "change, on, off, ..."
// What a trigger takes: a source value at all, `from_value`, `for_ms`, `from_bit`.
bool link_has_source(const LinkRule& r);
bool link_takes_value(LinkWhen when);
bool link_takes_for(LinkWhen when);
bool link_takes_bit(LinkWhen when);
// Checks a rule against its two areas. Returns an error, or "".
std::string check_link_rule(const LinkRule& r, const protocol::AreaInfo& from, const protocol::AreaInfo& to);

// Applies the rules, in order, as part of each write that changes a source: a client that got the
// answer to its write reads the linked values already changed. A rule with a delay runs later on the
// io_context, once for each time it was triggered; Copy writes the value the source had then.
// A Request rule runs after the request, so a client reads the value from before; its answer does not
// wait for the rule.
// A rule does not start itself again while it runs, so links in a circle end (unless one has a delay).
class Linker : public std::enable_shared_from_this<Linker> {
 public:
  // Rules whose area is missing are left out (check them first: check_link_rule).
  static std::shared_ptr<Linker> create(asio::io_context& io, const std::shared_ptr<protocol::Memory>& memory,
                                        const std::vector<LinkRule>& rules);
  // The server runs: Start rules act and Unchanged ones begin to count.
  void start();
  // From the server, on the io_context's thread. The memory's mutex may be held in on_request.
  void on_request(const FaultRequest& request);
  void on_connection(bool connected);
  // Stops following the memory and drops what is delayed. Call before the io_context goes away.
  void stop();

 private:
  struct Link {
    LinkRule rule;
    std::size_t from = 0, to = 0;
    std::uint64_t runs = 0;
    bool running = false;
    std::unique_ptr<asio::steady_timer> hold;  // waiting for for_ms
    std::uint64_t held = 0;                    // which wait it is
  };
  // What Copy writes: the source when the rule was triggered.
  struct Source {
    bool real = false;
    double number = 0;
    std::int64_t integer = 0;
  };
  Linker(asio::io_context& io, const std::shared_ptr<protocol::Memory>& memory) : io_(io), memory_(memory) {}
  // These hold the memory's mutex.
  void on_write(protocol::Memory& memory, const protocol::MemoryChange& change);
  void trigger(protocol::Memory& memory, Link& link);  // with the source as it is now
  void hold(Link& link);
  void drop_hold(Link& link);
  void run(protocol::Memory& memory, Link& link, const Source& source);
  void run_later(Link& link, const Source& source);

  asio::io_context& io_;
  std::weak_ptr<protocol::Memory> memory_;  // the memory holds this object
  std::vector<Link> links_;
  std::list<asio::steady_timer> delayed_;
  std::mt19937 rng_{std::random_device{}()};
};

}  // namespace sekimori::scenario
