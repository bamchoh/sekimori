#pragma once
// EtherNet/IP explicit messaging (Logix tag services) as protocol::Protocol.
#include <memory>

#include "../protocol/protocol.hpp"

namespace sekimori::enip {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::enip
