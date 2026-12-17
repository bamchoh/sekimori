"""Checks the built-in BACnet/IP server with a third-party client, bacpypes3 (pip install bacpypes3).

Start a fresh server first:  sekimori-cli serve --server examples/server-bacnet-ip.yaml
Then:                    python3 tools/interop_bacpypes3.py [host]
The client listens on 127.0.0.1 port 47809 (the server has 47808).
"""
import asyncio
import sys

from bacpypes3.app import Application
from bacpypes3.argparse import SimpleArgumentParser
from bacpypes3.pdu import Address
from bacpypes3.primitivedata import Null, ObjectIdentifier, Real, Unsigned

host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
failed = []


def check(what, got, want):
    ok = got == want
    print(("ok  " if ok else "FAIL") + f" {what}: {got!r}" + ("" if ok else f", expected {want!r}"))
    if not ok:
        failed.append(what)


async def main():
    args = SimpleArgumentParser().parse_args(["--address", "127.0.0.1/8:47809", "--instance", "999"])
    app = Application.from_args(args)
    dev = Address(f"{host}:47808")
    oid = ObjectIdentifier
    try:
        i_ams = await asyncio.wait_for(app.who_is(1001, 1001, dev), 3)
        check("I-Am", [(str(x.iAmDeviceIdentifier), x.maxAPDULengthAccepted, str(x.segmentationSupported), x.vendorID) for x in i_ams],
              [("device,1001", 1476, "no-segmentation", 0)])
        check("object name", await app.read_property(dev, oid("analog-input,0"), "object-name"), "Room temperature")
        check("units", str(await app.read_property(dev, oid("analog-input,1"), "units")), "percent-relative-humidity")
        objects = await app.read_property(dev, oid("device,1001"), "object-list")
        check("object list", [str(ObjectIdentifier(x)) for x in objects][:3], ["device,1001", "analog-input,0", "analog-input,1"])
        check("object list[0]", await app.read_property(dev, oid("device,1001"), "object-list", 0), 9)
        check("state text", list(await app.read_property(dev, oid("multi-state-value,0"), "state-text")), ["Off", "Heat", "Cool", "Auto"])
        check("services", str(await app.read_property(dev, oid("device,1001"), "protocol-services-supported")),
              "read-property;read-property-multiple;write-property;i-am;who-is")
        check("binary value", str(await app.read_property(dev, oid("binary-value,0"), "present-value")), "active")
        await app.write_property(dev, oid("analog-value,0"), "present-value", Real(25.5), priority=8)
        check("written at priority 8", await app.read_property(dev, oid("analog-value,0"), "present-value"), 25.5)
        await app.write_property(dev, oid("analog-value,0"), "present-value", Null(()), priority=8)
        check("relinquished", await app.read_property(dev, oid("analog-value,0"), "present-value"), 22.0)
        await app.write_property(dev, oid("multi-state-value,0"), "present-value", Unsigned(2))
        check("multi-state written", await app.read_property(dev, oid("multi-state-value,0"), "present-value"), 2)
        rpm = await app.read_property_multiple(dev, [oid("analog-input,1"), ["present-value", "object-name"], oid("binary-input,0"), ["all"]])
        check("ReadPropertyMultiple", [(str(p), v) for (_, p, _, v) in rpm][:2], [("present-value", 45.0), ("object-name", "Humidity")])
        check("ReadPropertyMultiple all", len(rpm), 2 + 10)
        try:
            await app.read_property(dev, oid("analog-input,9"), "present-value")
            check("unknown object", "no error", "an error")
        except BaseException as e:  # bacpypes3's Error is not an Exception
            check("unknown object", str(getattr(e, "errorCode", e)), "unknown-object")
    finally:
        app.close()


asyncio.run(main())
if failed:
    print(f"{len(failed)} failed")
    sys.exit(1)
print("all passed")
