#pragma once
// SLMP (3E / 4E frames, binary, over TCP or UDP) as protocol::Protocol (see protocol/protocol.hpp).
#include <memory>

#include "../protocol/protocol.hpp"

namespace sekimori::slmp {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::slmp
