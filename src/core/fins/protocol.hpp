#pragma once
// Omron FINS (FINS/UDP and FINS/TCP) as protocol::Protocol (see protocol/protocol.hpp).
#include <memory>

#include "../protocol/protocol.hpp"

namespace sekimori::fins {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::fins
