import { describe, expect, it } from "vitest";
import { shownKeys, switchState } from "./components/ProtocolKeys";

describe("protocol key fields", () => {
  it("reads a switch from true/false and on/off, else its default", () => {
    expect(switchState(undefined, true)).toBe(true);
    expect(switchState(undefined, false)).toBe(false);
    expect(switchState("off", true)).toBe(false);
    expect(switchState("on", false)).toBe(true);
    expect(switchState(false, true)).toBe(false);
  });
  it("counts the fields and tags as shown", () => {
    const s = shownKeys([{ name: "frame", label: "Frame", kind: "choice", choices: [] }]);
    expect(s.has("frame")).toBe(true);
    expect(s.has("tags")).toBe(true);
    expect(s.has("types")).toBe(true);
    expect(s.has("checksum")).toBe(false);
  });
});
