#pragma once
// Panasonic MEWTOCOL protocol as protocol::Protocol (see protocol/protocol.hpp).
//
// Made from tools/protocol_template (python3 tools/new_protocol.py). The wire format below is the
// template's own toy protocol: replace it with the real one, keeping the shape of the code.
//
//   request:  id(2) length(2) unit(1) function(1) address(2) count(2) [values(2 x count)]
//   response: id(2) length(2) unit(1) function(1) status(1) [values(2 x count)]
//
// Big endian. length counts the bytes after it. function 0x01 reads words, 0x02 writes them.
// status 0 is ok; otherwise the request failed (1 unknown function, 2 address out of range,
// 3 bad length).
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::mewtocol {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::mewtocol
