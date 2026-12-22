import { describe, expect, it } from "vitest";
import { clean, compareOf, fromList, fromYaml, isServerFile, toList, toScalar, toYaml, NEW_SCENARIO, NEW_SERVER, newStep, sameFaults, withCompare, withLinkAction, withLinkWhen } from "./model";
import type { ServerConfig } from "./model";

describe("values", () => {
  it("reads numbers and keeps other text for the server to check", () => {
    expect(toScalar(" 12 ")).toBe(12);
    expect(toScalar("-3")).toBe(-3);
    expect(toScalar("0x1F")).toBe("0x1F");
    expect(toScalar("")).toBeUndefined();
    expect(toList("1, 2 0x10")).toEqual([1, 2, "0x10"]);
    expect(toList(" ")).toBeUndefined();
    expect(fromList([1, "0x10"])).toBe("1, 0x10");
  });
});

describe("YAML", () => {
  it("drops empty values", () => {
    expect(clean({ a: "", b: undefined, c: [], d: {}, steps: [], target: {} })).toEqual({ steps: [], target: {} });
  });

  it("round trips a scenario", () => {
    const text = toYaml(NEW_SCENARIO);
    const back = fromYaml(text);
    expect(back.steps).toEqual(NEW_SCENARIO.steps);
    expect((back.server?.data?.holding_registers as Record<string, unknown> | undefined)?.[0]).toEqual([1, 2, 3]);
    expect(text).toContain("target: { type: builtin }");
    expect(text).toContain("request: { function: read_holding_registers, address: 0, count: 3 }");
    expect(text).toContain("holding_registers: { 0: [ 1, 2, 3 ] }");
  });

  it("puts each fault on one line", () => {
    const text = toYaml({ steps: [{ faults: [{ action: "delay", delay_ms: 100 }] }] });
    expect(text).toContain("- { action: delay, delay_ms: 100 }");
  });

  it("reports errors", () => {
    expect(() => fromYaml("a: [")).toThrow();
    expect(() => fromYaml("- 1")).toThrow();
    expect(() => fromYaml("steps: 3")).toThrow();
  });
});

describe("isServerFile", () => {
  it("tells server files from scenarios", () => {
    expect(isServerFile(fromYaml("listen: { type: tcp, port: 1502 }\nfaults: []"))).toBe(true);
    expect(isServerFile(fromYaml("target: { type: builtin }\nsteps: []"))).toBe(false);
    expect(isServerFile(NEW_SERVER)).toBe(true);
    expect(isServerFile(NEW_SCENARIO)).toBe(false);
    expect(toYaml(NEW_SERVER)).toBe("protocol: modbus-tcp\nlisten: { type: tcp, host: 0.0.0.0, port: 502 }\n");
  });
});

describe("simulate", () => {
  it("writes one rule per line", () => {
    const server = { ...NEW_SERVER, simulate: [{ action: "increment", area: "holding_registers", address: 10, every_ms: 1000 }] };
    const text = toYaml(server);
    expect(text).toContain("simulate:\n  - { action: increment, area: holding_registers, address: 10, every_ms: 1000 }");
    expect(fromYaml(text)).toEqual(server);
  });
});

describe("links", () => {
  it("writes one link per line, and `on` stays text", () => {
    const server = { ...NEW_SERVER, links: [{ when: "on", from_address: 0, action: "set", address: 100, value: 1 }] };
    const text = toYaml(server);
    expect(text).toContain("links:\n  - { when: on, from_address: 0, action: set, address: 100, value: 1 }");
    expect(fromYaml(text)).toEqual(server);
  });
  it("drops the keys another action or condition does not take", () => {
    const set = { when: "on", from_bit: 2, action: "set", bit: 3, value: 1 };
    expect(clean(withLinkAction(set, "increment"))).toEqual({ when: "on", from_bit: 2, action: "increment" });
    expect(clean(withLinkAction({ action: "increment", step: 2, max: 9, wrap: false }, "random"))).toEqual({ action: "random", max: 9 });
    expect(clean(withLinkWhen(set, "equals"))).toEqual({ when: "equals", from_value: 1, action: "set", bit: 3, value: 1 });
    expect(clean(withLinkWhen({ when: "above", from: "x", from_value: 9, for_ms: 5, action: "copy" }, "start"))).toEqual({ when: "start", action: "set", value: 1 });
    expect(withLinkWhen({ action: "set", value: 1 }, "unchanged").for_ms).toBe(1000);
  });
});

describe("conditions", () => {
  it("are written on the rule's line, with one comparison", () => {
    const cond = withCompare({ address: 100, equals: 1 }, "not", 100);
    const server = { ...NEW_SERVER, simulate: [{ action: "increment", address: 101, if: cond }] };
    const text = toYaml(server);
    expect(text).toContain("  - { action: increment, address: 101, if: { address: 100, not: 100 } }");
    expect(compareOf((fromYaml(text) as ServerConfig).simulate![0].if!)).toBe("not");
    expect(clean(withCompare(cond, "not", undefined))).toEqual({ address: 100, not: 0 });
  });
});

describe("faults by address", () => {
  it("keeps an address range as plain YAML", () => {
    const server = { ...NEW_SERVER, faults: [{ action: "exception", area: "holding_registers", address: "100..109", exception_code: 2 }] };
    const text = toYaml(server);
    expect(text).toContain("{ action: exception, area: holding_registers, address: 100..109, exception_code: 2 }");
    expect(fromYaml(text)).toEqual(server);
  });
});

describe("new steps", () => {
  it("have no name and expect any good answer", () => {
    const s = newStep(true);
    expect(s.name).toBeUndefined();
    expect(s.expect).toEqual({ status: "ok" });
    expect(s.request?.function).toBe("read_holding_registers");
    expect(newStep(false).request).toEqual({});
  });
});

describe("sameFaults", () => {
  it("treats numbers sent back as text, key order and empty values as the same", () => {
    expect(sameFaults([{ action: "delay", delay_ms: 100, address: 3, count: undefined }], [{ address: "3", action: "delay", delay_ms: "100" }])).toBe(true);
    expect(sameFaults(undefined, [])).toBe(true);
  });
  it("sees a different action or a missing rule", () => {
    expect(sameFaults([{ action: "delay" }], [{ action: "no_response" }])).toBe(false);
    expect(sameFaults([{ action: "delay" }], [])).toBe(false);
  });
});
