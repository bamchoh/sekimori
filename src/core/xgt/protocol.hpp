#pragma once
// LS ELECTRIC XGT dedicated protocol over Ethernet (FEnet: XGL-EFMT, XGK/XGI built-in ports) and
// on serial lines (Cnet) as protocol::Protocol (see protocol/protocol.hpp). The wire format is described in protocol.cpp.
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::xgt {

std::shared_ptr<const protocol::Protocol> make_protocol();
// The same protocol on serial lines (Cnet), in xgt/cnet.cpp.
std::shared_ptr<const protocol::Protocol> make_cnet_protocol();

}  // namespace sekimori::xgt
