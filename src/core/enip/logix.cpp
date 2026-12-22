#include "logix.hpp"

#include <algorithm>
#include <cstring>

#include "../byte_order.hpp"
#include "../i18n.hpp"
#include "cip.hpp"

namespace sekimori::enip {

namespace {

using protocol::ValueType;

std::uint32_t round_up(std::uint32_t v, std::uint32_t a) { return (v + a - 1) / a * a; }

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

constexpr std::uint32_t kFnvStart = 2166136261u;
template <class Range>
std::uint32_t fnv1a(std::uint32_t h, const Range& data) {
  for (auto b : data) h = (h ^ static_cast<std::uint8_t>(b)) * 16777619u;
  return h;
}

// FNV-1a folded to 16 bits: a stable structure handle (Logix uses a CRC of the definition).
std::uint16_t handle_of(const Bytes& data) {
  std::uint32_t h = fnv1a(kFnvStart, data);
  auto v = static_cast<std::uint16_t>((h >> 16) ^ (h & 0xFFFF));
  return v == kStringHandle || v == 0 ? static_cast<std::uint16_t>(v + 1) : v;
}

}  // namespace

bool same_name(const std::string& a, const std::string& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lower(x) == lower(y); });
}

std::string program_of(const std::string& tag) {
  return same_name(tag.substr(0, 8), "Program:") ? tag.substr(0, tag.find('.')) : "";
}

std::optional<TypeText> parse_type_text(const std::string& text) {
  TypeText t;
  std::string s = text;
  while (!s.empty() && s.back() == ' ') s.pop_back();
  auto b = s.find('[');
  if (b == std::string::npos) {
    t.name = s;
  } else {
    if (s.back() != ']') return std::nullopt;
    std::string n = s.substr(b + 1, s.size() - b - 2);
    if (n.empty() || n.size() > 6 || n.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    t.dim = static_cast<std::uint32_t>(std::stoul(n));
    if (t.dim == 0) return std::nullopt;
    t.name = s.substr(0, b);
  }
  if (t.name.empty() || t.name.find_first_of("[] \t") != std::string::npos) return std::nullopt;
  return t;
}

int Controller::find_udt(const std::string& name) const {
  for (std::size_t i = 0; i < udts.size(); ++i) {
    if (same_name(udts[i].name, name)) return static_cast<int>(i);
  }
  return -1;
}

void Controller::layout(Udt& u) {
  std::vector<Member> decl = std::move(u.members);
  u.members.clear();
  u.leaves.clear();
  std::uint32_t offset = 0, align = 4;
  int host = -1, host_bits = 0, hosts = 0;
  for (auto m : decl) {
    if (m.udt < 0 && m.atomic == ValueType::Bool && m.dim == 0) {
      if (host < 0 || host_bits == 8) {
        Member h;
        h.name = "ZZZZZZZZZZ" + u.name + std::to_string(hosts++);
        h.atomic = ValueType::SInt;
        h.offset = offset++;
        h.hidden = true;
        u.members.push_back(h);
        host = static_cast<int>(u.members.size()) - 1;
        host_bits = 0;
      }
      m.offset = u.members[static_cast<std::size_t>(host)].offset;
      m.bit = host_bits++;
      m.first_leaf = u.leaves.size();
      m.leaf_count = 1;
      u.leaves.push_back({"." + m.name, ValueType::Bool, 1});
      u.members.push_back(m);
      continue;
    }
    host = -1;
    std::uint32_t n = std::max<std::uint32_t>(m.dim, 1);
    std::uint32_t a, size;
    if (m.udt >= 0) {
      const Udt& sub = udts[static_cast<std::size_t>(m.udt)];
      a = sub.align;
      size = sub.size;
    } else {
      size = static_cast<std::uint32_t>(type_size(m.atomic));
      a = m.dim > 0 ? std::max<std::uint32_t>(size, 4) : size;  // an array begins on a 32-bit boundary
    }
    offset = round_up(offset, a);
    m.offset = offset;
    offset += size * n;
    align = std::max(align, a);
    m.first_leaf = u.leaves.size();
    if (m.udt >= 0) {
      for (const auto& l : udts[static_cast<std::size_t>(m.udt)].leaves) u.leaves.push_back({"." + m.name + l.path, l.type, l.count * n});
    } else {
      u.leaves.push_back({"." + m.name, m.atomic, n});
    }
    m.leaf_count = u.leaves.size() - m.first_leaf;
    u.members.push_back(m);
  }
  u.align = align;
  u.size = round_up(std::max<std::uint32_t>(offset, 1), align);

  // The template: member info (bit or array size, type, offset; bit 13 of the type: an array), then "Name;n..." and the member names.
  Bytes d;
  for (const auto& m : u.members) {
    put_le16(d, m.bit >= 0 ? static_cast<std::uint32_t>(m.bit) : m.dim);
    const std::uint32_t array = m.dim > 0 ? 0x2000u : 0u;
    if (m.udt >= 0) {
      put_le16(d, 0x8000u | array | udts[static_cast<std::size_t>(m.udt)].instance);
    } else {
      put_le16(d, array | type_code(m.atomic));
    }
    put_le32(d, m.offset);
  }
  // After ";n" controllers put two bytes per member; pylogix reads the low two bits of the second as
  // the access (3 read/write, 0 internal). Not documented: printable bytes that are never 0 or ';'.
  std::string names = u.template_name + ";n";
  for (const auto& m : u.members) {
    names += 'F';
    names += m.hidden ? '@' : 'C';
  }
  d.insert(d.end(), names.begin(), names.end());
  d.push_back(0);
  for (const auto& m : u.members) {
    d.insert(d.end(), m.name.begin(), m.name.end());
    d.push_back(0);
  }
  u.template_data = std::move(d);
  if (u.handle == 0) u.handle = handle_of(u.template_data);
}

std::string Controller::add_udt(const std::string& name, const std::vector<MemberDecl>& members) {
  if (udts.empty()) {
    // STRING: the built-in ASCIISTRING82 (LEN DINT, DATA SINT[82]; 88 bytes).
    Udt s;
    s.name = "STRING";
    s.template_name = "ASCIISTRING82";
    s.handle = kStringHandle;
    s.instance = kStringHandle;
    Member len;
    len.name = "LEN";
    len.atomic = ValueType::DInt;
    Member data;
    data.name = "DATA";
    data.atomic = ValueType::SInt;
    data.dim = 82;
    s.members = {len, data};
    layout(s);
    udts.push_back(std::move(s));
  }
  if (name.empty()) return "";
  if (find_udt(name) >= 0 || protocol::parse_value_type(name)) return tr("type \"{0}\" is defined twice", name);
  if (members.empty()) return tr("type \"{0}\" has no members", name);
  Udt u;
  u.name = name;
  u.template_name = name;
  u.instance = static_cast<std::uint16_t>(0x100 + udts.size());
  for (const auto& md : members) {
    auto tt = parse_type_text(md.type);
    if (!tt) return tr("member \"{0}\" of \"{1}\": \"{2}\" is not a type (REAL, \"DINT[4]\", STRING, a type above)", md.name, name, md.type);
    if (md.name.empty() || md.name.find_first_of(".[] \t") != std::string::npos) return tr("\"{0}\" is not a member name", md.name);
    for (const auto& m : u.members) {
      if (same_name(m.name, md.name)) return tr("member \"{0}\" of \"{1}\" is there twice", md.name, name);
    }
    Member m;
    m.name = md.name;
    m.dim = tt->dim;
    if (auto at = protocol::parse_value_type(tt->name)) {
      if (*at == ValueType::Bool && tt->dim > 0) return tr("member \"{0}\" of \"{1}\": BOOL arrays inside a structure are not supported", md.name, name);
      m.atomic = *at;
    } else {
      int k = find_udt(tt->name);
      if (k < 0) return tr("member \"{0}\" of \"{1}\": unknown type \"{2}\" (define it before)", md.name, name, tt->name);
      m.udt = k;
    }
    u.members.push_back(m);
  }
  layout(u);
  udts.push_back(std::move(u));
  return "";
}

std::string Controller::add_tag(const std::string& name, const std::string& type) {
  if (udts.empty()) add_udt("", {});
  if (name.empty() || name.find_first_of("[] \t") != std::string::npos) return tr("\"{0}\" is not a tag name (Speed, Counts[3], Program:Main.Count)", name);
  for (const auto& t : tags) {
    if (same_name(t.name, name)) return tr("tag \"{0}\" is declared twice", name);
  }
  auto tt = parse_type_text(type);
  if (!tt || tt->dim > 65536) return tr("\"{0}\" is not a tag type (REAL, \"DINT[10]\", \"BOOL[32]\", STRING, a type of types:)", type);
  Tag t;
  t.name = name;
  t.dim = tt->dim;
  if (auto at = protocol::parse_value_type(tt->name)) {
    t.atomic = *at;
    if (t.atomic == ValueType::Bool && t.dim > 0) t.dim = round_up(t.dim, 32);  // Logix: whole DWORDs
  } else {
    int k = find_udt(tt->name);
    if (k < 0) return tr("unknown type \"{0}\" (BOOL, SINT, INT, DINT, LINT, USINT, UINT, UDINT, ULINT, REAL, LREAL, STRING, or one in types:)", tt->name);
    t.udt = k;
  }
  t.first_area = 0;
  for (const auto& o : tags) t.first_area += o.udt >= 0 ? udts[static_cast<std::size_t>(o.udt)].leaves.size() : 1;
  tags.push_back(t);
  return "";
}

std::vector<protocol::AreaInfo> Controller::areas() const {
  std::vector<protocol::AreaInfo> out;
  for (const auto& t : tags) {
    std::uint32_t n = std::max<std::uint32_t>(t.dim, 1);
    if (t.udt < 0) {
      out.push_back({t.name, t.atomic, n});
    } else {
      for (const auto& l : udts[static_cast<std::size_t>(t.udt)].leaves) out.push_back({t.name + l.path, l.type, l.count * n});
    }
  }
  return out;
}

const Tag* Controller::tag_by_instance(std::uint32_t instance) const {
  return instance >= 1 && instance <= tags.size() ? &tags[instance - 1] : nullptr;
}

std::optional<Controller::Target> Controller::resolve(const std::vector<Segment>& path, std::uint16_t* ext) const {
  if (ext) *ext = 0;
  if (path.empty()) return std::nullopt;
  std::size_t at = 0;
  const Tag* tag = nullptr;
  std::vector<std::uint32_t> index;
  std::string first = path[0].name;
  if (!program_of(first).empty() && first.find('.') == std::string::npos && path.size() > 1 && path[0].index.empty()) {
    if (path[1].name.rfind('@', 0) == 0) {
      tag = tag_by_instance(static_cast<std::uint32_t>(std::stoul(path[1].name.substr(1))));
      if (tag && !same_name(program_of(tag->name), first)) tag = nullptr;
    } else {
      std::string name = first + "." + path[1].name;
      for (const auto& t : tags) {
        if (same_name(t.name, name)) tag = &t;
      }
    }
    index = path[1].index;
    at = 2;
  } else {
    if (first.rfind('@', 0) == 0) {
      tag = tag_by_instance(static_cast<std::uint32_t>(std::stoul(first.substr(1))));
    } else {
      for (const auto& t : tags) {
        if (same_name(t.name, first)) tag = &t;
      }
    }
    index = path[0].index;
    at = 1;
  }
  if (!tag) return std::nullopt;

  Target t;
  t.tag = tag;
  t.atomic = tag->atomic;
  t.udt = tag->udt;
  std::uint32_t dim = tag->dim;
  if (tag->udt >= 0) {
    const auto& u = udts[static_cast<std::size_t>(tag->udt)];
    for (std::size_t j = 0; j < u.leaves.size(); ++j) t.leaves.push_back({tag->first_area + j, 0, u.leaves[j].count});
  } else if (tag->atomic == ValueType::Bool && dim > 0) {
    t.dword = true;
    dim /= 32;
    t.leaves.push_back({tag->first_area, 0, 32});
  } else {
    t.leaves.push_back({tag->first_area, 0, 1});
  }
  auto apply = [&](const std::vector<std::uint32_t>& idx) -> bool {
    if (idx.empty()) {
      t.available = std::max<std::uint32_t>(dim, 1);
      return true;
    }
    if (dim == 0 || idx.size() > 1) return false;
    if (idx[0] >= dim) {
      if (ext) *ext = status::ext_range;
      return false;
    }
    for (auto& b : t.leaves) b.base += idx[0] * b.stride;
    t.available = dim - idx[0];
    dim = 0;
    return true;
  };
  if (!apply(index)) return std::nullopt;
  for (; at < path.size(); ++at) {
    if (t.udt < 0 || dim > 0) return std::nullopt;  // members of a structure value only
    const auto& u = udts[static_cast<std::size_t>(t.udt)];
    const Member* m = nullptr;
    for (const auto& mm : u.members) {
      if (!mm.hidden && same_name(mm.name, path[at].name)) m = &mm;
    }
    if (!m) return std::nullopt;
    std::vector<Target::Bind> leaves;
    std::uint32_t n = std::max<std::uint32_t>(m->dim, 1);
    for (std::size_t j = 0; j < m->leaf_count; ++j) {
      const auto& b = t.leaves[m->first_leaf + j];
      leaves.push_back({b.area, b.base, u.leaves[m->first_leaf + j].count / n});
    }
    t.leaves = std::move(leaves);
    t.atomic = m->atomic;
    t.udt = m->udt;
    t.dword = false;
    dim = m->dim;
    if (!apply(path[at].index)) return std::nullopt;
  }
  return t;
}

std::size_t Controller::element_size(const Target& t) const {
  if (t.dword) return 4;
  if (t.udt >= 0) return udts[static_cast<std::size_t>(t.udt)].size;
  return type_size(t.atomic);
}

Bytes Controller::type_bytes(const Target& t) const {
  Bytes out;
  if (t.udt >= 0) {
    put_le16(out, kStructType);
    put_le16(out, udts[static_cast<std::size_t>(t.udt)].handle);
  } else {
    put_le16(out, t.dword ? kDword : type_code(t.atomic));
  }
  return out;
}

void Controller::encode_udt(const protocol::Memory& m, const Udt& u, const std::vector<Target::Bind>& b, std::size_t i,
                            Bytes& out, std::size_t at) const {
  for (const auto& mem : u.members) {
    if (mem.hidden) continue;
    if (mem.bit >= 0) {
      const auto& lb = b[mem.first_leaf];
      if (m.get(lb.area, lb.base + i * lb.stride) != 0) out[at + mem.offset] |= static_cast<std::uint8_t>(1u << mem.bit);
      continue;
    }
    std::uint32_t n = std::max<std::uint32_t>(mem.dim, 1);
    if (mem.udt < 0) {
      const auto& lb = b[mem.first_leaf];
      std::size_t size = type_size(mem.atomic);
      for (std::uint32_t k = 0; k < n; ++k) {
        Bytes v;
        put_value(v, m, lb.area, lb.base + i * lb.stride + k);
        std::memcpy(out.data() + at + mem.offset + k * size, v.data(), size);
      }
      continue;
    }
    const Udt& sub = udts[static_cast<std::size_t>(mem.udt)];
    for (std::uint32_t k = 0; k < n; ++k) {
      std::vector<Target::Bind> sb;
      for (std::size_t j = 0; j < sub.leaves.size(); ++j) {
        const auto& lb = b[mem.first_leaf + j];
        sb.push_back({lb.area, lb.base + i * lb.stride + k * sub.leaves[j].count, sub.leaves[j].count});
      }
      encode_udt(m, sub, sb, 0, out, at + mem.offset + k * sub.size);
    }
  }
}

void Controller::decode_udt(protocol::Memory& m, const Udt& u, const std::vector<Target::Bind>& b, std::size_t i,
                            const Bytes& d, std::size_t at) const {
  for (const auto& mem : u.members) {
    if (mem.hidden) continue;
    if (mem.bit >= 0) {
      const auto& lb = b[mem.first_leaf];
      m.set(lb.area, lb.base + i * lb.stride, (d[at + mem.offset] >> mem.bit) & 1);
      continue;
    }
    std::uint32_t n = std::max<std::uint32_t>(mem.dim, 1);
    if (mem.udt < 0) {
      const auto& lb = b[mem.first_leaf];
      std::size_t size = type_size(mem.atomic);
      for (std::uint32_t k = 0; k < n; ++k) {
        auto v = value_from(d, at + mem.offset + k * size, mem.atomic);
        std::size_t idx = lb.base + i * lb.stride + k;
        if (protocol::is_real(mem.atomic)) m.set_real(lb.area, idx, v.get<double>());
        else if (v.is_number_unsigned()) m.set(lb.area, idx, static_cast<std::int64_t>(v.get<std::uint64_t>()));
        else m.set(lb.area, idx, v.get<std::int64_t>());
      }
      continue;
    }
    const Udt& sub = udts[static_cast<std::size_t>(mem.udt)];
    for (std::uint32_t k = 0; k < n; ++k) {
      std::vector<Target::Bind> sb;
      for (std::size_t j = 0; j < sub.leaves.size(); ++j) {
        const auto& lb = b[mem.first_leaf + j];
        sb.push_back({lb.area, lb.base + i * lb.stride + k * sub.leaves[j].count, sub.leaves[j].count});
      }
      decode_udt(m, sub, sb, 0, d, at + mem.offset + k * sub.size);
    }
  }
}

void Controller::encode(const protocol::Memory& m, const Target& t, std::size_t i, Bytes& out) const {
  const auto& b = t.leaves[0];
  if (t.dword) {
    std::uint32_t v = 0;
    for (std::size_t k = 0; k < 32; ++k) {
      if (m.get(b.area, b.base + i * 32 + k) != 0) v |= 1u << k;
    }
    put_le32(out, v);
  } else if (t.udt < 0) {
    put_value(out, m, b.area, b.base + i * b.stride);
  } else {
    const Udt& u = udts[static_cast<std::size_t>(t.udt)];
    std::size_t at = out.size();
    out.resize(at + u.size, 0);
    encode_udt(m, u, t.leaves, i, out, at);
  }
}

void Controller::decode(protocol::Memory& m, const Target& t, std::size_t i, const Bytes& d, std::size_t at) const {
  const auto& b = t.leaves[0];
  if (t.dword) {
    std::uint32_t v = static_cast<std::uint32_t>(d[at] | d[at + 1] << 8 | d[at + 2] << 16) | static_cast<std::uint32_t>(d[at + 3]) << 24;
    for (std::size_t k = 0; k < 32; ++k) m.set(b.area, b.base + i * 32 + k, (v >> k) & 1);
  } else if (t.udt < 0) {
    auto v = value_from(d, at, t.atomic);
    std::size_t idx = b.base + i * b.stride;
    if (protocol::is_real(t.atomic)) m.set_real(b.area, idx, v.get<double>());
    else if (v.is_number_unsigned()) m.set(b.area, idx, static_cast<std::int64_t>(v.get<std::uint64_t>()));
    else m.set(b.area, idx, v.get<std::int64_t>());
  } else {
    decode_udt(m, udts[static_cast<std::size_t>(t.udt)], t.leaves, i, d, at);
  }
}

std::uint16_t Controller::symbol_type(const Tag& t) const {
  std::uint16_t v;
  if (t.udt >= 0) v = static_cast<std::uint16_t>(0x8000 | udts[static_cast<std::size_t>(t.udt)].instance);
  else if (t.atomic == ValueType::Bool && t.dim > 0) v = kDword;
  else v = type_code(t.atomic);
  return static_cast<std::uint16_t>(v | (t.dim > 0 ? 0x2000 : 0));
}

std::uint32_t Controller::symbol_size(const Tag& t) const {
  if (t.udt >= 0) return udts[static_cast<std::size_t>(t.udt)].size;
  if (t.atomic == ValueType::Bool && t.dim > 0) return 4;
  return static_cast<std::uint32_t>(type_size(t.atomic));
}

std::uint32_t Controller::symbol_dim(const Tag& t) const { return t.dim; }

std::uint32_t Controller::definition_id() const {
  std::uint32_t h = kFnvStart;
  for (const auto& u : udts) h = fnv1a(h, u.template_data);
  for (const auto& t : tags) {
    Bytes d(t.name.begin(), t.name.end());
    d.push_back(0);
    put_le16(d, symbol_type(t));
    put_le32(d, t.dim);
    h = fnv1a(h, d);
  }
  return h;
}

}  // namespace sekimori::enip
