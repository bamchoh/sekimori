#pragma once
// SLMP in ASCII code: the same frames as binary, written as text.
//
//   3E request:  "5000", network (2), PC (2), I/O (4), station (2), length (4), timer (4),
//                command (4), subcommand (4), data
//   4E request:  "5400", serial (4), "0000", then as 3E from the network number
//   response:    "D000" (4E: "D400", serial, "0000"), route, length, end code (4), data
// Numbers are hex text, high digit first; the length counts the characters after it.
// Devices are a code of 2 characters ("D*", "ZR") and a number of 6 digits (hex for X, Y, B,
// W, ...; decimal for the others), so only the MELSEC-Q / L forms (subcommands 0000 / 0001).
//
// The server and the client work on the binary body (command, subcommand, data); these
// functions convert a body between the two codes.
#include <cstdint>
#include <optional>
#include <string>

#include "slmp.hpp"

namespace sekimori::slmp::ascii {

// True when the bytes look like an ASCII frame ("50", "54", "D0", "D4" as text).
bool starts_frame(const Bytes& buf);
// Characters in the frame at the start of buf: 0 when more must arrive, -1 when it is not a frame.
long frame_length(const Bytes& buf, bool response);
// The frame with its body as text (not converted).
std::optional<Frame> parse_frame(const Bytes& bytes, bool response, std::string& error);
// f.body is text.
Bytes build_request(const Frame& f);
Bytes build_response(const Frame& f);

// A request body: binary <-> text. On failure: an end code (server) or a message (client).
std::optional<Bytes> request_from_text(const Bytes& text, std::uint16_t& end_code);
std::optional<Bytes> request_to_text(const Bytes& body, std::string& error);
// A response's data for the binary request `body`: binary <-> text.
Bytes response_to_text(const Bytes& body, const Bytes& data);
std::optional<Bytes> response_from_text(const Bytes& body, const Bytes& text, std::string& error);
// An error response's data: the route and the request's command and subcommand (the first 8
// characters of its text body).
Bytes error_info_text(const Route& route, const Bytes& body_text);

}  // namespace sekimori::slmp::ascii
