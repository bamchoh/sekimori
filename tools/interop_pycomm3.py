"""Checks the built-in EtherNet/IP server with a third-party client, pycomm3 (pip install pycomm3).

Start a fresh server first:  sekimori-cli serve --server examples/server-enip.yaml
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
check("list identity: product name", ident and ident["product_name"], "1769-L33ER/A LOGIX5333ER")
check("list identity: revision", ident and ident["revision"], {"major": 32, "minor": 11})

with LogixDriver(host) as plc:
    tags = plc.tags
    check("tag list", sorted(t for t in tags if not t.startswith("Program:")), ["Big", "Counts", "Flags", "Message", "Pump", "Running", "Speed"])
    check("program tags", sorted(t for t in tags if t.startswith("Program:")), ["Program:Main.Step"])
    check("write and read a program tag", (plc.write(("Program:Main.Step", 7)).error, plc.read("Program:Main.Step").value), (None, 7))
    check("a tag is not an alias", tags["Speed"]["alias"], False)
    check("read REAL", plc.read("Speed").value, 1.5)
    check("read array elements", plc.read("Counts{3}").value[1:], [2, 3])
    check("write and read REAL", (plc.write(("Speed", -2.5)).error, plc.read("Speed").value), (None, -2.5))
    check("write and read INT array (fragmented)", plc.write(("Big{1000}", list(range(1000)))).error, None)
    check("read 1000 INT (fragmented)", plc.read("Big{1000}").value == list(range(1000)), True)
    check("structure template", sorted(plc.data_types["Motor"]["attributes"]), ["Faults", "Name", "Run", "Speed"])
    check("read a structure member", plc.read("Pump.Speed").value, 12.5)
    check("write and read a whole structure", plc.write(("Pump", {"Speed": 3.0, "Run": True, "Faults": [1, 2, 3, 4], "Name": "P-101"})).error, None)
    check("the structure read back", plc.read("Pump").value, {"Speed": 3.0, "Run": True, "Faults": [1, 2, 3, 4], "Name": "P-101"})
    check("write and read a STRING", (plc.write(("Message", "hello logix")).error, plc.read("Message").value), (None, "hello logix"))
    check("a STRING member", plc.read("Pump.Name").value, "P-101")
    check("write and read a BOOL array element", (plc.write(("Flags[33]", True)).error, plc.read("Flags[33]").value), (None, True))
    check("other BOOL array elements stay", plc.read("Flags[32]").value, False)
    check("write a bit of a DINT", (plc.write(("Counts[0].3", True)).error, plc.read("Counts[0]").value & 8), (None, 8))
    check("read a bit of a DINT", plc.read("Counts[0].3").value, True)
    check("a fault rule: Counts[5] gets status 5", plc.read("Counts[5]").error is not None, True)
    check("an unknown tag", plc.read("Nope").error is not None, True)

print("FAILED: " + ", ".join(failed) if failed else "all passed")
sys.exit(1 if failed else 0)
