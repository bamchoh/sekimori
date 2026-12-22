#pragma once
// Values of the built-in server that change by themselves: a counter that counts up,
// a bit that blinks, a random reading. Each rule changes its addresses every every_ms.
// Works on any protocol's memory (protocol::Memory): an area and an index in it.
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include <asio.hpp>

#include "../protocol/memory.hpp"
#include "condition.hpp"

namespace sekimori::scenario {

enum class SimAction {
  Increment,  // value + step; past max goes back to min (or stays at max, wrap: false)
  Decrement,  // value - step; below min goes to max (or stays at min)
  Toggle,     // min <-> max (a coil: off <-> on)
  Random,     // a random value min..max
  Sequence,   // the next of `values`, round and round
};

std::optional<SimAction> parse_sim_action(const std::string& text);
const char* sim_action_name(SimAction action);

struct SimRule {
  std::string area = "holding_registers";
  std::uint32_t address = 0;
  std::uint32_t count = 1;  // consecutive addresses, each changed the same way
  int every_ms = 1000;
  SimAction action = SimAction::Increment;
  double step = 1;
  std::optional<double> min, max;  // default: see sim_min / sim_max
  bool wrap = true;
  std::vector<double> values;  // Sequence
  std::optional<Condition> only_if;  // a tick while it does not hold changes nothing
};

// The range a rule works in on an area of this type: by default 0..1 (BOOL), 0..the type's
// maximum (integers), 0..100 (REAL, LREAL). A negative min on an unsigned type means its
// values are read as signed (a register holding -10..10).
double sim_min(const SimRule& r, protocol::ValueType type);
double sim_max(const SimRule& r, protocol::ValueType type);
// Checks a rule against the area it changes. Returns an error that starts with `key` (the YAML key
// the rule is under), or "".
std::string check_sim_rule(const SimRule& r, const protocol::AreaInfo& area, const std::string& key = "simulate");

// Applies one tick of a rule to an area. `index` counts the ticks (Sequence uses it).
// The caller holds memory.mutex().
void apply_sim_rule(protocol::Memory& memory, std::size_t area, const SimRule& rule, std::uint64_t index,
                    std::mt19937& rng);

// Runs the rules on an io_context (its thread) until stop() or destruction.
class Simulator : public std::enable_shared_from_this<Simulator> {
 public:
  // Rules whose area is missing are left out (check them first: check_sim_rule).
  static std::shared_ptr<Simulator> create(asio::io_context& io, std::shared_ptr<protocol::Memory> memory,
                                           std::vector<SimRule> rules);
  void start();
  void stop();  // call on the io_context's thread

 private:
  struct Running {
    SimRule rule;
    std::size_t area = 0;
    std::unique_ptr<asio::steady_timer> timer;
    std::chrono::steady_clock::time_point next;
    std::uint64_t ticks = 0;
  };
  Simulator(asio::io_context& io, std::shared_ptr<protocol::Memory> memory, std::vector<SimRule> rules);
  void schedule(std::size_t i);

  asio::io_context& io_;
  std::shared_ptr<protocol::Memory> store_;
  std::vector<Running> rules_;
  std::mt19937 rng_{std::random_device{}()};
  bool stopped_ = false;
};

}  // namespace sekimori::scenario
