#!/usr/bin/env python3
"""Every English message template in src must have a Japanese entry in i18n_ja.cpp.

Templates are the first string literal (adjacent literals joined) passed to tr(), fail(),
or after the node argument of fail(). The protocol templates (tools/protocol_template*) are checked
too: a protocol made from it starts with its messages. Run from the repository root.
"""
import pathlib
import re
import sys

root = pathlib.Path(__file__).resolve().parent.parent
core = root / "src" / "core"
catalog_file = core / "i18n_ja.cpp"

LIT = r'"(?:[^"\\]|\\.)*"'
JOINED = rf'{LIT}(?:\s*{LIT})*'


def literal_value(joined: str) -> str:
    parts = re.findall(LIT, joined)
    return "".join(bytes(p[1:-1], "utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8") for p in parts)


catalog = set()
text = catalog_file.read_text(encoding="utf-8")
for m in re.finditer(rf'\{{\s*({JOINED})\s*,\s*{JOINED}\s*\}}', text):
    catalog.add(literal_value(m.group(1)))

used = {}
sources = sorted((root / "src").rglob("*.[ch]pp")) + sorted(f for d in sorted((root / "tools").glob("protocol_template*")) for f in d.rglob("*.[ch]pp"))
for path in sources:
    if path == catalog_file:
        continue
    src = path.read_text(encoding="utf-8")
    patterns = [
        rf'\btr\(\s*({JOINED})',
        rf'\bfail\((?:[^;"]|"(?:[^"\\]|\\.)*"(?=\]))*?,\s*({JOINED})',
    ]
    for pat in patterns:
        for m in re.finditer(pat, src):
            value = literal_value(m.group(1))
            line = src.count("\n", 0, m.start()) + 1
            used.setdefault(value, f"{path.relative_to(root)}:{line}")

missing = {k: v for k, v in used.items() if k not in catalog}
for k, where in sorted(missing.items(), key=lambda kv: kv[1]):
    print(f"{where}: no Japanese message for: {k}")
print(f"{len(used)} templates, {len(missing)} missing")
sys.exit(1 if missing else 0)
