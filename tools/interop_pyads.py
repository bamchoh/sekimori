"""Checks the built-in ADS server with a third-party client, pyads (pip install pyads; on Linux it
brings Beckhoff's ADS library, adslib).

Start a fresh server first:  sekimori-cli serve --server examples/server-ads.yaml
Then:                    python3 tools/interop_pyads.py [host]
"""
import sys

import pyads

host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
net_id = "5.1.2.3.1.1"
failed = []


def check(what, got, want):
    ok = got == want
    print(("ok  " if ok else "FAIL") + f" {what}: {got!r}" + ("" if ok else f", expected {want!r}"))
    if not ok:
        failed.append(what)


def error_of(f):
    try:
        f()
    except pyads.ADSError as e:
        return e.err_code
    return None


pyads.open_port()
pyads.set_local_address("10.9.8.7.1.1")
pyads.add_route(net_id, host)
plc = pyads.Connection(net_id, pyads.PORT_TC3PLC1, host)
plc.open()
info = plc.read_device_info()
check("device info", (info[0], info[1].version, info[1].revision, info[1].build), ("Plc30 App", 3, 1, 4024))
check("state", plc.read_state(), (5, 0))
check("read REAL by name", plc.read_by_name("MAIN.Speed", pyads.PLCTYPE_REAL), 12.5)
check("read by name, type from the symbol info", plc.read_by_name("MAIN.Speed"), 12.5)
plc.write_by_name("MAIN.Counter", -7, pyads.PLCTYPE_INT)
check("write and read INT", plc.read_by_name("MAIN.Counter", pyads.PLCTYPE_INT), -7)
plc.write_by_name("GVL.Total", 1.25, pyads.PLCTYPE_LREAL)
check("write and read LREAL", plc.read_by_name("GVL.Total", pyads.PLCTYPE_LREAL), 1.25)
plc.write_by_name("MAIN.Running", True, pyads.PLCTYPE_BOOL)
check("write and read BOOL", plc.read_by_name("MAIN.Running", pyads.PLCTYPE_BOOL), True)
check("read an array", plc.read_by_name("MAIN.Levels", pyads.PLCTYPE_DINT * 10)[:4], [10, 20, 30, 0])
plc.write_by_name("MAIN.Levels[3]", 44, pyads.PLCTYPE_DINT)
check("an array element", plc.read_by_name("MAIN.Levels[3]", pyads.PLCTYPE_DINT), 44)
plc.write_by_name("GVL.Message", "hello ads", pyads.PLCTYPE_STRING)
check("write and read STRING", plc.read_by_name("GVL.Message", pyads.PLCTYPE_STRING), "hello ads")
handle = plc.get_handle("MAIN.Counter")
check("read by handle", plc.read_by_name("", pyads.PLCTYPE_INT, handle=handle), -7)
plc.release_handle(handle)
check("sum read", plc.read_list_by_name(["MAIN.Speed", "MAIN.Counter"]), {"MAIN.Speed": 12.5, "MAIN.Counter": -7})
check("sum write", plc.write_list_by_name({"MAIN.Counter": 3, "MAIN.Speed": 2.0}), {"MAIN.Counter": "no error", "MAIN.Speed": "no error"})
check("after the sum write", plc.read_by_name("MAIN.Counter", pyads.PLCTYPE_INT), 3)
check("%MB by index group", plc.read(0x4020, 0, pyads.PLCTYPE_BYTE * 2), [1, 2])
plc.write(0x4021, 8 * 10 + 3, True, pyads.PLCTYPE_BOOL)
check("%MX10.3", plc.read(0x4020, 10, pyads.PLCTYPE_BYTE), 8)
check("an unknown symbol", error_of(lambda: plc.read_by_name("MAIN.Nope", pyads.PLCTYPE_INT)), 0x710)
check("a fault rule: MAIN.Levels[9]", error_of(lambda: plc.write_by_name("MAIN.Levels[9]", 1, pyads.PLCTYPE_DINT)), 0x706)
plc.write_control(pyads.ADSSTATE_STOP, 0, 0, pyads.PLCTYPE_INT)
check("write control", plc.read_state(), (pyads.ADSSTATE_STOP, 0))
plc.close()

print("FAILED: " + ", ".join(failed) if failed else "all passed")
sys.exit(1 if failed else 0)
