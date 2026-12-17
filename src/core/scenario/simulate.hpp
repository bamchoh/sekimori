#pragma once
// Values of the built-in server that change by themselves: a counter that counts up,
// a bit that blinks, a random reading. Each rule changes its addresses every every_ms.
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include <asio.hpp>

#include "../modbus/pdu.hpp"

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
  std::uint16_t address = 0;
  std::uint32_t count = 1;  // consecutive addresses, each changed the same way
  int every_ms = 1000;
  SimAction action = SimAction::Increment;
  long long step = 1;
  std::optional<long long> min, max;  // default 0..65535 (registers), 0..1 (bits)
  bool wrap = true;
  std::vector<std::uint16_t> values;  // Sequence
};

// The range a rule works in. A negative min means the registers hold signed values.
long long sim_min(const SimRule& r);
long long sim_max(const SimRule& r);

// Applies one tick of a rule to the store. `index` counts the ticks (Sequence uses it).
void apply_sim_rule(modbus::DataStore& store, const SimRule& rule, std::uint64_t index, std::mt19937& rng);

// Runs the rules on an io_context (its thread) until stop() or destruction.
class Simulator : public std::enable_shared_from_this<Simulator> {
 public:
  static std::shared_ptr<Simulator> create(asio::io_context& io, std::shared_ptr<modbus::DataStore> store,
                                           std::vector<SimRule> rules);
  void start();
  void stop();  // call on the io_context's thread

 private:
  struct Running {
    SimRule rule;
    std::unique_ptr<asio::steady_timer> timer;
    std::chrono::steady_clock::time_point next;
    std::uint64_t ticks = 0;
  };
  Simulator(asio::io_context& io, std::shared_ptr<modbus::DataStore> store, std::vector<SimRule> rules);
  void schedule(std::size_t i);

  asio::io_context& io_;
  std::shared_ptr<modbus::DataStore> store_;
  std::vector<Running> rules_;
  std::mt19937 rng_{std::random_device{}()};
  bool stopped_ = false;
};

}  // namespace sekimori::scenario
