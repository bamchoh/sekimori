#pragma once
// SLMP requests from scenario YAML, and the values of their responses. Shared with the protocols
// that carry the same commands in other frames (mc-serial).
#include <memory>
#include <string>

#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include "../protocol/protocol.hpp"
#include "slmp.hpp"

namespace sekimori::slmp {

struct Request : protocol::Request {
  Bytes body;  // command, subcommand, data
  // What the response holds, to read its values.
  enum class Reads { Nothing, Words, Bits, Random } reads = Reads::Nothing;
  std::uint32_t count = 0;   // words or bits; random: words
  std::uint32_t dwords = 0;  // random
};

// { read: D100, count: 2, units: word } | { write: ..., values: [...] } | { read_random: [...],
// dwords: [...] } | { write_random: { D0: 1 } } | { command: loopback, data: "AB" }
// | { raw: "01 04 00 00 ..." }. `extra` keys are allowed (the caller reads them).
std::shared_ptr<Request> parse_request(const YAML::Node& node, const std::vector<std::string>& extra = {});

// The values of a normal response's data; false with `error` if it does not fit the request.
bool read_values(const Request& request, const Bytes& data, nlohmann::json& values, std::string& error);

}  // namespace sekimori::slmp
