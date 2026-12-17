import { describe, expect, it } from "vitest";
import { formatValue, formatWord, parseValue, parseWord } from "./memory";

describe("memory values", () => {
  it("formats words and bits", () => {
    expect(formatWord(65535, "dec", false)).toBe("65535");
    expect(formatWord(65535, "signed", false)).toBe("-1");
    expect(formatWord(31, "hex", false)).toBe("001F");
    expect(formatWord(1, "dec", true)).toBe("1");
  });
  it("reads what is typed", () => {
    expect(parseWord("-1", "dec", false)).toBe(65535);
    expect(parseWord("0x1f", "dec", false)).toBe(31);
    expect(parseWord("1F", "hex", false)).toBe(31);
    expect(parseWord("1F", "dec", false)).toBeNull();
    expect(parseWord("70000", "dec", false)).toBeNull();
    expect(parseWord("12abc", "dec", false)).toBeNull();
    expect(parseWord("on", "dec", true)).toBe(1);
    expect(parseWord("2", "dec", true)).toBeNull();
  });
});

describe("values of other types", () => {
  it("formats and reads them", () => {
    expect(formatValue(-5, "dec", "DINT")).toBe("-5");
    expect(formatValue(-5, "hex", "DINT")).toBe("FFFFFFFB");
    expect(formatValue(2.5, "dec", "REAL")).toBe("2.5");
    expect(parseValue("2.5", "dec", "REAL")).toBe(2.5);
    expect(parseValue("-1e3", "dec", "LREAL")).toBe(-1000);
    expect(parseValue("abc", "dec", "REAL")).toBeNull();
    expect(parseValue("-40000", "dec", "INT")).toBeNull();
    expect(parseValue("40000", "dec", "INT")).toBeNull();
    expect(parseValue("FFFF", "hex", "INT")).toBe(-1);
    expect(parseValue("-1", "dec", "UDINT")).toBe(4294967295);
  });
});
