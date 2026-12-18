import { describe, expect, it } from "vitest";
import { areaLabel, functionLabel, KNOWN_PROTOCOLS } from "./protocols";

describe("labels for areas and functions", () => {
  it("puts the name for people after the YAML name", () => {
    expect(areaLabel({ name: "DM", type: "UINT", size: 10, title: "Data memory" })).toBe("DM — Data memory");
  });
  it("shows the YAML name alone when there is no title", () => {
    expect(areaLabel({ name: "coils", type: "BOOL", size: 1 })).toBe("coils");
    const p = { ...KNOWN_PROTOCOLS[0], function_titles: { read_coils: "Read coils" } };
    expect(functionLabel(p, "read_coils")).toBe("read_coils — Read coils");
    expect(functionLabel(p, "write_single_coil")).toBe("write_single_coil");
  });
});
