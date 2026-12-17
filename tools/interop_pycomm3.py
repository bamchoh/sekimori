"""Checks the built-in EtherNet/IP server with a third-party client, pycomm3 (pip install pycomm3).

Start the server first:  sekimori-cli serve --server examples/server-enip.yaml
Then:                    python3 tools/interop_pycomm3.py [host]
"""
import sys

from pycomm3 import CIPDriver, LogixDriver

host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
failed = []


def check(what, got, want):
    ok = got == want
    print(("ok  " if ok else "FAIL") + f" {what}: {got!r}" + ("" if ok else f", expected {want!r}"))
    if not ok:
        failed.append(what)


ident = CIPDriver.list_identity(host)
check("list identity: product name", ident and ident["product_name"], "sekimori")

with LogixDriver(host) as plc:
    tags = plc.tags
    check("tag list", sorted(t for t in tags if not t.startswith("Program:")), ["Big", "Counts", "Running", "Speed"])
    check("program tags", sorted(t for t in tags if t.startswith("Program:")), ["Program:Main.Step"])
    check("write and read a program tag", (plc.write(("Program:Main.Step", 7)).error, plc.read("Program:Main.Step").value), (None, 7))
    check("read REAL", plc.read("Speed").value, 1.5)
    check("read array elements", plc.read("Counts{3}").value[1:], [2, 3])
    check("write and read REAL", (plc.write(("Speed", -2.5)).error, plc.read("Speed").value), (None, -2.5))
    check("write and read INT array (fragmented)", plc.write(("Big{1000}", list(range(1000)))).error, None)
    check("read 1000 INT (fragmented)", plc.read("Big{1000}").value == list(range(1000)), True)
    check("a fault rule: Counts[5] gets status 5", plc.read("Counts[5]").error is not None, True)
    check("an unknown tag", plc.read("Nope").error is not None, True)

print("FAILED: " + ", ".join(failed) if failed else "all passed")
sys.exit(1 if failed else 0)
