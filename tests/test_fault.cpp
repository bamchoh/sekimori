#include <doctest/doctest.h>

#include "fault.hpp"

using namespace sekimori;

TEST_CASE("fault rules select requests by function, skip and count") {
  FaultInjector inj;
  FaultRule r;
  r.action = FaultAction::NoResponse;
  r.function = 3;
  r.skip = 1;
  r.count = 2;
  inj.set_rules({r});
  CHECK_FALSE(inj.select(4, 1));  // other function: not counted
  CHECK_FALSE(inj.select(3, 1));  // skipped
  CHECK(inj.select(3, 1));
  CHECK(inj.select(3, 1));
  CHECK_FALSE(inj.select(3, 1));  // count used up
}

TEST_CASE("the first rule that selects a request wins") {
  FaultInjector inj;
  FaultRule a, b;
  a.action = FaultAction::Delay;
  a.unit = 2;
  b.action = FaultAction::Exception;
  inj.set_rules({a, b});
  CHECK(inj.select(3, 2)->action == FaultAction::Delay);
  CHECK(inj.select(3, 1)->action == FaultAction::Exception);
}

TEST_CASE("probability is honoured roughly") {
  FaultInjector inj;
  inj.seed(42);
  FaultRule r;
  r.probability = 0.25;
  inj.set_rules({r});
  int hits = 0;
  for (int i = 0; i < 4000; ++i) hits += inj.select(3, 1) ? 1 : 0;
  CHECK(hits > 800);
  CHECK(hits < 1200);
}

TEST_CASE("byte helpers") {
  CHECK(corrupt_bytes({1, 2, 3}, -1, 0xFF) == Bytes{1, 2, 0xFC});
  CHECK(corrupt_bytes({1, 2, 3}, 0, 0x01) == Bytes{0, 2, 3});
  CHECK(corrupt_bytes({1, 2, 3}, 99, 0x01) == Bytes{1, 2, 2});
  CHECK(truncate_bytes({1, 2, 3}, -1) == Bytes{1, 2});
  CHECK(truncate_bytes({1, 2, 3}, 1) == Bytes{1});
  CHECK(truncate_bytes({1, 2, 3}, 10) == Bytes{1, 2, 3});
}

TEST_CASE("action names round trip") {
  for (auto a : {FaultAction::Delay, FaultAction::NoResponse, FaultAction::CloseAfterReply, FaultAction::Split}) {
    CHECK(parse_fault_action(fault_action_name(a)) == a);
  }
  CHECK_FALSE(parse_fault_action("explode"));
}

TEST_CASE("fault rules select requests by area and addresses") {
  FaultInjector inj;
  FaultRule r;
  r.action = FaultAction::NoResponse;
  r.area = "holding_registers";
  r.first = 100;
  r.last = 109;
  inj.set_rules({r});
  auto req = [](std::string area, std::optional<std::uint32_t> address, std::uint32_t count) {
    return FaultRequest{3, 1, std::move(area), address, count};
  };
  CHECK_FALSE(inj.select(req("holding_registers", 0, 10)));
  CHECK(inj.select(req("holding_registers", 95, 6)));   // 95..100 touches 100
  CHECK(inj.select(req("holding_registers", 109, 1)));
  CHECK_FALSE(inj.select(req("holding_registers", 110, 5)));
  CHECK_FALSE(inj.select(req("input_registers", 100, 1)));
  CHECK_FALSE(inj.select(req("", std::nullopt, 1)));  // a request with no address
  CHECK_FALSE(inj.select(3, 1));

  r.last.reset();  // one address
  r.area.reset();  // any area
  inj.set_rules({r});
  CHECK(inj.select(req("coils", 100, 1)));
  CHECK_FALSE(inj.select(req("coils", 101, 1)));
}
