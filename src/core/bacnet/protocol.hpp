#pragma once
// BACnet/IP (ASHRAE 135 Annex J) as protocol::Protocol (see protocol/protocol.hpp). The wire format
// is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::bacnet {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::bacnet
