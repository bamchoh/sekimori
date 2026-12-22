#include "cip.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../byte_order.hpp"
#include "../i18n.hpp"

namespace sekimori::enip {

namespace {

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
    {service::set_attribute_single, "set_attribute_single"},
    {service::get_instance_attribute_list, "get_instance_attribute_list"},
    {service::forward_open, "forward_open"},
    {service::large_forward_open, "large_forward_open"},
    {service::forward_close, "forward_close"},
    {service::read_modify_write, "read_modify_write"},
    {service::get_attribute_list, "get_attribute_list"},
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
  put_le16(out, id.vendor);
  put_le16(out, id.device_type);
  put_le16(out, id.product_code);
  out.push_back(id.major);
  out.push_back(id.minor);
  put_le16(out, id.status);
  put_le32(out, id.serial);
  Bytes name = short_string(id.product_name);
  out.insert(out.end(), name.begin(), name.end());
  return out;
}

// Read Tag / Write Tag (also fragmented) and Read Modify Write on a resolved target.
MrReply tag_service(protocol::Memory& m, const Controller& c, const MrRequest& req, const Controller::Target& t,
                    std::size_t max_reply) {
  const Bytes& d = req.data;
  std::size_t size = c.element_size(t);
  Bytes type = c.type_bytes(t);
  std::lock_guard lock(m.mutex());
  switch (req.service) {
    case service::read_tag:
    case service::read_tag_fragmented: {
      bool fragmented = req.service == service::read_tag_fragmented;
      if (d.size() < (fragmented ? 6u : 2u)) return fail(req.service, status::not_enough_data);
      if (d.size() > (fragmented ? 6u : 2u)) return fail(req.service, status::too_much_data);
      std::size_t count = std::max<std::size_t>(get_le16(d, 0), 1);
      if (count > t.available) return fail(req.service, status::general, {status::ext_range});
      std::size_t offset = fragmented ? get_le32(d, 2) : 0;
      std::size_t total = count * size;
      if (offset > total) return fail(req.service, status::general, {status::ext_range});
      if (max_reply < type.size()) return fail(req.service, status::partial);
      // What does not fit is left out with status 0x06; the client goes on with Read Tag Fragmented.
      std::size_t room = max_reply - type.size();
      if (t.udt < 0) room = room / size * size;  // atomic values are not split
      Bytes all;
      all.reserve(total);
      std::size_t first = offset / size, last = std::min(count, (offset + room + size - 1) / size);
      for (std::size_t i = first; i < last; ++i) c.encode(m, t, i, all);
      std::size_t from = offset - first * size;
      std::size_t bytes = std::min({total - offset, room, all.size() - std::min(all.size(), from)});
      MrReply r;
      r.service = static_cast<std::uint8_t>(req.service | 0x80);
      r.data = type;
      r.data.insert(r.data.end(), all.begin() + static_cast<long>(from), all.begin() + static_cast<long>(from + bytes));
      if (offset + bytes < total) r.general = status::partial;
      return r;
    }
    case service::write_tag:
    case service::write_tag_fragmented: {
      bool fragmented = req.service == service::write_tag_fragmented;
      if (d.size() < 2) return fail(req.service, status::not_enough_data);
      std::size_t tsize = get_le16(d, 0) == kStructType ? 4 : 2;
      std::size_t head = tsize + 2 + (fragmented ? 4 : 0);
      if (d.size() < head) return fail(req.service, status::not_enough_data);
      if (!std::equal(type.begin(), type.end(), d.begin(), d.begin() + static_cast<long>(tsize)) || tsize != type.size()) {
        return fail(req.service, status::general, {status::ext_type});
      }
      std::size_t count = std::max<std::size_t>(get_le16(d, tsize), 1);
      if (count > t.available) return fail(req.service, status::general, {status::ext_range});
      std::size_t offset = fragmented ? get_le32(d, tsize + 2) : 0;
      std::size_t total = count * size;
      std::size_t got = d.size() - head;
      // Bytes after the values of a Write Tag are ignored (pycomm3 1.2 sends its request twice in one
      // message); a fragment must fit.
      if (!fragmented && got > total) got = total;
      if (offset + got > total) return fail(req.service, status::too_much_data);
      if (!fragmented && got < total) return fail(req.service, status::not_enough_data);
      if (t.udt < 0 && (offset % size != 0 || got % size != 0)) return fail(req.service, status::not_enough_data);
      // The elements the bytes touch: read them, lay the bytes over, write them back.
      std::size_t first = offset / size, last = (offset + got + size - 1) / size;
      Bytes all;
      for (std::size_t i = first; i < last; ++i) c.encode(m, t, i, all);
      std::copy(d.begin() + static_cast<long>(head), d.begin() + static_cast<long>(head + got),
                all.begin() + static_cast<long>(offset - first * size));
      for (std::size_t i = first; i < last; ++i) c.decode(m, t, i, all, (i - first) * size);
      MrReply r;
      r.service = static_cast<std::uint8_t>(req.service | 0x80);
      return r;
    }
    case service::read_modify_write: {
      // mask size, OR mask, AND mask: value = (value | OR) & AND, for an integer or a BOOL array's DWORD
      if (d.size() < 2) return fail(req.service, status::not_enough_data);
      std::size_t n = get_le16(d, 0);
      if (t.udt >= 0 || protocol::is_real(t.atomic) || n != size || (!t.dword && t.atomic == protocol::ValueType::Bool)) {
        return fail(req.service, status::general, {status::ext_type});
      }
      if (d.size() < 2 + 2 * n) return fail(req.service, status::not_enough_data);
      Bytes cur;
      c.encode(m, t, 0, cur);
      for (std::size_t k = 0; k < n; ++k) cur[k] = static_cast<std::uint8_t>((cur[k] | d[2 + k]) & d[2 + n + k]);
      c.decode(m, t, 0, cur, 0);
      MrReply r;
      r.service = static_cast<std::uint8_t>(req.service | 0x80);
      return r;
    }
    default:
      return fail(req.service, status::not_supported);
  }
}

// Get_Attribute_List (0x03): value(id, out) appends an attribute's value, or returns false when the
// object does not have it (that attribute's status is then 0x14 and the general status 0x0A).
template <class Value>
MrReply attribute_list(const MrRequest& req, Value value) {
  const Bytes& d = req.data;
  if (d.size() < 2) return fail(req.service, status::not_enough_data);
  std::size_t n = get_le16(d, 0);
  if (d.size() < 2 + 2 * n) return fail(req.service, status::attribute_list_short);
  MrReply r;
  r.service = static_cast<std::uint8_t>(req.service | 0x80);
  put_le16(r.data, static_cast<std::uint32_t>(n));
  for (std::size_t k = 0; k < n; ++k) {
    std::uint32_t id = get_le16(d, 2 + 2 * k);
    Bytes v;
    bool ok = value(id, v);
    put_le16(r.data, id);
    put_le16(r.data, ok ? 0 : status::attribute_not_supported);
    if (ok) r.data.insert(r.data.end(), v.begin(), v.end());
    else r.general = status::attribute_list;
  }
  return r;
}

// Get_Attribute_Single (0x0E), with value as for attribute_list.
template <class Value>
MrReply attribute_single(const MrRequest& req, std::optional<std::uint32_t> id, Value value) {
  MrReply r;
  r.service = static_cast<std::uint8_t>(req.service | 0x80);
  if (!id || !value(*id, r.data)) return fail(req.service, status::attribute_not_supported);
  return r;
}

// An entry of the symbol list: a tag, or a program (tag null).
struct Symbol {
  std::uint32_t instance;
  std::string name;
  const Tag* tag;
};

bool symbol_attribute(const Controller& c, const Symbol& s, std::uint32_t id, Bytes& out) {
  switch (id) {
    case 1:
      put_le16(out, static_cast<std::uint32_t>(s.name.size()));
      out.insert(out.end(), s.name.begin(), s.name.end());
      return true;
    case 2: put_le16(out, s.tag ? c.symbol_type(*s.tag) : 0x1068); return true;  // a program: 0x1068 as in Logix
    case 3: case 5: put_le32(out, 0); return true;  // addresses in the controller: not kept
    // Not documented; clients (pycomm3) take a tag without bit 26 for an alias.
    case 6: put_le32(out, s.tag ? 1u << 26 : 0); return true;
    case 7: put_le16(out, s.tag ? c.symbol_size(*s.tag) : 0); return true;
    case 8:
      put_le32(out, s.tag ? c.symbol_dim(*s.tag) : 0);
      put_le32(out, 0);
      put_le32(out, 0);
      return true;
    case 10: out.push_back(0); return true;  // external access: read / write
    default: return false;
  }
}

// The symbols of one scope. Controller scope (program empty) has the tags without "Program:"
// and one entry for each program ("Program:Main", as Logix does); a program's scope has its tags
// ("Program:Main.Step" as "Step"). Tags keep their index + 1 as the instance; programs come after.
std::vector<Symbol> symbols_of(const Controller& c, const std::string& program) {
  std::vector<Symbol> symbols;
  std::vector<std::string> programs;
  for (std::size_t i = 0; i < c.tags.size(); ++i) {
    const std::string& name = c.tags[i].name;
    const std::string prog = program_of(name);
    const auto instance = static_cast<std::uint32_t>(i + 1);
    if (!program.empty()) {
      if (same_name(prog, program) && name.size() > prog.size() + 1) symbols.push_back({instance, name.substr(prog.size() + 1), &c.tags[i]});
    } else if (prog.empty()) {
      symbols.push_back({instance, name, &c.tags[i]});
    } else if (std::none_of(programs.begin(), programs.end(), [&](const std::string& p) { return same_name(p, prog); })) {
      programs.push_back(prog);
    }
  }
  for (std::size_t k = 0; k < programs.size(); ++k)
    symbols.push_back({static_cast<std::uint32_t>(c.tags.size() + 1 + k), programs[k], nullptr});
  return symbols;
}

// The symbol object (class 0x6B): Get Instance Attribute List from instance `inst` on, in as many
// replies as it takes (status 0x06: go on from the last instance + 1), and the attributes of one symbol.
MrReply symbol_service(const Controller& c, const MrRequest& req, const std::string& program, const Path& path,
                       std::size_t max_reply) {
  const std::uint32_t inst = path.instance.value_or(0);
  const auto symbols = symbols_of(c, program);
  if (!program.empty() && symbols.empty()) return fail(req.service, status::path_unknown);
  if (req.service == service::get_attribute_list || req.service == service::get_attribute_single) {
    if (inst == 0) return fail(req.service, status::not_supported);  // the class's own attributes
    auto s = std::find_if(symbols.begin(), symbols.end(), [&](const Symbol& x) { return x.instance == inst; });
    if (s == symbols.end()) return fail(req.service, status::path_unknown);
    auto value = [&](std::uint32_t id, Bytes& out) { return symbol_attribute(c, *s, id, out); };
    return req.service == service::get_attribute_list ? attribute_list(req, value) : attribute_single(req, path.attribute, value);
  }
  if (req.service != service::get_instance_attribute_list) return fail(req.service, status::not_supported);
  const Bytes& d = req.data;
  if (d.size() < 2) return fail(req.service, status::not_enough_data);
  std::size_t n = get_le16(d, 0);
  if (d.size() != 2 + 2 * n) return fail(req.service, n * 2 + 2 > d.size() ? status::not_enough_data : status::too_much_data);
  MrReply r;
  r.service = static_cast<std::uint8_t>(req.service | 0x80);
  for (const auto& s : symbols) {
    if (s.instance < inst) continue;
    Bytes entry;
    put_le32(entry, s.instance);
    for (std::size_t k = 0; k < n; ++k) {
      if (!symbol_attribute(c, s, get_le16(d, 2 + 2 * k), entry)) put_le32(entry, 0);
    }
    if (r.data.size() + entry.size() > max_reply) {
      r.general = status::partial;
      break;
    }
    r.data.insert(r.data.end(), entry.begin(), entry.end());
  }
  return r;
}

// Class 0xAC, instance 1: HMIs poll attributes 1, 2, 3, 4 and 10 and read the tag list again when
// one of them changes. 1 is the number of online edits, 2 is always 1, 3, 4 and 10 are times of the
// download and the project file. The last three are made from the definitions here, so a server
// started with other tags or structures looks like a new download.
bool change_attribute(const Controller& c, std::uint32_t id, Bytes& out) {
  switch (id) {
    case 1: put_le16(out, 0); return true;
    case 2: put_le16(out, 1); return true;
    case 3: case 4: case 10: put_le32(out, c.definition_id()); return true;
    default: return false;
  }
}

// The template object (class 0x6C), instance = a structure's template instance:
// Get_Attribute_List (1 handle, 2 member count, 4 definition size in words, 5 structure size) and
// Read Template (offset, bytes) of the member info and names.
MrReply template_service(const Controller& c, const MrRequest& req, std::uint32_t inst, std::size_t max_reply) {
  const Udt* u = nullptr;
  for (const auto& x : c.udts) {
    if (x.instance == inst) u = &x;
  }
  if (!u) return fail(req.service, status::path_unknown);
  const Bytes& d = req.data;
  MrReply r;
  r.service = static_cast<std::uint8_t>(req.service | 0x80);
  const std::size_t padded = (u->template_data.size() + 3) / 4 * 4;
  if (req.service == service::get_attribute_list) {
    return attribute_list(req, [&](std::uint32_t id, Bytes& out) {
      switch (id) {
        case 1: put_le16(out, u->handle); return true;
        case 2: put_le16(out, static_cast<std::uint32_t>(u->members.size())); return true;
        // Attribute 3 is not documented; controllers answer two bytes (pylogix reads past it as a UINT).
        case 3: put_le16(out, 0); return true;
        // The definition size in 32-bit words: the template (padded to 4 bytes) + 20. Clients read
        // words * 4 - 23 rounded up to 4 (libplctag, pylogix) or words * 4 - 21 (pycomm3) bytes.
        case 4: put_le32(out, static_cast<std::uint32_t>(padded / 4 + 5)); return true;
        case 5: put_le32(out, u->size); return true;
        default: return false;
      }
    });
  }
  if (req.service == service::read_tag) {
    if (d.size() < 6) return fail(req.service, status::not_enough_data);
    std::size_t offset = get_le32(d, 0), want = get_le16(d, 4);
    Bytes t = u->template_data;
    t.resize(padded, 0);
    if (offset > t.size()) return fail(req.service, status::too_much_data);
    std::size_t bytes = std::min({want, t.size() - offset, max_reply / 4 * 4});
    r.data.assign(t.begin() + static_cast<long>(offset), t.begin() + static_cast<long>(offset + bytes));
    if (offset + bytes < t.size() && bytes < want) r.general = status::partial;
    return r;
  }
  return fail(req.service, status::not_supported);
}

bool is_tag_service(std::uint8_t s) {
  return s == service::read_tag || s == service::write_tag || s == service::read_tag_fragmented ||
         s == service::write_tag_fragmented || s == service::read_modify_write;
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
    case 0x0A: name = tr("attribute list error"); break;
    case 0x13: name = tr("not enough data"); break;
    case 0x14: name = tr("attribute not supported"); break;
    case 0x15: name = tr("too much data"); break;
    case 0x1C: name = tr("attribute list too short"); break;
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
    if (general == status::connection_failure) {
      switch (e) {
        case 0x0100: out += ": " + tr("connection in use or duplicate Forward Open"); break;
        case 0x0103: out += ": " + tr("transport class and trigger not supported"); break;
        case 0x0106: out += ": " + tr("ownership conflict"); break;
        case 0x0107: out += ": " + tr("connection not found"); break;
        case 0x0108: out += ": " + tr("invalid network connection parameter"); break;
        case 0x0109: out += ": " + tr("invalid connection size"); break;
        case 0x0110: out += ": " + tr("target for connection not configured"); break;
        case 0x0111: out += ": " + tr("RPI not supported"); break;
        case 0x0117: out += ": " + tr("invalid connection point"); break;
        case 0x0119: out += ": " + tr("non-listen only connection not opened"); break;
        case 0x0203: out += ": " + tr("connection timed out"); break;
        case 0x0315: out += ": " + tr("invalid segment in connection path"); break;
        default: break;
      }
    }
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
  put_le16(out, e.command);
  put_le16(out, static_cast<std::uint32_t>(e.data.size()));
  put_le32(out, e.session);
  put_le32(out, e.status);
  put_le64(out, e.context);
  put_le32(out, e.options);
  out.insert(out.end(), e.data.begin(), e.data.end());
  return out;
}

std::size_t encap_length(const Bytes& buf) {
  if (buf.size() < encap_header) return 0;
  std::size_t n = encap_header + get_le16(buf, 2);
  return buf.size() >= n ? n : 0;
}

Encap parse_encap(const Bytes& p) {
  Encap e;
  e.command = static_cast<std::uint16_t>(get_le16(p, 0));
  e.session = get_le32(p, 4);
  e.status = get_le32(p, 8);
  e.context = static_cast<std::uint64_t>(get_le32(p, 12)) | static_cast<std::uint64_t>(get_le32(p, 16)) << 32;
  e.options = get_le32(p, 20);
  e.data.assign(p.begin() + encap_header, p.end());
  return e;
}

Bytes build_cpf(const std::vector<CpfItem>& items) {
  Bytes out;
  put_le16(out, static_cast<std::uint32_t>(items.size()));
  for (const auto& i : items) {
    put_le16(out, i.type);
    put_le16(out, static_cast<std::uint32_t>(i.data.size()));
    out.insert(out.end(), i.data.begin(), i.data.end());
  }
  return out;
}

std::optional<std::vector<CpfItem>> parse_cpf(const Bytes& d, std::size_t at) {
  if (at + 2 > d.size()) return std::nullopt;
  std::size_t n = get_le16(d, at);
  at += 2;
  std::vector<CpfItem> items;
  for (std::size_t i = 0; i < n; ++i) {
    if (at + 4 > d.size()) return std::nullopt;
    CpfItem item;
    item.type = static_cast<std::uint16_t>(get_le16(d, at));
    std::size_t len = get_le16(d, at + 2);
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
    put_le16(out, i);
  } else {
    out.push_back(0x2A);
    out.push_back(0);
    put_le32(out, i);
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
      put_le16(out, v);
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
        p.segments.push_back({name, {}});
        at += 2 + n + (n % 2);
        break;
      }
      case 0x28:
        if (!need(2)) return std::nullopt;
        p.elements.push_back(b[at + 1]);
        if (!p.segments.empty()) p.segments.back().index.push_back(b[at + 1]);
        at += 2;
        break;
      case 0x29:
        if (!need(4)) return std::nullopt;
        p.elements.push_back(get_le16(b, at + 2));
        if (!p.segments.empty()) p.segments.back().index.push_back(get_le16(b, at + 2));
        at += 4;
        break;
      case 0x2A:
        if (!need(6)) return std::nullopt;
        p.elements.push_back(get_le32(b, at + 2));
        if (!p.segments.empty()) p.segments.back().index.push_back(get_le32(b, at + 2));
        at += 6;
        break;
      case 0x20: case 0x24: case 0x30:
        if (!need(2)) return std::nullopt;
        (seg == 0x20 ? p.class_id : seg == 0x24 ? p.instance : p.attribute) = b[at + 1];
        if (seg == 0x24 && p.class_id == 0x6Bu) p.segments.push_back({"@" + std::to_string(b[at + 1]), {}});
        at += 2;
        break;
      case 0x21: case 0x25: case 0x31:
        if (!need(4)) return std::nullopt;
        (seg == 0x21 ? p.class_id : seg == 0x25 ? p.instance : p.attribute) = get_le16(b, at + 2);
        if (seg == 0x25 && p.class_id == 0x6Bu) p.segments.push_back({"@" + std::to_string(get_le16(b, at + 2)), {}});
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
  for (auto e : r.extended) put_le16(out, e);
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
  for (std::size_t i = 0; i < n; ++i) r.extended.push_back(static_cast<std::uint16_t>(get_le16(b, 4 + 2 * i)));
  r.data.assign(b.begin() + static_cast<long>(4 + 2 * n), b.end());
  return r;
}

MrReply process(protocol::Memory& m, const Controller& c, const MrRequest& req, std::size_t max_reply) {
  const Identity& id = c.identity;
  auto path = parse_path(req.path);
  if (!path) return fail(req.service, status::path_segment);
  // A program scope ("Program:Main") before a class segment
  std::string program;
  if (path->class_id && path->segments.size() >= 1 && !program_of(path->segments[0].name).empty() &&
      path->segments[0].name.find('.') == std::string::npos && path->segments[0].index.empty()) {
    program = path->segments[0].name;
  }
  if (!path->segments.empty() && is_tag_service(req.service)) {
    std::uint16_t ext = 0;
    auto t = c.resolve(path->segments, &ext);
    if (!t) return ext ? fail(req.service, status::general, {ext}) : fail(req.service, status::path_unknown);
    return tag_service(m, c, req, *t, max_reply);
  }
  if (!path->class_id && !path->segments.empty()) return fail(req.service, status::not_supported);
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
    auto value = [&](std::uint32_t a, Bytes& out) {
      // attributes 1..7: vendor, device type, product code, revision, status, serial, name
      static const std::size_t at[] = {0, 2, 4, 6, 8, 10, 14};
      if (a < 1 || a > 7) return false;
      out.insert(out.end(), all.begin() + static_cast<long>(at[a - 1]), a == 7 ? all.end() : all.begin() + static_cast<long>(at[a]));
      return true;
    };
    if (req.service == service::get_attribute_list) return attribute_list(req, value);
    if (req.service == service::get_attribute_single && path->attribute) return attribute_single(req, path->attribute, value);
    return fail(req.service, status::not_supported);
  }
  if (cls == 0x6B) return symbol_service(c, req, program, *path, max_reply);
  if (cls == 0xAC && inst == 1) {
    auto value = [&](std::uint32_t a, Bytes& out) { return change_attribute(c, a, out); };
    if (req.service == service::get_attribute_list) return attribute_list(req, value);
    if (req.service == service::get_attribute_single) return attribute_single(req, path->attribute, value);
    return fail(req.service, status::not_supported);
  }
  if (cls == 0x6C) return template_service(c, req, inst, max_reply);
  if (cls == 0x64 && inst == 1 && req.service == service::get_attributes_all) {  // the program name (Logix)
    MrReply r;
    r.service = static_cast<std::uint8_t>(req.service | 0x80);
    put_le16(r.data, static_cast<std::uint32_t>(id.product_name.size()));
    r.data.insert(r.data.end(), id.product_name.begin(), id.product_name.end());
    return r;
  }
  if (cls == 0x02 && req.service == service::multiple_service) {
    const Bytes& d = req.data;
    if (d.size() < 2) return fail(req.service, status::not_enough_data);
    std::size_t n = get_le16(d, 0);
    if (n == 0 || d.size() < 2 + 2 * n) return fail(req.service, status::not_enough_data);
    std::vector<Bytes> replies;
    bool failed = false;
    // The replies share one packet: each gets what the ones before it left, less the headers to come.
    const std::size_t headers = 2 + 6 * n;  // the count; an offset and a reply header each
    std::size_t left = max_reply > headers ? max_reply - headers : 0;
    for (std::size_t i = 0; i < n; ++i) {
      std::size_t from = get_le16(d, 2 + 2 * i);
      std::size_t to = i + 1 < n ? get_le16(d, 2 + 2 * (i + 1)) : d.size();
      if (from > to || to > d.size()) return fail(req.service, status::not_enough_data);
      auto inner = parse_mr_request(Bytes(d.begin() + static_cast<long>(from), d.begin() + static_cast<long>(to)));
      MrReply ir = inner ? process(m, c, *inner, left) : fail(0, status::path_segment);
      left -= std::min(left, 2 * ir.extended.size() + ir.data.size());
      failed = failed || (ir.general != 0 && ir.general != status::partial);
      replies.push_back(build_mr_reply(ir));
    }
    MrReply r;
    r.service = static_cast<std::uint8_t>(req.service | 0x80);
    r.general = failed ? status::embedded_failure : 0;
    put_le16(r.data, static_cast<std::uint32_t>(n));
    std::size_t offset = 2 + 2 * n;
    for (const auto& rep : replies) {
      put_le16(r.data, static_cast<std::uint32_t>(offset));
      offset += rep.size();
    }
    for (const auto& rep : replies) r.data.insert(r.data.end(), rep.begin(), rep.end());
    return r;
  }
  if (cls == 0x06 && req.service == service::unconnected_send) {
    const Bytes& d = req.data;
    if (d.size() < 4) return fail(req.service, status::not_enough_data);
    std::size_t n = get_le16(d, 2);
    if (4 + n > d.size()) return fail(req.service, status::not_enough_data);
    auto inner = parse_mr_request(Bytes(d.begin() + 4, d.begin() + static_cast<long>(4 + n)));
    if (!inner) return fail(req.service, status::path_segment);
    return process(m, c, *inner, max_reply);  // the route path is not followed: this is the target
  }
  return fail(req.service, cls == 0x01 || cls == 0x02 || cls == 0x06 ? status::not_supported : status::path_unknown);
}

FaultRequest fault_request(const protocol::Memory& m, const Controller& c, const MrRequest& req) {
  FaultRequest q;
  q.function = req.service;
  auto path = parse_path(req.path);
  if (!path) return q;
  if (path->class_id == 0x06u && req.service == service::unconnected_send && req.data.size() >= 4) {
    std::size_t n = get_le16(req.data, 2);
    if (4 + n <= req.data.size()) {
      if (auto inner = parse_mr_request(Bytes(req.data.begin() + 4, req.data.begin() + static_cast<long>(4 + n)))) {
        return fault_request(m, c, *inner);
      }
    }
    return q;
  }
  if (path->class_id == 0x02u && req.service == service::multiple_service && req.data.size() >= 4) {
    std::size_t n = get_le16(req.data, 0);
    std::size_t from = get_le16(req.data, 2);
    std::size_t to = n > 1 && req.data.size() >= 6 ? get_le16(req.data, 4) : req.data.size();
    if (from < to && to <= req.data.size()) {
      if (auto inner = parse_mr_request(Bytes(req.data.begin() + static_cast<long>(from), req.data.begin() + static_cast<long>(to)))) {
        FaultRequest first = fault_request(m, c, *inner);
        first.function = req.service;
        return first;
      }
    }
    return q;
  }
  // A tag: the area of its first leaf (a structure: its first member), from the element.
  if (path->segments.empty() || !is_tag_service(req.service)) return q;
  auto t = c.resolve(path->segments, nullptr);
  if (!t || t->leaves.empty() || t->leaves[0].area >= m.areas().size()) return q;
  q.area = m.areas()[t->leaves[0].area].name;
  q.address = static_cast<std::uint32_t>(t->leaves[0].base);
  std::size_t at = 0;
  if (req.service == service::write_tag || req.service == service::write_tag_fragmented) {
    at = req.data.size() >= 2 && get_le16(req.data, 0) == kStructType ? 4 : 2;
  }
  std::uint32_t n = req.service != service::read_modify_write && req.data.size() >= at + 2 ? std::max<std::uint32_t>(get_le16(req.data, at), 1) : 1;
  q.count = t->dword ? n * 32 : n;
  return q;
}

Bytes identity_item(const Identity& id, std::uint16_t port, std::uint32_t ip) {
  Bytes d;
  put_le16(d, 1);  // encapsulation protocol version
  d.push_back(0x00);  // socket address, big-endian: AF_INET, port, address, zero
  d.push_back(0x02);
  d.push_back(static_cast<std::uint8_t>(port >> 8));
  d.push_back(static_cast<std::uint8_t>(port));
  for (int shift = 24; shift >= 0; shift -= 8) d.push_back(static_cast<std::uint8_t>(ip >> shift));
  d.resize(d.size() + 8, 0);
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
    put_le32(out, bits);
    return;
  }
  if (type == protocol::ValueType::LReal) {
    double v = m.get_real(area, i);
    std::uint64_t bits;
    std::memcpy(&bits, &v, 8);
    put_le64(out, bits);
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
