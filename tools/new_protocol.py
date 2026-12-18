#!/usr/bin/env python3
"""Start a new protocol from a template.

    python3 tools/new_protocol.py my-proto "My Protocol"            binary, with a length field
    python3 tools/new_protocol.py --ascii my-proto "My Protocol"    text frames up to CR, with a check

The first template (tools/protocol_template) is a binary protocol over TCP/UDP whose header
says the frame's length (like Modbus TCP, SLMP). The second (tools/protocol_template_ascii) is a
serial text protocol: '@' ... CR, hexadecimal fields, an XOR check and a station number (like
Host Link, MEWTOCOL). Pick the one nearer to the real protocol.

Either makes
    src/core/my_proto/protocol.hpp, protocol.cpp   a working server and client (a toy protocol)
    tests/test_my_proto.cpp                        server bytes in/out, faults, a scenario
    examples/my-proto-builtin.yaml                 a scenario against the built-in server
and adds them to src/CMakeLists.txt, tests/CMakeLists.txt and the registry
(src/core/protocol/protocol.cpp). Build and test; then replace the toy wire format with the real
one ("TODO" marks the places). docs/adding-a-protocol.md explains each part.

The name is the YAML name (lower case, digits, '-'); the C++ namespace and folder use '_'.
Run from anywhere; it changes files in this repository only, and refuses to overwrite.
"""
import pathlib
import re
import sys

root = pathlib.Path(__file__).resolve().parent.parent


class Template:
    def __init__(self, folder: str, name: str, title: str) -> None:
        self.dir = root / "tools" / folder
        self.name = name  # the YAML name
        self.ident = name.replace("-", "_")  # namespace, folder and file names
        self.camel = "".join(part.capitalize() for part in self.ident.split("_"))
        self.title = title


BINARY = Template("protocol_template", "example", "Example")
ASCII = Template("protocol_template_ascii", "example-ascii", "Example ASCII")


def fail(message: str) -> None:
    print(f"new_protocol: {message}", file=sys.stderr)
    sys.exit(1)


def substitute(text: str, tpl: Template, name: str, ident: str, camel: str, title: str) -> str:
    text = text.replace(f"{tpl.name}-builtin", f"{name}-builtin")
    text = text.replace(f'"{tpl.title}"', f'"{title}"')
    text = text.replace(f"{tpl.title} protocol", f"{title} protocol")
    text = text.replace(f"name: {tpl.title} - ", f"name: {title} - ")
    text = text.replace(f'"{tpl.name}"', f'"{name}"')
    text = text.replace(f"protocol: {tpl.name}", f"protocol: {name}")
    text = text.replace(f"{tpl.title} ", f"{title} ")  # "Example ASCII server: ..."
    text = re.sub(rf"\b{tpl.camel}", camel, text)
    text = re.sub(rf"\b{tpl.ident}\b", ident, text)
    return text


def insert_after_last(path: pathlib.Path, pattern: str, line: str) -> None:
    text = path.read_text(encoding="utf-8")
    matches = list(re.finditer(pattern, text, re.M))
    if not matches:
        fail(f"cannot find where to add to {path.relative_to(root)}")
    end = text.index("\n", matches[-1].end()) + 1
    path.write_text(text[:end] + line + "\n" + text[end:], encoding="utf-8")


def main() -> None:
    args = sys.argv[1:]
    tpl = BINARY
    if args and args[0] == "--ascii":
        tpl = ASCII
        args = args[1:]
    if len(args) != 2:
        print(__doc__)
        sys.exit(2)
    name, title = args
    if not re.fullmatch(r"[a-z][a-z0-9-]*", name) or name in (BINARY.name, ASCII.name):
        fail('the name is lower case letters, digits and "-", starting with a letter (not a template\'s name)')
    if '"' in title or "\\" in title:
        fail("the title cannot contain quotes or backslashes")
    ident = name.replace("-", "_")
    camel = "".join(part.capitalize() for part in ident.split("_"))

    files = {
        tpl.dir / f"src/core/{tpl.ident}/protocol.hpp": root / f"src/core/{ident}/protocol.hpp",
        tpl.dir / f"src/core/{tpl.ident}/protocol.cpp": root / f"src/core/{ident}/protocol.cpp",
        tpl.dir / f"tests/test_{tpl.ident}.cpp": root / f"tests/test_{ident}.cpp",
        tpl.dir / f"examples/{tpl.name}-builtin.yaml": root / f"examples/{name}-builtin.yaml",
    }
    for dst in files.values():
        if dst.exists():
            fail(f"{dst.relative_to(root)} already exists")
    registry = root / "src/core/protocol/protocol.cpp"
    if f"{ident}::make_protocol" in registry.read_text(encoding="utf-8"):
        fail(f"{ident} is already in the registry")

    for src, dst in files.items():
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(substitute(src.read_text(encoding="utf-8"), tpl, name, ident, camel, title), encoding="utf-8")
        print(f"made  {dst.relative_to(root)}")

    insert_after_last(root / "src/CMakeLists.txt", r"^\s*core/\w+/protocol\.cpp$", f"  core/{ident}/protocol.cpp")
    insert_after_last(root / "tests/CMakeLists.txt", r"^\s*test_\w+\.cpp$", f"  test_{ident}.cpp")
    insert_after_last(registry, r'^#include "\.\./\w+/protocol\.hpp"$', f'#include "../{ident}/protocol.hpp"')
    insert_after_last(registry, r"^\s*reg\.add\(\w+::make_protocol\(\)\);$", f"    reg.add({ident}::make_protocol());")
    print("added to src/CMakeLists.txt, tests/CMakeLists.txt, src/core/protocol/protocol.cpp")
    print("next: build, run tests/test_%s.cpp and the example, then replace the toy protocol (TODO)" % ident)


main()
