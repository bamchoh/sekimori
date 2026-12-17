#pragma once
// FINS requests from scenario YAML, and the values of their responses. Shared with the protocols
// that carry FINS commands in other frames (omron-hostlink).
#include <memory>
#include <string>
#include <vector>

#include <yaml-cpp/yaml.h>

#include "../protocol/protocol.hpp"
#include "fins.hpp"

namespace sekimori::fins {

struct Request : protocol::Request {
  std::uint16_t command = cmd::memory_read;
  Bytes params;
  // What the response holds, to read its values.
  std::vector<Address> items;  // multiple_read
  bool bits = false;           // memory_read of bits
  std::uint16_t count = 0;     // memory_read
};

// { read: DM100, count: 2 } | { write: ..., values: [...] } | { fill: ..., value: ... }
// | { read_multiple: [...] } | { command: clock_read } | { raw: "01 01 82 00 64 00 01" }
std::shared_ptr<Request> parse_request(const YAML::Node& node);

// The values of a normal response's data (after the end code); false with `error` if it does
// not fit the request.
bool read_values(const Request& request, const Bytes& data, nlohmann::json& values, std::string& error);

}  // namespace sekimori::fins
