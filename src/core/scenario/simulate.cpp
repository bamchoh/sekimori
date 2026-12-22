#include "simulate.hpp"

#include <cmath>

#include "../i18n.hpp"

namespace sekimori::scenario {

using protocol::ValueType;

namespace {
constexpr const char* kNames[] = {"increment", "decrement", "toggle", "random", "sequence"};

// The range of an integer type: [lo, hi]. For an unsigned type read as signed, the signed range.
void type_range(ValueType t, bool signed_view, double& lo, double& hi) {
  int bits = protocol::value_bits(t);
  if (protocol::is_real(t)) {
    hi = t == ValueType::Real ? 3.4028234e38 : 1.7976931348623157e308;
    lo = -hi;
  } else if (bits == 1) {
    lo = 0;
    hi = 1;
  } else if (protocol::is_signed(t) || signed_view) {
    hi = std::ldexp(1.0, bits - 1) - 1;
    lo = -hi - 1;
  } else {
    lo = 0;
    hi = std::ldexp(1.0, bits) - 1;
  }
}

bool whole(double v) { return std::floor(v) == v; }
}  // namespace

std::optional<SimAction> parse_sim_action(const std::string& text) {
  for (int i = 0; i < 5; ++i) {
    if (text == kNames[i]) return static_cast<SimAction>(i);
  }
  return std::nullopt;
}

const char* sim_action_name(SimAction action) { return kNames[static_cast<int>(action)]; }

double sim_min(const SimRule& r, ValueType t) {
  (void)t;
  return r.min.value_or(0);
}

double sim_max(const SimRule& r, ValueType t) {
  if (r.max) return *r.max;
  if (protocol::is_real(t)) return 100;
  double lo, hi;
  type_range(t, sim_min(r, t) < 0, lo, hi);
  return hi;
}

std::string check_sim_rule(const SimRule& r, const protocol::AreaInfo& a, const std::string& key) {
  if (static_cast<std::uint64_t>(r.address) + r.count > a.size) {
    return tr("{0}: {1} has {2} values; {3}..{4} is past its end", key, a.name, a.size, r.address, r.address + r.count - 1);
  }
  const ValueType t = a.type;
  const double lo = sim_min(r, t), hi = sim_max(r, t);
  if (lo > hi) return tr("{0}: min must not be more than max", key);
  double tlo, thi;
  type_range(t, lo < 0, tlo, thi);
  if (lo < tlo || hi > thi) {
    return tr("{0}: {1} is {2}; min and max must be {3}..{4}", key, a.name, protocol::value_type_name(t), tlo, thi);
  }
  if (!protocol::is_real(t)) {
    bool ok = whole(lo) && whole(hi) && whole(r.step);
    for (double v : r.values) ok = ok && whole(v);
    if (!ok) return tr("{0}: {1} is {2}; min, max, step and values must be whole numbers", key, a.name, protocol::value_type_name(t));
  }
  for (double v : r.values) {
    if (v < tlo || v > thi) return tr("{0}: {1} does not fit {2}", key, v, protocol::value_type_name(t));
  }
  return "";
}

void apply_sim_rule(protocol::Memory& mem, std::size_t area, const SimRule& r, std::uint64_t index, std::mt19937& rng) {
  const auto& info = mem.areas()[area];
  const ValueType t = info.type;
  const double lo = sim_min(r, t), hi = sim_max(r, t);
  const bool real = protocol::is_real(t);
  const bool signed_view = lo < 0;
  for (std::uint32_t k = 0; k < r.count; ++k) {
    std::size_t a = static_cast<std::size_t>(r.address) + k;
    if (a >= info.size) break;
    double v = real ? mem.get_real(area, a) : static_cast<double>(mem.get(area, a, signed_view));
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
        if (real) {
          v = std::uniform_real_distribution<double>(lo, hi)(rng);
        } else {
          v = static_cast<double>(std::uniform_int_distribution<long long>(static_cast<long long>(lo), static_cast<long long>(hi))(rng));
        }
        break;
      case SimAction::Sequence:
        if (r.values.empty()) continue;
        v = r.values[index % r.values.size()];
        break;
    }
    if (real) mem.set_real(area, a, v);
    else mem.set(area, a, static_cast<std::int64_t>(v));
  }
}

Simulator::Simulator(asio::io_context& io, std::shared_ptr<protocol::Memory> memory, std::vector<SimRule> rules)
    : io_(io), store_(std::move(memory)) {
  for (auto& r : rules) {
    int area = store_->find(r.area);
    if (area < 0) continue;
    rules_.push_back(Running{std::move(r), static_cast<std::size_t>(area), std::make_unique<asio::steady_timer>(io), {}, 0});
  }
}

std::shared_ptr<Simulator> Simulator::create(asio::io_context& io, std::shared_ptr<protocol::Memory> memory,
                                             std::vector<SimRule> rules) {
  return std::shared_ptr<Simulator>(new Simulator(io, std::move(memory), std::move(rules)));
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
    {
      std::lock_guard lock(self->store_->mutex());
      if (!run.rule.only_if || holds(*run.rule.only_if, *self->store_)) {
        apply_sim_rule(*self->store_, run.area, run.rule, run.ticks++, self->rng_);
      }
    }
    // Keep the pace: the next tick is counted from the planned time, not from now,
    // but never schedule in the past after a stall.
    auto now = std::chrono::steady_clock::now();
    run.next += std::chrono::milliseconds(run.rule.every_ms);
    if (run.next < now) run.next = now + std::chrono::milliseconds(run.rule.every_ms);
    self->schedule(i);
  });
}

}  // namespace sekimori::scenario
