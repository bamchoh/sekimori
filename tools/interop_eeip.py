"""Checks the built-in EtherNet/IP server's I/O (implicit messaging) with a third-party scanner,
EEIP (https://github.com/rossmann-engineering/eeip.py; not on PyPI: clone it and give its folder).

Start a fresh server first:  sekimori-cli serve --port 8790 --server examples/server-enip-io.yaml
Then:                        python3 tools/interop_eeip.py <eeip.py folder> [host] [api port]

The scanner receives on UDP 2223 (the server holds 2222 when both run on one PC). The values the
scanner wrote are read back through the HTTP API of sekimori-cli serve.
"""
import json
import struct
import sys
import time
import urllib.request

sys.path.insert(0, sys.argv[1])
from eeip import EEIPClient, ConnectionType, RealTimeFormat  # noqa: E402

host = sys.argv[2] if len(sys.argv) > 2 else "127.0.0.1"
api = f"http://127.0.0.1:{sys.argv[3] if len(sys.argv) > 3 else 8790}/api/server/memory"
failed = []


def check(what, got, want):
    ok = got == want
    print(("ok  " if ok else "FAIL") + f" {what}: {got!r}" + ("" if ok else f", expected {want!r}"))
    if not ok:
        failed.append(what)


def memory(area):
    with urllib.request.urlopen(f"{api}?area={area}&count=1") as r:
        return json.load(r)["values"][0]


def scanner(t_o_type):
    c = EEIPClient()
    c.register_session(host)
    c.originator_udp_port = 2223
    c.configuration_assembly_instance_id = 151
    c.o_t_instance_id = 150
    c.o_t_length = 8
    c.o_t_variable_length = False
    c.o_t_owner_redundant = False
    c.o_t_realtime_format = RealTimeFormat.HEADER32BIT
    c.o_t_connection_type = ConnectionType.POINT_TO_POINT
    c.o_t_requested_packet_rate = 20000
    c.t_o_instance_id = 100
    c.t_o_length = 12
    c.t_o_variable_length = False
    c.t_o_owner_redundant = False
    c.t_o_realtime_format = RealTimeFormat.MODELESS
    c.t_o_connection_type = t_o_type
    c.t_o_requested_packet_rate = 20000
    return c


# Point to point only: EEIP reads the T->O multicast address of the reply from the wrong offset
# (the item type's second byte at 21 * n instead of 20 * n + 1), so it joins 0.0.0.0 and fails
# (checked against its master branch, 2026-12). The reply's sockaddr item is in the unit tests.
for name, t_o_type in (("point to point", ConnectionType.POINT_TO_POINT),):
    c = scanner(t_o_type)
    c.forward_open()
    time.sleep(0.3)
    data = bytes(c.t_o_iodata[:12])
    status, counter, temperature = struct.unpack("<iif", data)
    check(f"{name}: input Status", status, 1)
    check(f"{name}: input Temperature", temperature, 21.5)
    time.sleep(0.5)
    counter2 = struct.unpack("<i", bytes(c.t_o_iodata[4:8]))[0]
    check(f"{name}: input Counter counts up", counter2 > counter, True)
    command = 7 if t_o_type == ConnectionType.POINT_TO_POINT else 8
    c.o_t_iodata = list(struct.pack("<if", command, 2.5)) + [0] * 248
    time.sleep(0.3)
    check(f"{name}: output Command", memory("Command"), command)
    check(f"{name}: output Setpoint", memory("Setpoint"), 2.5)
    c.forward_close()
    c.unregister_session()
    time.sleep(0.2)

print("FAILED: " + ", ".join(failed) if failed else "all passed")
