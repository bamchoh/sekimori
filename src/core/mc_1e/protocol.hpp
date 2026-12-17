#pragma once
// Mitsubishi MC protocol, A-compatible 1E frame (Ethernet: AJ71E71, QJ71E71, FX3U-ENET) as
// protocol::Protocol (see protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::mc_1e {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::mc_1e
