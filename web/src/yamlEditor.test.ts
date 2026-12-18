import { describe, expect, it } from "vitest";
import { errorLine } from "./components/YamlEditor";

describe("errorLine", () => {
  it("reads the line an error names, in either language", () => {
    expect(errorLine("line 3: unknown key")).toBe(3);
    expect(errorLine("12 行目: 知らないキー")).toBe(12);
    expect(errorLine("cannot save")).toBeUndefined();
    expect(errorLine(undefined)).toBeUndefined();
  });
});
