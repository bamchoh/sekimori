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

struct Name {
  LinkWhen when;
  const char* name;
};
constexpr Name kWhens[] = {
    {LinkWhen::Change, "change"},     {LinkWhen::On, "on"},
    {LinkWhen::Off, "off"},           {LinkWhen::Equals, "equals"},
    {LinkWhen::Not, "not"},           {LinkWhen::Above, "above"},
    {LinkWhen::Below, "below"},       {LinkWhen::Increase, "increase"},
    {LinkWhen::Decrease, "decrease"}, {LinkWhen::Write, "write"},
    {LinkWhen::Unchanged, "unchanged"}, {LinkWhen::Request, "request"},
    {LinkWhen::Connect, "connect"},   {LinkWhen::Disconnect, "disconnect"},
    {LinkWhen::Start, "start"},
};

// Whether a value is in the state the trigger waits for (On ... Below).
bool in_state(const LinkRule& r, ValueType type, std::int64_t v) {
  auto on = [&] {
    if (r.from_bit) return bit_of(v, *r.from_bit);
    return protocol::is_real(type) ? std::bit_cast<double>(v) != 0 : v != 0;
  };
  switch (r.when) {
    case LinkWhen::On: return on();
    case LinkWhen::Off: return !on();
    case LinkWhen::Equals: return compare_stored(Compare::Equals, type, v, r.from_value);
    case LinkWhen::Not: return compare_stored(Compare::Not, type, v, r.from_value);
    case LinkWhen::Above: return compare_stored(Compare::Above, type, v, r.from_value);
    case LinkWhen::Below: return compare_stored(Compare::Below, type, v, r.from_value);
    default: return false;
  }
}

bool less(ValueType type, std::int64_t a, std::int64_t b) {
  if (protocol::is_real(type)) return std::bit_cast<double>(a) < std::bit_cast<double>(b);
  if (type == ValueType::ULInt) return static_cast<std::uint64_t>(a) < static_cast<std::uint64_t>(b);
  return a < b;
}

bool triggers(const LinkRule& r, ValueType type, const protocol::MemoryChange& c) {
  if (r.when == LinkWhen::Write) return true;
  if (c.before == c.after) return false;
  switch (r.when) {
    case LinkWhen::Change:
    case LinkWhen::Unchanged: return !r.from_bit || bit_of(c.before, *r.from_bit) != bit_of(c.after, *r.from_bit);
    case LinkWhen::Increase: return less(type, c.before, c.after);
    case LinkWhen::Decrease: return less(type, c.after, c.before);
    default: return !in_state(r, type, c.before) && in_state(r, type, c.after);
  }
}

}  // namespace

std::optional<LinkWhen> parse_link_when(const std::string& text) {
  for (const auto& w : kWhens) {
    if (text == w.name) return w.when;
  }
  return std::nullopt;
}

std::string link_when_names() {
  std::string out;
  for (const auto& w : kWhens) out += (out.empty() ? "" : ", ") + std::string(w.name);
  return out;
}

bool link_has_source(const LinkRule& r) {
  return r.when != LinkWhen::Connect && r.when != LinkWhen::Disconnect && r.when != LinkWhen::Start && !r.any_request;
}

bool link_takes_value(LinkWhen w) {
  return w == LinkWhen::Equals || w == LinkWhen::Not || w == LinkWhen::Above || w == LinkWhen::Below;
}

bool link_takes_for(LinkWhen w) {
  return link_takes_value(w) || w == LinkWhen::On || w == LinkWhen::Off || w == LinkWhen::Unchanged;
}

bool link_takes_bit(LinkWhen w) {
  return w == LinkWhen::On || w == LinkWhen::Off || w == LinkWhen::Change || w == LinkWhen::Unchanged;
}

std::string check_link_rule(const LinkRule& r, const protocol::AreaInfo& from, const protocol::AreaInfo& to) {
  if (link_has_source(r) && r.from_address >= from.size) {
    return tr("{0}: {1} has {2} values; {3} is past its end", "links", from.name, from.size, r.from_address);
  }
  if (r.from_bit) {
    if (std::string err = check_bit(*r.from_bit, from, "links"); !err.empty()) return err;
  }
  if (r.bit) {
    if (std::string err = check_bit(*r.bit, to, "links"); !err.empty()) return err;
  }
  if (link_takes_value(r.when)) {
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
    const int from = link_has_source(r) ? memory->find(r.from) : 0, to = memory->find(r.change.area);
    if (from < 0 || to < 0) continue;
    Link l;
    l.rule = r;
    l.from = static_cast<std::size_t>(from);
    l.to = static_cast<std::size_t>(to);
    self->links_.push_back(std::move(l));
  }
  std::lock_guard lock(memory->mutex());
  // The memory owns the function, so it may keep a plain pointer to the memory.
  memory->set_on_write([self, mem = memory.get()](const protocol::MemoryChange& c) { self->on_write(*mem, c); });
  return self;
}

void Linker::stop() {
  auto memory = memory_.lock();
  if (!memory) return;
  auto self = shared_from_this();  // the memory may hold the last reference
  std::lock_guard lock(memory->mutex());
  memory->set_on_write(nullptr);
  delayed_.clear();  // cancels the timers
  for (auto& l : links_) drop_hold(l);
}

void Linker::start() {
  auto memory = memory_.lock();
  if (!memory) return;
  std::lock_guard lock(memory->mutex());
  for (auto& l : links_) {
    if (l.rule.when == LinkWhen::Start) trigger(*memory, l);
    if (l.rule.when == LinkWhen::Unchanged) hold(l);
  }
}

void Linker::on_connection(bool connected) {
  auto memory = memory_.lock();
  if (!memory) return;
  std::lock_guard lock(memory->mutex());
  for (auto& l : links_) {
    if (l.rule.when == (connected ? LinkWhen::Connect : LinkWhen::Disconnect)) trigger(*memory, l);
  }
}

void Linker::on_request(const FaultRequest& request) {
  bool any = false;
  for (const auto& l : links_) any = any || l.rule.when == LinkWhen::Request;
  if (!any) return;
  // Later: the protocol may hold the memory's mutex here.
  asio::post(io_, [weak = weak_from_this(), request] {
    auto self = weak.lock();
    auto memory = self ? self->memory_.lock() : nullptr;
    if (!memory) return;
    std::lock_guard lock(memory->mutex());
    for (auto& l : self->links_) {
      if (l.rule.when != LinkWhen::Request) continue;
      FaultRule match;
      match.function = l.rule.function;
      if (!l.rule.any_request) {
        match.area = l.rule.from;
        match.first = l.rule.from_address;
      }
      if (fault_matches(match, request)) self->trigger(*memory, l);
    }
  });
}

void Linker::on_write(protocol::Memory& mem, const protocol::MemoryChange& c) {
  const ValueType type = mem.areas()[c.area].type;
  for (auto& l : links_) {
    if (l.rule.when >= LinkWhen::Request || l.from != c.area || l.rule.from_address != c.index) continue;
    if (l.hold && l.rule.when != LinkWhen::Unchanged && !in_state(l.rule, type, c.after)) drop_hold(l);
    if (l.running || !triggers(l.rule, type, c)) continue;
    if (l.rule.for_ms > 0) hold(l);
    else trigger(mem, l);
  }
}

void Linker::trigger(protocol::Memory& mem, Link& l) {
  if (l.running || (l.rule.change.only_if && !holds(*l.rule.change.only_if, mem))) return;
  Source s;
  if (l.rule.action == LinkAction::Copy) {
    const std::int64_t now = stored_value(mem, l.from, l.rule.from_address);
    s.real = protocol::is_real(mem.areas()[l.from].type);
    if (s.real) s.number = std::bit_cast<double>(now);
    else s.integer = l.rule.from_bit ? bit_of(now, *l.rule.from_bit) : now;
  }
  if (l.rule.delay_ms > 0) run_later(l, s);
  else run(mem, l, s);
}

void Linker::hold(Link& link) {
  drop_hold(link);
  link.hold = std::make_unique<asio::steady_timer>(io_, std::chrono::milliseconds(link.rule.for_ms));
  link.hold->async_wait([self = shared_from_this(), &link, wait = link.held](const std::error_code& ec) {
    if (ec) return;
    auto memory = self->memory_.lock();
    if (!memory) return;
    std::lock_guard lock(memory->mutex());
    if (link.held != wait) return;  // dropped after the timer had expired
    self->drop_hold(link);
    self->trigger(*memory, link);
  });
}

void Linker::drop_hold(Link& link) {
  link.hold.reset();  // cancels the timer
  ++link.held;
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
