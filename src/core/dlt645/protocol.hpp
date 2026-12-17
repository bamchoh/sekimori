#pragma once
// DL/T 645-2007 (Chinese multi-function electricity meters) as protocol::Protocol (see
// protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::dlt645 {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::dlt645
