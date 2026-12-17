#pragma once
// SAIA-Burgess S-Bus (Saia PCD: Ether-S-Bus and the serial data mode) as protocol::Protocol (see
// protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::saia_sbus {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::saia_sbus
