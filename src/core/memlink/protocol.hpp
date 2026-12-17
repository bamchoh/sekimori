#pragma once
// Pro-face Memory Link (GP-Pro EX "Memory Link" driver) as protocol::Protocol
// (see protocol/protocol.hpp). The host (a PC or a controller) reads and writes the display's
// system and user area, 16-bit words at addresses 0..9999. The client is the host; the server
// plays the display, for the client's own tests and for scenarios. The frames are in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::memlink {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::memlink
