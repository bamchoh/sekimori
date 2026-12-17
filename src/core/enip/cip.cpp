#include "cip.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../i18n.hpp"

namespace sekimori::enip {

namespace {

std::uint32_t le16(const Bytes& b, std::size_t at) { return static_cast<std::uint32_t>(b[at] | b[at + 1] << 8); }
std::uint32_t le32(const Bytes& b, std::size_t at) { return le16(b, at) | le16(b, at + 2) << 16; }
void put16(Bytes& b, std::uint32_t v) {
  b.push_back(static_cast<std::uint8_t>(v));
  b.push_back(static_cast<std::uint8_t>(v >> 8));
}
void put32(Bytes& b, std::uint32_t v) {
  put16(b, v & 0xFFFF);
  put16(b, v >> 16);
}
void put64(Bytes& b, std::uint64_t v) {
  put32(b, static_cast<std::uint32_t>(v));
  put32(b, static_cast<std::uint32_t>(v >> 32));
}

struct ServiceName {
  std::uint8_t code;
  const char* name;
};
// The services a fault rule may name. 0x52 is Read Tag Fragmented on a tag and Unconnected Send
// on the connection manager: a rule sees the request inside an Unconnected Send.
const ServiceName kServices[] = {
    {service::read_tag, "read_tag"},
    {service::write_tag, "write_tag"},
    {service::read_tag_fragmented, "read_tag_fragmented"},
    {service::write_tag_fragmented, "write_tag_fragmented"},
    {service::multiple_service, "multiple_service"},
    {service::get_attributes_all, "get_attributes_all"},
    {service::get_attribute_single, "get_attribute_single"},
    {service::get_instance_attribute_list, "get_instance_attribute_list"},
    {service::forward_open, "forward_open"},
    {service::large_forward_open, "large_forward_open"},
    {service::forward_close, "forward_close"},
};

MrReply fail(std::uint8_t service, std::uint8_t general, std::vector<std::uint16_t> extended = {}) {
  MrReply r;
  r.service = static_cast<std::uint8_t>(service | 0x80);
  r.general = general;
  r.extended = std::move(extended);
  return r;
}

Bytes short_string(const std::string& s) {
  Bytes out{static_cast<std::uint8_t>(s.size())};
  out.insert(out.end(), s.begin(), s.end());
  return out;
}

Bytes identity_attributes(const Identity& id) {
  Bytes out;
  put16(out, id.vendor);
  put16(out, id.device_type);
  put16(out, id.product_code);
  out.push_back(id.major);
  out.push_back(id.minor);
  put16(out, 0x0030);  // status: configured, run
  put32(out, id.serial);
  Bytes name = short_string(id.product_name);
  out.insert(out.end(), name.begin(), name.end());
  return out;
}

// Reads `count` elements of a tag's values from byte data at `at` into memory.
void write_elements(protocol::Memory& m, std::size_t area, std::size_t first, std::size_t count, const Bytes& d, std::size_t at) {
  auto type = m.areas()[area].type;
  std::size_t size = type_size(type);
  for (std::size_t i = 0; i < count; ++i) {
    auto v = value_from(d, at + i * size, type);
    if (protocol::is_real(type)) {
      m.set_real(area, first + i, v.get<double>());
    } else if (v.is_number_unsigned()) {
      m.set(area, first + i, static_cast<std::int64_t>(v.get<std::uint64_t>()));
    } else {
      m.set(area, first + i, v.get<std::int64_t>());
    }
  }
}

MrReply tag_service(protocol::Memory& m, const MrRequest& req, const Path& path, std::size_t max_reply) {
  int found = m.find(path.tag);
  if (found < 0) return fail(req.service, status::path_unknown);
  auto area = static_cast<std::size_t>(found);
  const auto& info = m.areas()[area];
  std::size_t index = path.elements.empty() ? 0 : path.elements[0];
  std::size_t size = type_size(info.type);
  std::lock_guard lock(m.mutex());
  const Bytes& d = req.data;
  switch (req.service) {
    case service::read_tag:
    case service::read_tag_fragmented: {
      bool fragmented = req.service == service::read_tag_fragmented;
      if (d.size() < (fragmented ? 6u : 2u)) return fail(req.service, status::not_enough_data);
      if (d.size() > (fragmented ? 6u : 2u)) return fail(req.service, status::too_much_data);
      std::size_t count = std::max<std::size_t>(le16(d, 0), 1);
      if (index + count > info.size) return fail(req.service, status::general, {status::ext_range});
      std::size_t offset = fragmented ? le32(d, 2) : 0;
      std::size_t total = count * size;
      if (offset > total || offset % size != 0) return fail(req.service, status::too_much_data);
      MrReply r;
      r.service = static_cast<std::uint8_t>(req.service | 0x80);
      put16(r.data, type_code(info.type));
      std::size_t room = (max_reply > 2 ? max_reply - 2 : 0) / size * size;
      std::size_t bytes = std::min(total - offset, room);
      for (std::size_t i = 0; i < bytes / size; ++i) put_value(r.data, m, area, index + offset / size + i);
      if (offset + bytes < total) r.general = status::partial;
      return r;
    }
    case service::write_tag:
    case service::write_tag_fragmented: {
      bool fragmented = req.service == service::write_tag_fragmented;
      std::size_t head = fragmented ? 8 : 4;
      if (d.size() < head) return fail(req.service, status::not_enough_data);
      if (le16(d, 0) != type_code(info.type)) return fail(req.service, status::general, {status::ext_type});
      std::size_t count = std::max<std::size_t>(le16(d, 2), 1);
      if (index + count > info.size) return fail(req.service, status::general, {status::ext_range});
      std::size_t offset = fragmented ? le32(d, 4) : 0;
      std::size_t total = count * size;
      std::size_t got = d.size() - head;
      // Bytes after the values of a Write Tag are ignored (pycomm3 1.2 sends its request twice in one
      // message); a fragment must fit.
      if (!fragmented && got > total) got = total;
      if (offset % size != 0 || got % size != 0) return fail(req.service, status::not_enough_data);
      if (offset + got > total) return fail(req.service, status::too_much_data);
      if (!fragmented && got < total) return fail(req.service, status::not_enough_data);
      write_elements(m, area, index + offset / size, got / size, d, head);
      MrReply r;
      r.service = static_cast<std::uint8_t>(req.service | 0x80);
      return r;
    }
    default:
      return fail(req.service, status::not_supported);
  }
}

// The symbol list of one scope. Controller scope (program empty) lists the tags without "Program:"
// and one entry for each program ("Program:Main", as Logix does); a program's scope lists its tags
// ("Program:Main.Step" as "Step"). Tags keep their memory index + 1 as the instance; programs come
// after the tags.
MrReply symbol_list(protocol::Memory& m, const MrRequest& req, const std::string& program, std::uint32_t start,
                    std::size_t max_reply) {
  const Bytes& d = req.data;
  if (d.size() < 2) return fail(req.service, status::not_enough_data);
  std::size_t n = le16(d, 0);
  if (d.size() != 2 + 2 * n) return fail(req.service, n * 2 + 2 > d.size() ? status::not_enough_data : status::too_much_data);
  struct Symbol {
    std::uint32_t instance;
    std::string name;
    const protocol::AreaInfo* area;  // null for a program
  };
  std::vector<Symbol> symbols;
  std::vector<std::string> programs;
  const auto& areas = m.areas();
  const std::string prefix = program.empty() ? std::string() : program + ".";
  for (std::size_t i = 0; i < areas.size(); ++i) {
    const std::string& name = areas[i].name;
    bool scoped = name.rfind("Program:", 0) == 0;
    if (program.empty()) {
      if (!scoped) {
        symbols.push_back({static_cast<std::uint32_t>(i + 1), name, &areas[i]});
      } else {
        std::string prog = name.substr(0, name.find('.'));
        if (std::find(programs.begin(), programs.end(), prog) == programs.end()) programs.push_back(prog);
      }
    } else if (name.size() > prefix.size() && name.rfind(prefix, 0) == 0) {
      symbols.push_back({static_cast<std::uint32_t>(i + 1), name.substr(prefix.size()), &areas[i]});
    }
  }
  if (!program.empty() && symbols.empty()) return fail(req.service, status::path_unknown);
  for (std::size_t k = 0; k < programs.size(); ++k)
    symbols.push_back({static_cast<std::uint32_t>(areas.size() + 1 + k), programs[k], nullptr});

  MrReply r;
  r.service = static_cast<std::uint8_t>(req.service | 0x80);
  for (const auto& s : symbols) {
    if (s.instance < start) continue;
    Bytes entry;
    put32(entry, s.instance);
    for (std::size_t k = 0; k < n; ++k) {
      std::uint32_t attr = le16(d, 2 + 2 * k);
      switch (attr) {
        case 1:
          put16(entry, static_cast<std::uint32_t>(s.name.size()));
          entry.insert(entry.end(), s.name.begin(), s.name.end());
          break;
        case 2:
          // A program is a structure-like entry with no data type (0x1068 in Logix)
          put16(entry, s.area ? type_code(s.area->type) | (s.area->size > 1 ? 0x2000 : 0) : 0x1068);
          break;
        case 7: put16(entry, s.area ? static_cast<std::uint32_t>(type_size(s.area->type)) : 0); break;
        case 8:
          put32(entry, s.area && s.area->size > 1 ? s.area->size : 0);
          put32(entry, 0);
          put32(entry, 0);
          break;
        case 10: entry.push_back(0); break;  // external access: read / write
        default: put32(entry, 0); break;     // 3 (address), 5, 6: not kept
      }
    }
    if (r.data.size() + entry.size() > max_reply) {
      r.general = status::partial;
      break;
    }
    r.data.insert(r.data.end(), entry.begin(), entry.end());
  }
  return r;
}

}  // namespace

std::string status_text(std::uint8_t general, const std::vector<std::uint16_t>& extended) {
  std::string name;
  switch (general) {
    case 0x00: name = tr("success"); break;
    case 0x01: name = tr("connection failure"); break;
    case 0x04: name = tr("path segment error"); break;
    case 0x05: name = tr("path destination unknown"); break;
    case 0x06: name = tr("partial transfer"); break;
    case 0x08: name = tr("service not supported"); break;
    case 0x13: name = tr("not enough data"); break;
    case 0x15: name = tr("too much data"); break;
    case 0x1E: name = tr("embedded service error"); break;
    default: name = tr("general status"); break;
  }
  char buf[8];
  std::snprintf(buf, sizeof buf, "0x%02X", general);
  std::string out = std::string(buf) + " " + name;
  for (auto e : extended) {
    std::snprintf(buf, sizeof buf, "%04X", e);
    out += " (" + tr("extended status {0}", std::string("0x") + buf);
    if (e == status::ext_range) out += ": " + tr("past the end of the tag");
    if (e == status::ext_type) out += ": " + tr("the type does not match");
    out += ")";
  }
  return out;
}

std::optional<std::uint8_t> parse_service(const std::string& text) {
  for (const auto& s : kServices) {
    if (text == s.name) return s.code;
  }
  try {
    std::size_t used = 0;
    unsigned long v = std::stoul(text, &used, 0);
    if (used == text.size() && v <= 0x7F) return static_cast<std::uint8_t>(v);
  } catch (...) {
  }
  return std::nullopt;
}

std::string service_name(std::uint8_t code) {
  for (const auto& s : kServices) {
    if (s.code == code) return s.name;
  }
  char buf[8];
  std::snprintf(buf, sizeof buf, "0x%02X", code);
  return buf;
}

const std::vector<std::uint8_t>& known_services() {
  static const std::vector<std::uint8_t> list = [] {
    std::vector<std::uint8_t> v;
    for (const auto& s : kServices) v.push_back(s.code);
    return v;
  }();
  return list;
}

std::uint16_t type_code(protocol::ValueType t) {
  using protocol::ValueType;
  switch (t) {
    case ValueType::Bool: return 0xC1;
    case ValueType::SInt: return 0xC2;
    case ValueType::Int: return 0xC3;
    case ValueType::DInt: return 0xC4;
    case ValueType::LInt: return 0xC5;
    case ValueType::USInt: return 0xC6;
    case ValueType::UInt: return 0xC7;
    case ValueType::UDInt: return 0xC8;
    case ValueType::ULInt: return 0xC9;
    case ValueType::Real: return 0xCA;
    case ValueType::LReal: return 0xCB;
  }
  return 0;
}

std::optional<protocol::ValueType> type_of_code(std::uint16_t code) {
  using protocol::ValueType;
  for (auto t : {ValueType::Bool, ValueType::SInt, ValueType::Int, ValueType::DInt, ValueType::LInt, ValueType::USInt,
                 ValueType::UInt, ValueType::UDInt, ValueType::ULInt, ValueType::Real, ValueType::LReal}) {
    if (type_code(t) == code) return t;
  }
  return std::nullopt;
}

std::size_t type_size(protocol::ValueType t) {
  int bits = protocol::value_bits(t);
  return bits <= 8 ? 1 : static_cast<std::size_t>(bits / 8);
}

Bytes build_encap(const Encap& e) {
  Bytes out;
  put16(out, e.command);
  put16(out, static_cast<std::uint32_t>(e.data.size()));
  put32(out, e.session);
  put32(out, e.status);
  put64(out, e.context);
  put32(out, e.options);
  out.insert(out.end(), e.data.begin(), e.data.end());
  return out;
}

std::size_t encap_length(const Bytes& buf) {
  if (buf.size() < encap_header) return 0;
  std::size_t n = encap_header + le16(buf, 2);
  return buf.size() >= n ? n : 0;
}

Encap parse_encap(const Bytes& p) {
  Encap e;
  e.command = static_cast<std::uint16_t>(le16(p, 0));
  e.session = le32(p, 4);
  e.status = le32(p, 8);
  e.context = static_cast<std::uint64_t>(le32(p, 12)) | static_cast<std::uint64_t>(le32(p, 16)) << 32;
  e.options = le32(p, 20);
  e.data.assign(p.begin() + encap_header, p.end());
  return e;
}

Bytes build_cpf(const std::vector<CpfItem>& items) {
  Bytes out;
  put16(out, static_cast<std::uint32_t>(items.size()));
  for (const auto& i : items) {
    put16(out, i.type);
    put16(out, static_cast<std::uint32_t>(i.data.size()));
    out.insert(out.end(), i.data.begin(), i.data.end());
  }
  return out;
}

std::optional<std::vector<CpfItem>> parse_cpf(const Bytes& d, std::size_t at) {
  if (at + 2 > d.size()) return std::nullopt;
  std::size_t n = le16(d, at);
  at += 2;
  std::vector<CpfItem> items;
  for (std::size_t i = 0; i < n; ++i) {
    if (at + 4 > d.size()) return std::nullopt;
    CpfItem item;
    item.type = static_cast<std::uint16_t>(le16(d, at));
    std::size_t len = le16(d, at + 2);
    at += 4;
    if (at + len > d.size()) return std::nullopt;
    item.data.assign(d.begin() + static_cast<long>(at), d.begin() + static_cast<long>(at + len));
    at += len;
    items.push_back(std::move(item));
  }
  return items;
}

namespace {
void element_segment(Bytes& out, std::uint32_t i) {
  if (i <= 0xFF) {
    out.push_back(0x28);
    out.push_back(static_cast<std::uint8_t>(i));
  } else if (i <= 0xFFFF) {
    out.push_back(0x29);
    out.push_back(0);
    put16(out, i);
  } else {
    out.push_back(0x2A);
    out.push_back(0);
    put32(out, i);
  }
}
}  // namespace

Bytes symbolic_path(const std::string& tag) {
  Bytes out;
  std::size_t start = 0;
  while (start <= tag.size()) {
    std::size_t dot = tag.find('.', start);
    std::string part = tag.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
    std::string name = part;
    std::vector<std::uint32_t> idx;
    if (auto b = part.find('['); b != std::string::npos) {
      name = part.substr(0, b);
      std::string inside = part.substr(b + 1, part.find(']', b) - b - 1);
      std::size_t p = 0;
      while (p < inside.size()) {
        std::size_t c = inside.find(',', p);
        idx.push_back(static_cast<std::uint32_t>(std::stoul(inside.substr(p, c == std::string::npos ? std::string::npos : c - p))));
        if (c == std::string::npos) break;
        p = c + 1;
      }
    }
    out.push_back(0x91);
    out.push_back(static_cast<std::uint8_t>(name.size()));
    out.insert(out.end(), name.begin(), name.end());
    if (name.size() % 2) out.push_back(0);
    for (auto i : idx) element_segment(out, i);
    if (dot == std::string::npos) break;
    start = dot + 1;
  }
  return out;
}

Bytes logical_path(std::uint32_t class_id, std::uint32_t instance, std::optional<std::uint32_t> attribute) {
  Bytes out;
  auto seg = [&](std::uint8_t small, std::uint32_t v) {
    if (v <= 0xFF) {
      out.push_back(small);
      out.push_back(static_cast<std::uint8_t>(v));
    } else {
      out.push_back(static_cast<std::uint8_t>(small + 1));
      out.push_back(0);
      put16(out, v);
    }
  };
  seg(0x20, class_id);
  seg(0x24, instance);
  if (attribute) seg(0x30, *attribute);
  return out;
}

std::optional<Path> parse_path(const Bytes& b) {
  Path p;
  std::size_t at = 0;
  auto need = [&](std::size_t n) { return at + n <= b.size(); };
  while (at < b.size()) {
    std::uint8_t seg = b[at];
    switch (seg) {
      case 0x91: {
        if (!need(2)) return std::nullopt;
        std::size_t n = b[at + 1];
        if (!need(2 + n)) return std::nullopt;
        std::string name(b.begin() + static_cast<long>(at + 2), b.begin() + static_cast<long>(at + 2 + n));
        p.tag += (p.tag.empty() ? "" : ".") + name;
        at += 2 + n + (n % 2);
        break;
      }
      case 0x28:
        if (!need(2)) return std::nullopt;
        p.elements.push_back(b[at + 1]);
        at += 2;
        break;
      case 0x29:
        if (!need(4)) return std::nullopt;
        p.elements.push_back(le16(b, at + 2));
        at += 4;
        break;
      case 0x2A:
        if (!need(6)) return std::nullopt;
        p.elements.push_back(le32(b, at + 2));
        at += 6;
        break;
      case 0x20: case 0x24: case 0x30:
        if (!need(2)) return std::nullopt;
        (seg == 0x20 ? p.class_id : seg == 0x24 ? p.instance : p.attribute) = b[at + 1];
        at += 2;
        break;
      case 0x21: case 0x25: case 0x31:
        if (!need(4)) return std::nullopt;
        (seg == 0x21 ? p.class_id : seg == 0x25 ? p.instance : p.attribute) = le16(b, at + 2);
        at += 4;
        break;
      default:
        return std::nullopt;
    }
  }
  return p;
}

Bytes build_mr_request(const MrRequest& r) {
  Bytes out{r.service, static_cast<std::uint8_t>(r.path.size() / 2)};
  out.insert(out.end(), r.path.begin(), r.path.end());
  out.insert(out.end(), r.data.begin(), r.data.end());
  return out;
}

std::optional<MrRequest> parse_mr_request(const Bytes& b) {
  if (b.size() < 2) return std::nullopt;
  std::size_t n = static_cast<std::size_t>(b[1]) * 2;
  if (2 + n > b.size()) return std::nullopt;
  MrRequest r;
  r.service = b[0];
  r.path.assign(b.begin() + 2, b.begin() + static_cast<long>(2 + n));
  r.data.assign(b.begin() + static_cast<long>(2 + n), b.end());
  return r;
}

Bytes build_mr_reply(const MrReply& r) {
  Bytes out{r.service, 0, r.general, static_cast<std::uint8_t>(r.extended.size())};
  for (auto e : r.extended) put16(out, e);
  out.insert(out.end(), r.data.begin(), r.data.end());
  return out;
}

std::optional<MrReply> parse_mr_reply(const Bytes& b) {
  if (b.size() < 4) return std::nullopt;
  std::size_t n = b[3];
  if (4 + 2 * n > b.size()) return std::nullopt;
  MrReply r;
  r.service = b[0];
  r.general = b[2];
  for (std::size_t i = 0; i < n; ++i) r.extended.push_back(static_cast<std::uint16_t>(le16(b, 4 + 2 * i)));
  r.data.assign(b.begin() + static_cast<long>(4 + 2 * n), b.end());
  return r;
}

MrReply process(protocol::Memory& m, const Identity& id, const MrRequest& req, std::size_t max_reply) {
  auto path = parse_path(req.path);
  if (!path) return fail(req.service, status::path_segment);
  bool tag_request = req.service == service::read_tag || req.service == service::write_tag ||
                     req.service == service::read_tag_fragmented || req.service == service::write_tag_fragmented;
  // A program scope ("Program:Main") before a class segment
  std::string program;
  if (path->class_id && path->tag.rfind("Program:", 0) == 0 && path->tag.find('.') == std::string::npos) {
    program = path->tag;
    path->tag.clear();
  }
  if (tag_request && path->tag.empty() && path->class_id == 0x6Bu && path->instance) {
    // A tag by its symbol instance (Logix v21 and later; pycomm3 uses it)
    std::size_t i = *path->instance;
    if (i == 0 || i > m.areas().size()) return fail(req.service, status::path_unknown);
    path->tag = m.areas()[i - 1].name;
    if (!program.empty() && path->tag.rfind(program + ".", 0) != 0) return fail(req.service, status::path_unknown);
  }
  if (!path->tag.empty()) return tag_service(m, req, *path, max_reply);
  if (!path->class_id) return fail(req.service, status::path_unknown);
  if (!program.empty() && *path->class_id != 0x6Bu) return fail(req.service, status::path_unknown);
  std::uint32_t cls = *path->class_id;
  std::uint32_t inst = path->instance.value_or(0);
  if (cls == 0x01 && inst == 1) {  // Identity
    Bytes all = identity_attributes(id);
    MrReply r;
    r.service = static_cast<std::uint8_t>(req.service | 0x80);
    if (req.service == service::get_attributes_all) {
      r.data = all;
      return r;
    }
    if (req.service == service::get_attribute_single && path->attribute) {
      // attributes 1..7: vendor, device type, product code, revision, status, serial, name
      static const std::size_t at[] = {0, 2, 4, 6, 8, 10, 14};
      static const std::size_t len[] = {2, 2, 2, 2, 2, 4, 0};
      std::uint32_t a = *path->attribute;
      if (a < 1 || a > 7) return fail(req.service, 0x14);  // attribute not supported
      std::size_t n = a == 7 ? all.size() - 14 : len[a - 1];
      r.data.assign(all.begin() + static_cast<long>(at[a - 1]), all.begin() + static_cast<long>(at[a - 1] + n));
      return r;
    }
    return fail(req.service, status::not_supported);
  }
  if (cls == 0x6B && req.service == service::get_instance_attribute_list) return symbol_list(m, req, program, inst, max_reply);
  if (cls == 0x64 && inst == 1 && req.service == service::get_attributes_all) {  // the program name (Logix)
    MrReply r;
    r.service = static_cast<std::uint8_t>(req.service | 0x80);
    put16(r.data, static_cast<std::uint32_t>(id.product_name.size()));
    r.data.insert(r.data.end(), id.product_name.begin(), id.product_name.end());
    return r;
  }
  if (cls == 0x02 && req.service == service::multiple_service) {
    const Bytes& d = req.data;
    if (d.size() < 2) return fail(req.service, status::not_enough_data);
    std::size_t n = le16(d, 0);
    if (n == 0 || d.size() < 2 + 2 * n) return fail(req.service, status::not_enough_data);
    std::vector<Bytes> replies;
    bool failed = false;
    for (std::size_t i = 0; i < n; ++i) {
      std::size_t from = le16(d, 2 + 2 * i);
      std::size_t to = i + 1 < n ? le16(d, 2 + 2 * (i + 1)) : d.size();
      if (from > to || to > d.size()) return fail(req.service, status::not_enough_data);
      auto inner = parse_mr_request(Bytes(d.begin() + static_cast<long>(from), d.begin() + static_cast<long>(to)));
      MrReply ir = inner ? process(m, id, *inner, max_reply) : fail(0, status::path_segment);
      failed = failed || (ir.general != 0 && ir.general != status::partial);
      replies.push_back(build_mr_reply(ir));
    }
    MrReply r;
    r.service = static_cast<std::uint8_t>(req.service | 0x80);
    r.general = failed ? status::embedded_failure : 0;
    put16(r.data, static_cast<std::uint32_t>(n));
    std::size_t offset = 2 + 2 * n;
    for (const auto& rep : replies) {
      put16(r.data, static_cast<std::uint32_t>(offset));
      offset += rep.size();
    }
    for (const auto& rep : replies) r.data.insert(r.data.end(), rep.begin(), rep.end());
    return r;
  }
  if (cls == 0x06 && req.service == service::unconnected_send) {
    const Bytes& d = req.data;
    if (d.size() < 4) return fail(req.service, status::not_enough_data);
    std::size_t n = le16(d, 2);
    if (4 + n > d.size()) return fail(req.service, status::not_enough_data);
    auto inner = parse_mr_request(Bytes(d.begin() + 4, d.begin() + static_cast<long>(4 + n)));
    if (!inner) return fail(req.service, status::path_segment);
    return process(m, id, *inner, max_reply);  // the route path is not followed: this is the target
  }
  return fail(req.service, cls == 0x01 || cls == 0x02 || cls == 0x06 || cls == 0x6B ? status::not_supported : status::path_unknown);
}

FaultRequest fault_request(const protocol::Memory& m, const MrRequest& req) {
  FaultRequest q;
  q.function = req.service;
  auto path = parse_path(req.path);
  if (!path) return q;
  if (path->class_id == 0x06u && req.service == service::unconnected_send && req.data.size() >= 4) {
    std::size_t n = le16(req.data, 2);
    if (4 + n <= req.data.size()) {
      if (auto inner = parse_mr_request(Bytes(req.data.begin() + 4, req.data.begin() + static_cast<long>(4 + n)))) {
        return fault_request(m, *inner);
      }
    }
    return q;
  }
  if (path->class_id == 0x02u && req.service == service::multiple_service && req.data.size() >= 4) {
    std::size_t n = le16(req.data, 0);
    std::size_t from = le16(req.data, 2);
    std::size_t to = n > 1 && req.data.size() >= 6 ? le16(req.data, 4) : req.data.size();
    if (from < to && to <= req.data.size()) {
      if (auto inner = parse_mr_request(Bytes(req.data.begin() + static_cast<long>(from), req.data.begin() + static_cast<long>(to)))) {
        FaultRequest first = fault_request(m, *inner);
        first.function = req.service;
        return first;
      }
    }
    return q;
  }
  bool scope = path->tag.empty() || (path->tag.rfind("Program:", 0) == 0 && path->tag.find('.') == std::string::npos);
  if (scope && path->class_id == 0x6Bu && path->instance && *path->instance >= 1 && *path->instance <= m.areas().size()) {
    path->tag = m.areas()[*path->instance - 1].name;
  }
  if (path->tag.empty() || m.find(path->tag) < 0) return q;
  q.area = path->tag;
  q.address = path->elements.empty() ? 0 : path->elements[0];
  std::size_t at = req.service == service::write_tag || req.service == service::write_tag_fragmented ? 2 : 0;
  q.count = req.data.size() >= at + 2 ? std::max<std::uint32_t>(le16(req.data, at), 1) : 1;
  return q;
}

Bytes identity_item(const Identity& id, std::uint16_t port) {
  Bytes d;
  put16(d, 1);  // encapsulation protocol version
  d.push_back(0x00);  // socket address, big-endian: AF_INET, port, 0.0.0.0, zero
  d.push_back(0x02);
  d.push_back(static_cast<std::uint8_t>(port >> 8));
  d.push_back(static_cast<std::uint8_t>(port));
  d.resize(d.size() + 12, 0);
  Bytes attrs = identity_attributes(id);
  d.insert(d.end(), attrs.begin(), attrs.end());
  d.push_back(0x03);  // state: operational
  return build_cpf({{0x0C, d}});
}

void put_value(Bytes& out, const protocol::Memory& m, std::size_t area, std::size_t i) {
  auto type = m.areas()[area].type;
  if (type == protocol::ValueType::Real) {
    float f = static_cast<float>(m.get_real(area, i));
    std::uint32_t bits;
    std::memcpy(&bits, &f, 4);
    put32(out, bits);
    return;
  }
  if (type == protocol::ValueType::LReal) {
    double v = m.get_real(area, i);
    std::uint64_t bits;
    std::memcpy(&bits, &v, 8);
    put64(out, bits);
    return;
  }
  auto v = static_cast<std::uint64_t>(m.get(area, i));
  for (std::size_t k = 0; k < type_size(type); ++k) out.push_back(static_cast<std::uint8_t>(v >> (8 * k)));
}

nlohmann::json value_from(const Bytes& d, std::size_t at, protocol::ValueType type) {
  std::size_t n = type_size(type);
  std::uint64_t raw = 0;
  for (std::size_t k = 0; k < n; ++k) raw |= static_cast<std::uint64_t>(d[at + k]) << (8 * k);
  if (type == protocol::ValueType::Real) {
    float f;
    auto bits = static_cast<std::uint32_t>(raw);
    std::memcpy(&f, &bits, 4);
    return static_cast<double>(f);
  }
  if (type == protocol::ValueType::LReal) {
    double v;
    std::memcpy(&v, &raw, 8);
    return v;
  }
  if (type == protocol::ValueType::Bool) return raw != 0 ? 1 : 0;
  if (protocol::is_signed(type)) {
    int bits = static_cast<int>(n * 8);
    std::int64_t v = bits == 64 ? static_cast<std::int64_t>(raw)
                                : static_cast<std::int64_t>(raw << (64 - bits)) >> (64 - bits);
    return v;
  }
  return raw;
}

}  // namespace sekimori::enip
