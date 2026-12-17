#pragma once
// Mitsubishi MC protocol on a serial line (C24 / computer link): the 4C, 3C, 2C and 1C frames as
// protocol::Protocol (see protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::mc_serial {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::mc_serial
