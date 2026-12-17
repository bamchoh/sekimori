#pragma once
// Modbus TCP and Modbus RTU as protocol::Protocol (see protocol/protocol.hpp).
#include <memory>
#include <optional>
#include <vector>

#include "../protocol/protocol.hpp"
#include "pdu.hpp"

namespace sekimori::modbus {

// Scenario key `unit:` (default 1).
struct ClientConfig : protocol::Options {
  std::uint8_t unit = 1;
};

// Server key `unit:`: answer only this unit id (unset = any).
struct ServerConfig : protocol::Options {
  std::optional<std::uint8_t> unit;
};

struct RequestStep : protocol::Request {
  modbus::Request request;
};

std::vector<std::shared_ptr<const protocol::Protocol>> make_protocols();

}  // namespace sekimori::modbus
