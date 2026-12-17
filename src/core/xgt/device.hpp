#pragma once
// LS ELECTRIC XGT devices and direct variables ("%MW100"), shared by the XGT protocols.
//
// A variable is %, the device letter, the size letter (X bit, B byte, W word, D double word,
// L long word) and the index in units of that size: %MW100 is word 100, %MB201 its high byte,
// %MD50 words 100 and 101 (low word first), %MX1600 word 100's bit 0. Every device is a word
// area here; the other sizes are views of its words, little-endian.
//
// With hex bit numbering (the XGK way of writing bits, an option), a bit index is the word
// number in decimal and the bit as its last hex digit: %MX100F is word 100's bit 15.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "bytes.hpp"
#include "protocol/memory.hpp"

namespace sekimori::xgt {

enum class Size : std::uint8_t { Bit = 0, Byte = 1, Word = 2, DWord = 3, LWord = 4 };

struct Device {
  char letter;
  std::uint32_t words;
};
const std::vector<Device>& devices();
std::vector<protocol::AreaInfo> memory_areas();

struct Variable {
  std::size_t device = 0;
  Size size = Size::Word;
  std::uint32_t index = 0;
};

// Why a name is not a variable (the FEnet NAK codes name the same cases).
enum class NameError { None, Format, Device, Size, Range };

NameError parse_variable(const std::string& text, bool hex_bits, Variable& out);
std::string format_variable(const Variable& v, bool hex_bits);
char size_letter(Size s);
std::uint32_t size_bytes(Size s);  // a bit: 1
// The word the variable starts in.
std::uint32_t word_of(const Variable& v);

// Hold the memory's mutex. The variable must be in range (parse_variable checks).
std::uint64_t read_value(const protocol::Memory& m, const Variable& v);
void write_value(protocol::Memory& m, const Variable& v, std::uint64_t value);
// n bytes from byte `first` of a device; false when they do not fit.
bool read_bytes(const protocol::Memory& m, std::size_t device, std::uint32_t first, std::uint32_t n, Bytes& out);
bool write_bytes(protocol::Memory& m, std::size_t device, std::uint32_t first, const Bytes& data);

}  // namespace sekimori::xgt
