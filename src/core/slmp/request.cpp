#include "request.hpp"

#include "../byte_order.hpp"
#include "../i18n.hpp"
#include "../yaml_util.hpp"

namespace sekimori::slmp {

using namespace yaml_util;

namespace {

Address address_of(const YAML::Node& n, const std::string& what) {
  auto a = parse_address(text(n, what));
  if (!a) fail(n, "\"{0}\" is not an SLMP device (D100, M0, X1F, W10, ZR0, ...)", n.Scalar());
  return *a;
}

std::vector<std::int64_t> value_list(const YAML::Node& node, long long lo, long long hi) {
  std::vector<std::int64_t> out;
  auto one = [&](const YAML::Node& v) {
    auto j = number_value(v);
    if (!j.is_number_integer() || j.get<long long>() < lo || j.get<long long>() > hi) fail(v, "{0} must be {1}..{2}", "value", lo, hi);
    out.push_back(j.get<long long>());
  };
  if (node.IsSequence()) {
    for (const auto& v : node) one(v);
  } else {
    one(node);
  }
  return out;
}

void command_head(Bytes& b, std::uint16_t command, std::uint16_t sub) {
  put_le16(b, command);
  put_le16(b, sub);
}

}  // namespace

std::shared_ptr<Request> parse_request(const YAML::Node& n, const std::vector<std::string>& extra) {
  if (!n.IsMap()) fail(n, "request must be a map: read, write, read_random, write_random, command or raw");
  std::vector<std::string> keys{"read", "write", "read_random", "dwords", "write_random", "command", "count", "value", "values", "units", "data", "raw"};
  keys.insert(keys.end(), extra.begin(), extra.end());
  check_keys(n, keys);
  auto step = std::make_shared<Request>();
  Bytes& b = step->body;
  auto units_words = [&](const Address& a) {
    bool bit_dev = devices()[a.device].bit;
    if (!n["units"]) return !bit_dev;
    std::string u = text(n["units"], "units");
    if (u != "word" && u != "bit") fail(n["units"], "units must be word or bit");
    if (u == "bit" && !bit_dev) fail(n["units"], "{0} is a word device: use units: word", format_address(a));
    return u == "word";
  };
  if (n["raw"]) {
    auto bytes = parse_hex(text(n["raw"], "raw"));
    if (!bytes || bytes->size() < 4) fail(n["raw"], "raw must be hex bytes: command, subcommand and data as sent (\"01 04 00 00 64 00 00 A8 01 00\")");
    b = *bytes;
    return step;
  }
  if (n["read"]) {
    Address a = address_of(n["read"], "read");
    bool words = units_words(a);
    std::uint32_t count = n["count"] ? static_cast<std::uint32_t>(integer_in(n["count"], "count", 1, words ? max_words : max_bits)) : 1;
    command_head(b, cmd::batch_read, words ? 0x0000 : 0x0001);
    Bytes dev = encode_device(a);
    b.insert(b.end(), dev.begin(), dev.end());
    put_le16(b, count);
    step->reads = words ? Request::Reads::Words : Request::Reads::Bits;
    step->count = count;
  } else if (n["write"]) {
    Address a = address_of(n["write"], "write");
    bool words = units_words(a);
    if (!n["value"] && !n["values"]) fail(n, "write needs value or values");
    auto values = value_list(n["values"] ? n["values"] : n["value"], words ? -32768 : 0, words ? 65535 : 1);
    if (values.size() > (words ? max_words : max_bits)) fail(n, "{0} must be {1}..{2}", "values", 1, words ? max_words : max_bits);
    command_head(b, cmd::batch_write, words ? 0x0000 : 0x0001);
    Bytes dev = encode_device(a);
    b.insert(b.end(), dev.begin(), dev.end());
    put_le16(b, static_cast<std::uint32_t>(values.size()));
    if (words) {
      for (auto v : values) put_le16(b, static_cast<std::uint32_t>(v));
    } else {
      for (std::size_t i = 0; i < values.size(); i += 2) {
        std::uint8_t byte = static_cast<std::uint8_t>(values[i] << 4);
        if (i + 1 < values.size()) byte |= static_cast<std::uint8_t>(values[i + 1]);
        b.push_back(byte);
      }
    }
  } else if (n["read_random"] || n["dwords"]) {
    std::vector<Address> words, dwords;
    auto list = [&](const char* key, std::vector<Address>& out) {
      if (!n[key]) return;
      if (!n[key].IsSequence()) fail(n[key], "{0} must be a list of devices ([D0, M16])", key);
      for (const auto& item : n[key]) out.push_back(address_of(item, key));
    };
    list("read_random", words);
    list("dwords", dwords);
    if (words.size() + dwords.size() == 0 || words.size() + dwords.size() > 192) fail(n, "{0} must be {1}..{2}", "devices", 1, 192);
    command_head(b, cmd::random_read, 0x0000);
    b.push_back(static_cast<std::uint8_t>(words.size()));
    b.push_back(static_cast<std::uint8_t>(dwords.size()));
    for (auto* l : {&words, &dwords}) {
      for (const auto& a : *l) {
        Bytes dev = encode_device(a);
        b.insert(b.end(), dev.begin(), dev.end());
      }
    }
    step->reads = Request::Reads::Random;
    step->count = static_cast<std::uint32_t>(words.size());
    step->dwords = static_cast<std::uint32_t>(dwords.size());
  } else if (n["write_random"]) {
    const auto& map = n["write_random"];
    if (!map.IsMap() || map.size() == 0) fail(map, "write_random must be a map of devices and values ({ D0: 1, D5: 2 })");
    std::vector<std::pair<Address, std::int64_t>> items;
    bool all_bits = true, any_bits = false;
    for (const auto& kv : map) {
      Address a = address_of(kv.first, "write_random");
      bool bit = devices()[a.device].bit;
      all_bits = all_bits && bit;
      any_bits = any_bits || bit;
      items.push_back({a, value_list(kv.second, bit ? 0 : -32768, bit ? 1 : 65535).at(0)});
    }
    if (any_bits && !all_bits) fail(map, "write_random takes bit devices only or word devices only");
    command_head(b, cmd::random_write, all_bits ? 0x0001 : 0x0000);
    b.push_back(static_cast<std::uint8_t>(items.size()));
    if (!all_bits) b.push_back(0);  // no double words
    for (const auto& [a, v] : items) {
      Bytes dev = encode_device(a);
      b.insert(b.end(), dev.begin(), dev.end());
      if (all_bits) b.push_back(static_cast<std::uint8_t>(v));
      else put_le16(b, static_cast<std::uint32_t>(v));
    }
  } else if (n["command"]) {
    auto c = parse_command(text(n["command"], "command"));
    if (!c || (*c != cmd::read_type_name && *c != cmd::loopback)) {
      fail(n["command"], "command is read_type_name or loopback (use read, write, read_random, write_random or raw for others)");
    }
    command_head(b, *c, 0x0000);
    if (*c == cmd::loopback) {
      std::string data = n["data"] ? text(n["data"], "data") : "ABCDE";
      if (data.empty() || data.size() > 960) fail(n, "{0} must be {1}..{2}", "data", 1, 960);
      put_le16(b, static_cast<std::uint32_t>(data.size()));
      b.insert(b.end(), data.begin(), data.end());
    }
  } else {
    fail(n, "request needs read, write, read_random, write_random, command or raw");
  }
  return step;
}

bool read_values(const Request& step, const Bytes& d, nlohmann::json& values, std::string& error) {
  std::size_t need = 0;
  switch (step.reads) {
    case Request::Reads::Words: need = step.count * 2; break;
    case Request::Reads::Bits: need = (step.count + 1) / 2; break;
    case Request::Reads::Random: need = step.count * 2 + step.dwords * 4; break;
    case Request::Reads::Nothing: need = d.size(); break;
  }
  if (d.size() != need) {
    error = tr("the response has {0} data bytes, expected {1}", d.size(), need);
    return false;
  }
  auto w = [&](std::size_t at) { return static_cast<std::uint32_t>(get_le16(d, at)); };
  switch (step.reads) {
    case Request::Reads::Words:
      for (std::size_t i = 0; i < step.count; ++i) values.push_back(w(2 * i));
      break;
    case Request::Reads::Bits:
      for (std::size_t i = 0; i < step.count; ++i) values.push_back((i % 2 == 0 ? d[i / 2] >> 4 : d[i / 2]) & 1);
      break;
    case Request::Reads::Random:
      for (std::size_t i = 0; i < step.count; ++i) values.push_back(w(2 * i));
      for (std::size_t i = 0; i < step.dwords; ++i) values.push_back(get_le32(d, step.count * 2 + i * 4));
      break;
    case Request::Reads::Nothing:
      break;
  }
  return true;
}

}  // namespace sekimori::slmp
