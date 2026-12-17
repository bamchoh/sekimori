#pragma once
// Byte buffers and their hex text form.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sekimori {

using Bytes = std::vector<std::uint8_t>;

// "01 03 00 00" (upper case, separated by sep).
std::string to_hex(const Bytes& data, std::string_view sep = " ");

// Reads hex text. Spaces, tabs, newlines, ':' and '-' between bytes are ignored.
// Returns nullopt for an odd number of digits or a character that is not hex.
std::optional<Bytes> parse_hex(std::string_view text);

}  // namespace sekimori
