import { describe, expect, it } from "vitest";
import { groupFiles, suggestPath } from "./fileList";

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

describe("suggestPath", () => {
  it("names a new server after its protocol and a new scenario plainly", () => {
    expect(suggestPath("server", "modbus-tcp", [])).toBe("servers/modbus-tcp.yaml");
    expect(suggestPath("scenario", "modbus-tcp", [])).toBe("scenarios/new-scenario.yaml");
  });
  it("adds a number when the name is taken", () => {
    const taken = [
      { path: "servers/modbus-tcp.yaml", size: 1 },
      { path: "servers/modbus-tcp-2.yaml", size: 1 },
    ];
    expect(suggestPath("server", "modbus-tcp", taken)).toBe("servers/modbus-tcp-3.yaml");
  });
});
