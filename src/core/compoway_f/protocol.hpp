#pragma once
// Omron CompoWay/F (temperature controllers E5CN / E5AN and other components) as
// protocol::Protocol (see protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::compoway_f {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::compoway_f
