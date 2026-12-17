#pragma once
// FATEK FBs / FBe / B1 communication protocol (the PLC's "standard interface") as
// protocol::Protocol (see protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::fatek {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::fatek
