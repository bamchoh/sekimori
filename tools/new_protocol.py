#!/usr/bin/env python3
"""Start a new protocol from the template (tools/protocol_template).

    python3 tools/new_protocol.py my-proto "My Protocol"

makes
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
template = root / "tools" / "protocol_template"


def fail(message: str) -> None:
    print(f"new_protocol: {message}", file=sys.stderr)
    sys.exit(1)


def substitute(text: str, name: str, ident: str, camel: str, title: str) -> str:
    text = text.replace("example-builtin", f"{name}-builtin")
    text = text.replace('"Example"', f'"{title}"')
    text = text.replace("Example protocol", f"{title} protocol")
    text = text.replace("name: Example - ", f"name: {title} - ")
    text = text.replace('"example"', f'"{name}"')
    text = text.replace("protocol: example", f"protocol: {name}")
    text = re.sub(r"\bExample", camel, text)
    text = re.sub(r"\bexample\b", ident, text)
    return text


def insert_after_last(path: pathlib.Path, pattern: str, line: str) -> None:
    text = path.read_text(encoding="utf-8")
    matches = list(re.finditer(pattern, text, re.M))
    if not matches:
        fail(f"cannot find where to add to {path.relative_to(root)}")
    end = text.index("\n", matches[-1].end()) + 1
    path.write_text(text[:end] + line + "\n" + text[end:], encoding="utf-8")


def main() -> None:
    if len(sys.argv) != 3:
        print(__doc__)
        sys.exit(2)
    name, title = sys.argv[1], sys.argv[2]
    if not re.fullmatch(r"[a-z][a-z0-9-]*", name) or name == "example":
        fail('the name is lower case letters, digits and "-", starting with a letter (not "example")')
    if '"' in title or "\\" in title:
        fail("the title cannot contain quotes or backslashes")
    ident = name.replace("-", "_")
    camel = "".join(part.capitalize() for part in ident.split("_"))

    files = {
        template / "src/core/example/protocol.hpp": root / f"src/core/{ident}/protocol.hpp",
        template / "src/core/example/protocol.cpp": root / f"src/core/{ident}/protocol.cpp",
        template / "tests/test_example.cpp": root / f"tests/test_{ident}.cpp",
        template / "examples/example-builtin.yaml": root / f"examples/{name}-builtin.yaml",
    }
    for dst in files.values():
        if dst.exists():
            fail(f"{dst.relative_to(root)} already exists")
    registry = root / "src/core/protocol/protocol.cpp"
    if f"{ident}::make_protocol" in registry.read_text(encoding="utf-8"):
        fail(f"{ident} is already in the registry")

    for src, dst in files.items():
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(substitute(src.read_text(encoding="utf-8"), name, ident, camel, title), encoding="utf-8")
        print(f"made  {dst.relative_to(root)}")

    insert_after_last(root / "src/CMakeLists.txt", r"^\s*core/\w+/protocol\.cpp$", f"  core/{ident}/protocol.cpp")
    insert_after_last(root / "tests/CMakeLists.txt", r"^\s*test_\w+\.cpp$", f"  test_{ident}.cpp")
    insert_after_last(registry, r'^#include "\.\./\w+/protocol\.hpp"$', f'#include "../{ident}/protocol.hpp"')
    insert_after_last(registry, r"^\s*reg\.add\(\w+::make_protocol\(\)\);$", f"    reg.add({ident}::make_protocol());")
    print("added to src/CMakeLists.txt, tests/CMakeLists.txt, src/core/protocol/protocol.cpp")
    print("next: build, run tests/test_%s.cpp and the example, then replace the toy protocol (TODO)" % ident)


main()
