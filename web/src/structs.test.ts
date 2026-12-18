import { describe, expect, it } from "vitest";
import { memberProblem, memberTypeChoices, moveItem, newMemberName, newStructName, renameStruct, structNameFree, structRows, typesFromRows } from "./structs";

describe("structures", () => {
  const types = { Motor: { Speed: "REAL", Faults: "DINT[4]" }, Line: { Main: "Motor", Spare: "Motor[2]" } };
  it("reads and writes the types map in order", () => {
    const rows = structRows(types);
    expect(rows.map((r) => r.name)).toEqual(["Motor", "Line"]);
    expect(rows[0].members).toEqual([
      { name: "Speed", type: "REAL" },
      { name: "Faults", type: "DINT", size: 4 },
    ]);
    expect(typesFromRows(rows)).toEqual(types);
    expect(typesFromRows([])).toBeUndefined();
    expect(typesFromRows([{ name: "Empty", members: [] }])).toEqual({ Empty: {} });
    expect(structRows(undefined)).toEqual([]);
  });
  it("offers only the structures above as member types", () => {
    const rows = structRows(types);
    expect(memberTypeChoices("REAL", rows, 0)).not.toContain("Motor");
    expect(memberTypeChoices("Motor", rows, 1)).toContain("Motor");
    expect(memberTypeChoices("REAL", rows, 1)).not.toContain("Line");
    expect(memberTypeChoices("Valve", rows, 1)[0]).toBe("Valve");
  });
  it("names new structures and members", () => {
    expect(newStructName(structRows({ Struct1: {} }))).toBe("Struct2");
    expect(newMemberName([{ name: "Member1", type: "DINT" }])).toBe("Member2");
    expect(structNameFree("Pump", structRows(types))).toBe(true);
    expect(structNameFree("Motor", structRows(types))).toBe(false);
    expect(structNameFree("dint", [])).toBe(false);
    expect(structNameFree("1x", [])).toBe(false);
    expect(structNameFree("", [])).toBe(false);
  });
  it("renames a structure where it is used", () => {
    const r = renameStruct(structRows(types), { P1: "Motor", P2: "Motor[3]", S: "REAL", M: "Motorx" }, "Motor", "Pump");
    expect(typesFromRows(r.rows)).toEqual({ Pump: { Speed: "REAL", Faults: "DINT[4]" }, Line: { Main: "Pump", Spare: "Pump[2]" } });
    expect(r.tags).toEqual({ P1: "Pump", P2: "Pump[3]", S: "REAL", M: "Motorx" });
  });
  it("finds BOOL arrays and moves rows", () => {
    expect(memberProblem({ name: "F", type: "BOOL", size: 8 })).toBe("boolArray");
    expect(memberProblem({ name: "F", type: "BOOL" })).toBe("");
    expect(moveItem([1, 2, 3], 0, 1)).toEqual([2, 1, 3]);
    const a = [1, 2];
    expect(moveItem(a, 0, -1)).toBe(a);
  });
});
