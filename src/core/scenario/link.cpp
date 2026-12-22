#include "link.hpp"

#include <bit>
#include <chrono>

#include "../i18n.hpp"

namespace sekimori::scenario {

using protocol::ValueType;

namespace {

bool bit_of(std::int64_t value, int bit) { return ((static_cast<std::uint64_t>(value) >> bit) & 1) != 0; }

// The stored form of a value that fits the type (see check_link_rule).
std::int64_t stored(ValueType type, const nlohmann::json& value) {
  protocol::Memory one({{"", type, 1}});
  one.set_json(0, 0, value);
  return protocol::is_real(type) ? std::bit_cast<std::int64_t>(one.get_real(0, 0)) : one.get(0, 0);
}

bool triggers(const LinkRule& r, ValueType type, const protocol::MemoryChange& c) {
  if (r.when == LinkWhen::Equals) return c.after == stored(type, r.from_value);
  auto on = [&](std::int64_t v) {
    if (r.from_bit) return bit_of(v, *r.from_bit);
    return protocol::is_real(type) ? std::bit_cast<double>(v) != 0 : v != 0;
  };
  const bool before = on(c.before), after = on(c.after);
  switch (r.when) {
    case LinkWhen::On: return !before && after;
    case LinkWhen::Off: return before && !after;
    default: return !r.from_bit || before != after;
  }
}

std::string check_bit(int bit, const protocol::AreaInfo& a) {
  const int bits = protocol::value_bits(a.type);
  if (bits == 1 || protocol::is_real(a.type)) {
    return tr("links: {0} is {1}; it has no bits to pick", a.name, protocol::value_type_name(a.type));
  }
  if (bit >= bits) return tr("links: {0} is {1}; its bits are 0..{2}", a.name, protocol::value_type_name(a.type), bits - 1);
  return "";
}

}  // namespace

std::optional<LinkWhen> parse_link_when(const std::string& text) {
  if (text == "change") return LinkWhen::Change;
  if (text == "on") return LinkWhen::On;
  if (text == "off") return LinkWhen::Off;
  if (text == "equals") return LinkWhen::Equals;
  return std::nullopt;
}

std::string check_link_rule(const LinkRule& r, const protocol::AreaInfo& from, const protocol::AreaInfo& to) {
  if (r.from_address >= from.size) {
    return tr("links: {0} has {1} values; {2} is past its end", from.name, from.size, r.from_address);
  }
  if (r.from_bit) {
    if (std::string err = check_bit(*r.from_bit, from); !err.empty()) return err;
  }
  if (r.bit) {
    if (std::string err = check_bit(*r.bit, to); !err.empty()) return err;
  }
  if (r.when == LinkWhen::Equals) {
    protocol::Memory one({{from.name, from.type, 1}});
    if (std::string err = one.set_json(0, 0, r.from_value); !err.empty()) return err;
  }
  if (r.action == LinkAction::Set) {
    protocol::Memory one({{to.name, r.bit ? ValueType::Bool : to.type, 1}});
    if (std::string err = one.set_json(0, 0, r.value); !err.empty()) return err;
  }
  return check_sim_rule(r.change, to, "links");
}

std::shared_ptr<Linker> Linker::create(asio::io_context& io, const std::shared_ptr<protocol::Memory>& memory,
                                       const std::vector<LinkRule>& rules) {
  std::shared_ptr<Linker> self(new Linker(io, memory));
  for (const auto& r : rules) {
    const int from = memory->find(r.from), to = memory->find(r.change.area);
    if (from < 0 || to < 0) continue;
    self->links_.push_back({r, static_cast<std::size_t>(from), static_cast<std::size_t>(to), 0, false});
  }
  std::lock_guard lock(memory->mutex());
  // The memory owns the function, so it may keep a plain pointer to the memory.
  memory->set_on_change([self, mem = memory.get()](const protocol::MemoryChange& c) { self->on_change(*mem, c); });
  return self;
}

void Linker::stop() {
  auto memory = memory_.lock();
  if (!memory) return;
  auto self = shared_from_this();  // the memory may hold the last reference
  std::lock_guard lock(memory->mutex());
  memory->set_on_change(nullptr);
  delayed_.clear();  // cancels the timers
}

void Linker::on_change(protocol::Memory& mem, const protocol::MemoryChange& c) {
  const ValueType type = mem.areas()[c.area].type;
  for (auto& l : links_) {
    if (l.running || l.from != c.area || l.rule.from_address != c.index || !triggers(l.rule, type, c)) continue;
    Source s;
    s.real = protocol::is_real(type);
    if (s.real) s.number = std::bit_cast<double>(c.after);
    else s.integer = l.rule.from_bit ? bit_of(c.after, *l.rule.from_bit) : c.after;
    if (l.rule.delay_ms > 0) run_later(l, s);
    else run(mem, l, s);
  }
}

void Linker::run_later(Link& link, const Source& source) {
  delayed_.emplace_back(io_, std::chrono::milliseconds(link.rule.delay_ms));
  auto timer = std::prev(delayed_.end());
  timer->async_wait([self = shared_from_this(), &link, source, timer](const std::error_code& ec) {
    if (ec) return;
    auto memory = self->memory_.lock();
    if (!memory) return;
    std::lock_guard lock(memory->mutex());
    if (self->delayed_.empty()) return;  // stopped after the timer had expired
    self->delayed_.erase(timer);
    self->run(*memory, link, source);
  });
}

void Linker::run(protocol::Memory& mem, Link& l, const Source& source) {
  const LinkRule& r = l.rule;
  l.running = true;
  if (r.action == LinkAction::Change && !r.bit) {
    apply_sim_rule(mem, l.to, r.change, l.runs++, rng_);
    l.running = false;
    return;
  }
  for (std::uint32_t k = 0; k < r.change.count; ++k) {
    const std::size_t a = static_cast<std::size_t>(r.change.address) + k;
    if (r.bit) {
      const std::uint64_t mask = std::uint64_t{1} << *r.bit;
      const auto word = static_cast<std::uint64_t>(mem.get(l.to, a));
      bool on = (word & mask) == 0;  // toggle
      if (r.action == LinkAction::Set) on = stored(ValueType::Bool, r.value) != 0;
      if (r.action == LinkAction::Copy) on = source.real ? source.number != 0 : source.integer != 0;
      mem.set(l.to, a, static_cast<std::int64_t>(on ? word | mask : word & ~mask));
    } else if (r.action == LinkAction::Set) {
      mem.set_json(l.to, a, r.value);
    } else if (source.real) {
      mem.set_real(l.to, a, source.number);
    } else {
      mem.set(l.to, a, source.integer);
    }
  }
  l.running = false;
}

}  // namespace sekimori::scenario
