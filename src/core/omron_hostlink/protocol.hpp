#pragma once
// Omron Host Link (SYSMAC WAY) as protocol::Protocol (see protocol/protocol.hpp): C-mode commands
// and FINS commands (header FA) in "@" ... FCS "*" CR frames. The wire format is described in
// protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::omron_hostlink {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::omron_hostlink
