#pragma once
// Example ASCII protocol as protocol::Protocol (see protocol/protocol.hpp).
//
// Made from tools/protocol_template_ascii (python3 tools/new_protocol.py --ascii). The wire format
// below is the template's own toy protocol, in the style of serial PLC links (Host Link,
// MEWTOCOL): replace it with the real one, keeping the shape of the code.
//
//   request:  '@' station(2) command(2) address(4) count(2) [values(4 x count)] FCS(2) '*' CR
//   response: '@' station(2) command(2) status(2) [values(4 x count)] FCS(2) '*' CR
//
// Numbers are hexadecimal text, upper case. FCS is the XOR of every byte from '@' to the byte
// before it. command "RD" reads words, "WR" writes them. status 00 is ok; otherwise the request
// failed (01 unknown command, 02 address out of range, 03 bad format, 04 FCS error).
#include <memory>

#include "protocol/protocol.hpp"

namespace sekimori::example_ascii {

std::shared_ptr<const protocol::Protocol> make_protocol();

}  // namespace sekimori::example_ascii
