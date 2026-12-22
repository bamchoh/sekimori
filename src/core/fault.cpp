#include "fault.hpp"

#include <array>
#include <utility>

namespace sekimori {

namespace {
constexpr std::array<std::pair<FaultAction, const char*>, 14> kActions{{
    {FaultAction::Delay, "delay"},
    {FaultAction::NoResponse, "no_response"},
    {FaultAction::Exception, "exception"},
    {FaultAction::Corrupt, "corrupt"},
    {FaultAction::Truncate, "truncate"},
    {FaultAction::BadChecksum, "bad_checksum"},
    {FaultAction::WrongTransactionId, "wrong_transaction_id"},
    {FaultAction::WrongUnit, "wrong_unit"},
    {FaultAction::WrongFunction, "wrong_function"},
    {FaultAction::Garbage, "garbage"},
    {FaultAction::Duplicate, "duplicate"},
    {FaultAction::Split, "split"},
    {FaultAction::Disconnect, "disconnect"},
    {FaultAction::CloseAfterReply, "close_after_reply"},
}};
}  // namespace

std::optional<FaultAction> parse_fault_action(const std::string& text) {
  for (const auto& [a, name] : kActions) {
    if (text == name) return a;
  }
  return std::nullopt;
}

const std::vector<FaultAction>& all_fault_actions() {
  static const std::vector<FaultAction> all = [] {
    std::vector<FaultAction> v;
    for (const auto& [a, name] : kActions) v.push_back(a);
    return v;
  }();
  return all;
}

bool is_common_fault_action(FaultAction a) {
  switch (a) {
    case FaultAction::Exception:
    case FaultAction::BadChecksum:
    case FaultAction::WrongTransactionId:
    case FaultAction::WrongUnit:
    case FaultAction::WrongFunction:
      return false;
    default:
      return true;
  }
}

const char* fault_action_name(FaultAction action) {
  for (const auto& [a, name] : kActions) {
    if (a == action) return name;
  }
  return "?";
}

void FaultInjector::set_rules(std::vector<FaultRule> rules) {
  std::lock_guard lock(mutex_);
  rules_.clear();
  for (auto& r : rules) rules_.push_back({std::move(r), 0, 0});
}

std::vector<FaultRule> FaultInjector::rules() const {
  std::lock_guard lock(mutex_);
  std::vector<FaultRule> out;
  for (const auto& s : rules_) out.push_back(s.rule);
  return out;
}

void FaultInjector::seed(std::uint32_t s) {
  std::lock_guard lock(mutex_);
  rng_.seed(s);
}

bool fault_matches(const FaultRule& r, const FaultRequest& q) {
  if (r.function && *r.function != q.function) return false;
  if (r.unit && *r.unit != q.unit) return false;
  if (r.area && *r.area != q.area) return false;
  if (r.first) {
    if (!q.address) return false;
    std::uint64_t start = *q.address;
    std::uint64_t end = start + (q.count == 0 ? 1 : q.count) - 1;
    std::uint64_t last = r.last ? *r.last : *r.first;
    if (end < *r.first || start > last) return false;
  }
  return true;
}

std::optional<FaultRule> FaultInjector::select(const FaultRequest& request) {
  if (on_request_) on_request_(request);
  std::lock_guard lock(mutex_);
  for (auto& s : rules_) {
    if (!fault_matches(s.rule, request)) continue;
    ++s.matched;
    if (s.matched <= s.rule.skip) continue;
    if (s.rule.count >= 0 && s.applied >= s.rule.count) continue;
    if (s.rule.probability < 1.0) {
      std::uniform_real_distribution<double> dist(0.0, 1.0);
      if (dist(rng_) >= s.rule.probability) continue;
    }
    ++s.applied;
    return s.rule;
  }
  return std::nullopt;
}

Bytes corrupt_bytes(Bytes data, int offset, std::uint8_t xor_mask) {
  if (data.empty()) return data;
  long n = static_cast<long>(data.size());
  long i = offset < 0 ? n + offset : offset;
  if (i < 0) i = 0;
  if (i >= n) i = n - 1;
  data[static_cast<std::size_t>(i)] ^= xor_mask;
  return data;
}

Bytes truncate_bytes(Bytes data, int length) {
  std::size_t keep = length < 0 ? (data.empty() ? 0 : data.size() - 1) : static_cast<std::size_t>(length);
  if (keep < data.size()) data.resize(keep);
  return data;
}

}  // namespace sekimori
