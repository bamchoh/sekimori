import { describe, expect, it } from "vitest";
import { clampSizes, DEFAULT_SIZES } from "./layout";

describe("clampSizes", () => {
  it("keeps sizes that fit", () => {
    expect(clampSizes(DEFAULT_SIZES, 1600, 900)).toEqual(DEFAULT_SIZES);
  });
  it("keeps every pane usable", () => {
    const s = clampSizes({ files: 10, side: 5000, bottom: 5000, server: 5000 }, 1200, 800);
    expect(s.files).toBe(140);
    expect(1200 - s.files - s.side).toBeGreaterThanOrEqual(320); // the editor
    expect(800 - 40 - s.bottom).toBeGreaterThanOrEqual(160);
    expect(s.server).toBeGreaterThanOrEqual(80);
  });
});
