import { describe, expect, it } from "vitest";
import { defaultType, endpointTypes, fitEndpoint, withType } from "./endpoint";

describe("endpoint types", () => {
  it("offers only what the protocol runs over", () => {
    expect(endpointTypes(["tcp", "udp"], false)).toEqual(["tcp", "udp"]);
    expect(endpointTypes(["serial", "tcp", "udp"], true)).toEqual(["builtin", "serial", "tcp", "udp"]);
  });
  it("defaults to tcp when allowed, else the first", () => {
    expect(defaultType(["serial", "tcp"])).toBe("tcp");
    expect(defaultType(["serial"])).toBe("serial");
  });
});

const TCP = { transports: ["tcp", "udp"], default_port: 502 };
const RTU = { transports: ["serial", "tcp", "udp"], default_port: 502 };
const SLMP = { transports: ["tcp", "udp"], default_port: 5007 };
const FINS = { transports: ["udp", "tcp"], default_port: 9600 };
const ENIP = { transports: ["tcp"], default_port: 44818 };

describe("fitEndpoint", () => {
  it("moves Modbus TCP's usual tcp to Modbus RTU's usual serial", () => {
    expect(fitEndpoint({ type: "tcp", host: "0.0.0.0", port: 502 }, TCP, RTU, false, true)).toMatchObject({ type: "serial", port: "COM1" });
  });
  it("moves serial, which Modbus TCP cannot use, to tcp on every address", () => {
    expect(fitEndpoint({ type: "serial", port: "COM3" }, RTU, TCP, false, true)).toEqual({ type: "tcp", host: "0.0.0.0", port: 502 });
  });
  it("keeps a type that was chosen on purpose and still fits", () => {
    const udp = { type: "udp" as const, host: "0.0.0.0", port: 1502 };
    expect(fitEndpoint(udp, TCP, RTU, false, true)).toBe(udp);
    const rtuOverTcp = { type: "tcp" as const, host: "10.0.0.5", port: 502 };
    expect(fitEndpoint(rtuOverTcp, RTU, TCP, false, false)).toBe(rtuOverTcp);
  });
  it("keeps a built-in target", () => {
    expect(fitEndpoint({ type: "builtin" }, TCP, RTU, true, false)).toEqual({ type: "builtin" });
  });
  it("gives a missing listen the protocol's usual type", () => {
    expect(fitEndpoint(undefined, TCP, { transports: ["serial"], default_port: 502 }, false, true)).toMatchObject({ type: "serial" });
  });
});

describe("fitEndpoint ports", () => {
  it("moves a default port to the new protocol's default", () => {
    expect(fitEndpoint({ type: "tcp", host: "0.0.0.0", port: 502 }, TCP, SLMP, false, true)).toEqual({ type: "tcp", host: "0.0.0.0", port: 5007 });
    expect(fitEndpoint({ type: "tcp", host: "0.0.0.0", port: 5007 }, SLMP, ENIP, false, true)).toEqual({ type: "tcp", host: "0.0.0.0", port: 44818 });
    expect(fitEndpoint({ type: "tcp", host: "10.0.0.2" }, TCP, SLMP, false, false)).toEqual({ type: "tcp", host: "10.0.0.2", port: 5007 });
    expect(fitEndpoint({ type: "udp", host: "0.0.0.0", port: 44818 }, ENIP, FINS, false, true)).toEqual({ type: "udp", host: "0.0.0.0", port: 9600 });
  });
  it("moves to the new protocol's usual type with its port", () => {
    expect(fitEndpoint({ type: "tcp", host: "0.0.0.0", port: 9600 }, FINS, ENIP, false, true)).toEqual({ type: "tcp", host: "0.0.0.0", port: 44818 });
    expect(fitEndpoint({ type: "udp", host: "0.0.0.0", port: 5007 }, SLMP, ENIP, false, true)).toEqual({ type: "tcp", host: "0.0.0.0", port: 44818 });
  });
  it("keeps a port that was set to something else", () => {
    const e = { type: "tcp" as const, host: "0.0.0.0", port: 1502 };
    expect(fitEndpoint(e, TCP, SLMP, false, true)).toBe(e);
  });
});

describe("withType", () => {
  it("keeps host and port between tcp and udp", () => {
    expect(withType({ type: "tcp", host: "10.0.0.5", port: 1502 }, "udp", false)).toEqual({ type: "udp", host: "10.0.0.5", port: 1502 });
  });
  it("keeps the serial settings when already serial", () => {
    expect(withType({ type: "serial", port: "COM4", baud_rate: 19200 }, "serial", true)).toMatchObject({ port: "COM4", baud_rate: 19200 });
  });
});
