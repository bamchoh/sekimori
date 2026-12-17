#pragma once
// Beckhoff ADS over AMS/TCP (TwinCAT) as
// protocol::Protocol (see protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::ads {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::ads
