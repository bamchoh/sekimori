import { describe, expect, it } from "vitest";
import { formatTagType, newTagName, parseTagType, tagRows, tagsFromRows } from "./tags";

describe("tags", () => {
  it("reads and writes types", () => {
    expect(parseTagType("DINT[10]")).toEqual({ type: "DINT", size: 10 });
    expect(parseTagType("real")).toEqual({ type: "REAL" });
    expect(parseTagType("?")).toEqual({ type: "?" });
    expect(formatTagType({ type: "INT", size: 3 })).toBe("INT[3]");
  });
  it("keeps the order of the map", () => {
    const rows = tagRows({ Speed: "REAL", Counts: "DINT[10]", "Program:Main.Step": "INT" });
    expect(rows.map((r) => r.name)).toEqual(["Speed", "Counts", "Program:Main.Step"]);
    expect(tagsFromRows(rows)).toEqual({ Speed: "REAL", Counts: "DINT[10]", "Program:Main.Step": "INT" });
    expect(tagsFromRows([])).toBeUndefined();
    expect(tagRows(undefined)).toEqual([]);
  });
  it("names a new tag", () => {
    expect(newTagName(tagRows({ Tag1: "INT" }))).toBe("Tag2");
  });
});
