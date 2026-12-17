#pragma once
// Allen-Bradley DF1 full duplex with PCCC commands (SLC 500 / MicroLogix / PLC-5) as
// protocol::Protocol (see protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::df1 {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::df1
