"""Checks the built-in EtherNet/IP server with a second third-party client, pylogix (pip install pylogix).

Start a fresh server first:  sekimori-cli serve --server examples/server-enip.yaml
Then:                    python3 tools/interop_pylogix.py [host]
"""
import sys

from pylogix import PLC

host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
failed = []


def check(what, got, want):
    ok = got == want
    print(("ok  " if ok else "FAIL") + f" {what}: {got!r}" + ("" if ok else f", expected {want!r}"))
    if not ok:
        failed.append(what)


with PLC(host) as plc:
    dev = plc.GetDeviceProperties().Value
    check("device: product name", dev.ProductName, "1769-L33ER/A LOGIX5333ER")
    check("device: revision", dev.Revision, "32.11")
    tags = plc.GetTagList()
    check("tag list", tags.Status, "Success")
    types = {t.TagName: t.DataType for t in tags.Value or []}
    check("tag types", (types.get("Pump"), types.get("Message"), types.get("Speed")), ("Motor", "ASCIISTRING82", "REAL"))
    check("read REAL", plc.Read("Speed").Value, 1.5)
    check("write and read a structure member", (plc.Write("Pump.Speed", 7.5).Status, plc.Read("Pump.Speed").Value), ("Success", 7.5))
    check("write and read a STRING", (plc.Write("Message", "from pylogix").Status, plc.Read("Message").Value), ("Success", "from pylogix"))
    check("write and read a STRING member", (plc.Write("Pump.Name", "P-7").Status, plc.Read("Pump.Name").Value), ("Success", "P-7"))
    check("write and read a BOOL array element", (plc.Write("Flags[40]", True).Status, plc.Read("Flags[40]").Value), ("Success", True))
    check("the next element stays", plc.Read("Flags[41]").Value, False)
    check("write and read a bit of a DINT", (plc.Write("Counts[2].4", True).Status, plc.Read("Counts[2].4").Value), ("Success", True))
    check("read array elements", plc.Read("Counts[1]", 2).Value, [2, 3 | 16])
    check("names in another case", plc.Read("SPEED").Status, "Success")
    plc.ConnectionSize = 504
    check("read 1000 INT over a 504-byte connection", len(plc.Read("Big", 1000).Value or []), 1000)
    check("a program tag", plc.Read("Program:Main.Step").Status, "Success")
    check("an unknown tag", plc.Read("Nope").Status != "Success", True)

print("FAILED: " + ", ".join(failed) if failed else "all passed")
sys.exit(1 if failed else 0)
