import { describe, expect, it } from "vitest";
import { groupFiles } from "./fileList";

const files = [
  { path: "a.yaml", size: 1, kind: "scenario" as const },
  { path: "server-a.yaml", size: 1, kind: "server" as const },
  { path: "notes.txt", size: 1 },
];

describe("groupFiles", () => {
  it("puts server files first, then scenarios, then the rest", () => {
    expect(groupFiles(files, "").map((g) => g.kind)).toEqual(["server", "scenario", "other"]);
  });
  it("filters by a word in the path, ignoring case", () => {
    const g = groupFiles(files, "SERVER");
    expect(g).toHaveLength(1);
    expect(g[0].files[0].path).toBe("server-a.yaml");
  });
});
