#pragma once
// KOYO DirectNET (AutomationDirect DirectLOGIC DL205 / DL405 / DL06) as protocol::Protocol (see
// protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::directnet {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::directnet
