#pragma once
// The tags of a Logix controller (CompactLogix / ControlLogix) as the built-in server keeps them:
// atomic tags, BOOL arrays (packed in DWORDs on the wire), STRING and user-defined structures
// (UDTs), and how they are laid out in protocol::Memory and in CIP messages.
//
// Memory: one area per atomic leaf. An atomic tag is one area named like the tag ("Speed",
// "Counts" with one element per array element). A structure tag has one area per atomic member,
// named with the member path ("Motor.Speed", "Motor.Name.LEN", "Motor.Name.DATA"); for an array of
// structures (or a member array) the area holds the elements one after another.
//
// Wire: a structure is its bytes as Logix lays them out (members aligned to their size, BOOL
// members packed into hidden SINT hosts, size rounded to 4 or 8), tagged with type 0x02A0 and the
// structure handle. The template object (class 0x6C) describes it to clients.
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../bytes.hpp"
#include "../protocol/memory.hpp"

namespace sekimori::enip {

// The Identity object (class 0x01). Defaults look like a CompactLogix; the server file can set
// every value (`identity:`) to match a real controller.
struct Identity {
  std::uint16_t vendor = 1;        // Rockwell Automation / Allen-Bradley
  std::uint16_t device_type = 0x0E;  // programmable logic controller
  std::uint16_t product_code = 0x0001;
  std::uint8_t major = 32, minor = 11;
  std::uint16_t status = 0x0030;
  std::uint32_t serial = 0x5E4B1A01;
  std::string product_name = "1769-L33ER/A LOGIX5333ER";
};

inline constexpr std::uint16_t kDword = 0xD3;        // a BOOL array's element on the wire
inline constexpr std::uint16_t kStructType = 0x02A0;  // a structure's type code in Read / Write Tag
inline constexpr std::uint16_t kStringHandle = 0x0FCE;

// Names of tags, programs, members and types: a controller does not tell "Speed" from "SPEED".
bool same_name(const std::string& a, const std::string& b);
// "Program:Main" of "Program:Main.Step", or "" for a tag of the controller scope.
std::string program_of(const std::string& tag);

struct Member {
  std::string name;
  protocol::ValueType atomic = protocol::ValueType::DInt;
  int udt = -1;            // a structure member: index in Controller::udts
  std::uint32_t dim = 0;   // array elements, 0 for one value
  std::uint32_t offset = 0;
  int bit = -1;            // a BOOL member: its bit in the host SINT at offset
  bool hidden = false;     // the host of BOOL members ("ZZZZZZZZZZ...")
  std::size_t first_leaf = 0, leaf_count = 0;  // its leaves in the structure's list
};

// An atomic value inside a structure: its path from the structure (".Speed", ".Name.DATA") and
// how many it holds per structure value.
struct Leaf {
  std::string path;
  protocol::ValueType type = protocol::ValueType::DInt;
  std::uint32_t count = 1;
};

struct Udt {
  std::string name;
  std::vector<Member> members;  // with the hidden BOOL hosts, in offset order
  std::vector<Leaf> leaves;
  std::uint32_t size = 0;       // bytes
  std::uint32_t align = 4;
  std::uint16_t handle = 0;     // the structure handle (Logix: a CRC); STRING 0x0FCE
  std::uint16_t instance = 0;   // the template instance
  std::string template_name;    // "ASCIISTRING82" for STRING
  Bytes template_data;          // the member info and names, as Read Template returns them
};

struct Tag {
  std::string name;
  protocol::ValueType atomic = protocol::ValueType::DInt;
  int udt = -1;
  std::uint32_t dim = 0;     // array elements (BOOL arrays: bits, a multiple of 32), 0 for one value
  std::size_t first_area = 0;
};

class Controller {
 public:
  Identity identity;
  std::vector<Udt> udts;   // STRING first, then the server file's types
  std::vector<Tag> tags;

  // A structure type by name, or -1.
  int find_udt(const std::string& name) const;
  // Adds a structure type; its member types must be known already. Returns an error, or "".
  struct MemberDecl {
    std::string name, type;  // "REAL", "DINT[4]", "STRING", "Motor"
  };
  std::string add_udt(const std::string& name, const std::vector<MemberDecl>& members);
  // Adds a tag: "REAL", "DINT[10]", "BOOL[64]", "STRING", "Motor[3]". Returns an error, or "".
  std::string add_tag(const std::string& name, const std::string& type);

  // The memory areas, in the order of the tags.
  std::vector<protocol::AreaInfo> areas() const;

  // A request's path resolved to what it names: an atomic value or a structure, with the areas
  // of its leaves for element 0 and how many elements are left from there.
  struct Target {
    const Tag* tag = nullptr;
    protocol::ValueType atomic = protocol::ValueType::DInt;
    int udt = -1;
    bool dword = false;                // a BOOL array: elements are DWORDs of 32 bits
    std::uint32_t available = 1;       // elements from here to the end
    struct Bind {
      std::size_t area, base, stride;  // element i of the target: index base + i * stride
    };
    std::vector<Bind> leaves;          // atomic / dword: one
  };
  // segments: names with their indices ("Ms", [1]), ("Speed", []). Error status in `error`.
  struct Segment {
    std::string name;
    std::vector<std::uint32_t> index;
  };
  std::optional<Target> resolve(const std::vector<Segment>& path, std::uint16_t* ext_error) const;
  // A tag by its symbol instance (1-based), or nullptr.
  const Tag* tag_by_instance(std::uint32_t instance) const;

  // Element size on the wire and the type code(s) in a reply: atomic code, 0xD3, or 0x02A0 + handle.
  std::size_t element_size(const Target& t) const;
  Bytes type_bytes(const Target& t) const;
  // Writes element i of t into out (memory locked by the caller), or reads it from data at `at`.
  void encode(const protocol::Memory& m, const Target& t, std::size_t i, Bytes& out) const;
  void decode(protocol::Memory& m, const Target& t, std::size_t i, const Bytes& data, std::size_t at) const;

  // Symbol type (attribute 2) and element size (attribute 7) of a tag.
  std::uint16_t symbol_type(const Tag& t) const;
  std::uint32_t symbol_size(const Tag& t) const;
  std::uint32_t symbol_dim(const Tag& t) const;  // attribute 8, first dimension (0: not an array)
  // A number made from every tag and structure definition: it changes when one of them does.
  std::uint32_t definition_id() const;

 private:
  void layout(Udt& u);
  void encode_udt(const protocol::Memory& m, const Udt& u, const std::vector<Target::Bind>& b, std::size_t i, Bytes& out,
                  std::size_t at) const;
  void decode_udt(protocol::Memory& m, const Udt& u, const std::vector<Target::Bind>& b, std::size_t i, const Bytes& d,
                  std::size_t at) const;
};

// "REAL" -> REAL; "DINT[4]" -> DINT, 4. nullopt when the text is not TYPE or TYPE[n].
struct TypeText {
  std::string name;
  std::uint32_t dim = 0;
};
std::optional<TypeText> parse_type_text(const std::string& text);

}  // namespace sekimori::enip
