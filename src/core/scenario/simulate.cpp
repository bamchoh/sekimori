#include "simulate.hpp"

namespace sekimori::scenario {

namespace {
constexpr const char* kNames[] = {"increment", "decrement", "toggle", "random", "sequence"};

bool is_bits(const std::string& area) { return area == "coils" || area == "discrete_inputs"; }
}  // namespace

std::optional<SimAction> parse_sim_action(const std::string& text) {
  for (int i = 0; i < 5; ++i) {
    if (text == kNames[i]) return static_cast<SimAction>(i);
  }
  return std::nullopt;
}

const char* sim_action_name(SimAction action) { return kNames[static_cast<int>(action)]; }

long long sim_min(const SimRule& r) { return r.min.value_or(0); }
long long sim_max(const SimRule& r) { return r.max.value_or(is_bits(r.area) ? 1 : 65535); }

void apply_sim_rule(modbus::DataStore& store, const SimRule& r, std::uint64_t index, std::mt19937& rng) {
  const long long lo = sim_min(r), hi = sim_max(r);
  const bool bits = is_bits(r.area);
  std::vector<bool>* bit_area = r.area == "coils" ? &store.coils : r.area == "discrete_inputs" ? &store.discrete_inputs : nullptr;
  std::vector<std::uint16_t>* word_area = r.area == "holding_registers" ? &store.holding_registers
                                         : r.area == "input_registers"  ? &store.input_registers
                                                                        : nullptr;
  if (!bit_area && !word_area) return;
  std::lock_guard lock(store.mutex());
  for (std::uint32_t k = 0; k < r.count; ++k) {
    std::size_t a = static_cast<std::size_t>(r.address) + k;
    if (a > 65535) break;
    long long v;
    if (bits) v = (*bit_area)[a] ? 1 : 0;
    else v = lo < 0 ? static_cast<std::int16_t>((*word_area)[a]) : (*word_area)[a];

    switch (r.action) {
      case SimAction::Increment:
        v += r.step;
        if (v > hi || v < lo) v = r.wrap ? lo : hi;
        break;
      case SimAction::Decrement:
        v -= r.step;
        if (v < lo || v > hi) v = r.wrap ? hi : lo;
        break;
      case SimAction::Toggle:
        v = v == hi ? lo : hi;
        break;
      case SimAction::Random:
        v = std::uniform_int_distribution<long long>(lo, hi)(rng);
        break;
      case SimAction::Sequence:
        if (r.values.empty()) continue;
        v = r.values[index % r.values.size()];
        break;
    }
    if (bits) (*bit_area)[a] = v != 0;
    else (*word_area)[a] = static_cast<std::uint16_t>(v);
  }
}

Simulator::Simulator(asio::io_context& io, std::shared_ptr<modbus::DataStore> store, std::vector<SimRule> rules)
    : io_(io), store_(std::move(store)) {
  for (auto& r : rules) rules_.push_back(Running{std::move(r), std::make_unique<asio::steady_timer>(io), {}, 0});
}

std::shared_ptr<Simulator> Simulator::create(asio::io_context& io, std::shared_ptr<modbus::DataStore> store,
                                             std::vector<SimRule> rules) {
  return std::shared_ptr<Simulator>(new Simulator(io, std::move(store), std::move(rules)));
}

void Simulator::start() {
  auto now = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < rules_.size(); ++i) {
    rules_[i].next = now + std::chrono::milliseconds(rules_[i].rule.every_ms);
    schedule(i);
  }
}

void Simulator::stop() {
  stopped_ = true;
  for (auto& r : rules_) r.timer->cancel();
}

void Simulator::schedule(std::size_t i) {
  auto& r = rules_[i];
  r.timer->expires_at(r.next);
  r.timer->async_wait([self = shared_from_this(), i](const std::error_code& ec) {
    if (ec || self->stopped_) return;
    auto& run = self->rules_[i];
    apply_sim_rule(*self->store_, run.rule, run.ticks++, self->rng_);
    // Keep the pace: the next tick is counted from the planned time, not from now,
    // but never schedule in the past after a stall.
    auto now = std::chrono::steady_clock::now();
    run.next += std::chrono::milliseconds(run.rule.every_ms);
    if (run.next < now) run.next = now + std::chrono::milliseconds(run.rule.every_ms);
    self->schedule(i);
  });
}

}  // namespace sekimori::scenario
