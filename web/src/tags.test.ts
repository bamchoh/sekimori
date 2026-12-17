import { describe, expect, it } from "vitest";
import { filterTags, formatTagType, newTagName, parseTagType, tagPreview, tagReadCount, tagRows, tagsFromRows, tagTypeChoices } from "./tags";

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
  it("keeps the case of a structure and offers the file's structures", () => {
    expect(parseTagType("Motor[2]")).toEqual({ type: "Motor", size: 2 });
    expect(parseTagType("string")).toEqual({ type: "STRING" });
    const types = { Motor: { Speed: "REAL" } };
    expect(tagTypeChoices("Motor", types)).toContain("Motor");
    expect(tagTypeChoices("STRING", types)).toContain("STRING");
    expect(tagTypeChoices("Valve", types)[0]).toBe("Valve");
  });
});

describe("tag values", () => {
  it("reads a few values of a folded array and a page of an open one", () => {
    expect(tagReadCount(1, false, 100)).toBe(1);
    expect(tagReadCount(10, false, 100)).toBe(4);
    expect(tagReadCount(3, false, 100)).toBe(3);
    expect(tagReadCount(10, true, 100)).toBe(10);
    expect(tagReadCount(500, true, 100)).toBe(100);
    expect(tagReadCount(500, true, 200)).toBe(200);
  });
  it("shows a folded array briefly", () => {
    expect(tagPreview(["1", "2", "3", "4"], 10)).toBe("1, 2, 3, 4, …");
    expect(tagPreview(["1", "2"], 2)).toBe("1, 2");
  });
  it("filters by name", () => {
    const tags = [{ name: "Speed" }, { name: "Motor.Speed" }, { name: "Count" }];
    expect(filterTags(tags, "speed").map((t) => t.name)).toEqual(["Speed", "Motor.Speed"]);
    expect(filterTags(tags, " ")).toHaveLength(3);
  });
});
