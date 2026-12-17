import { describe, expect, it } from "vitest";
import { formatWord, parseWord } from "./memory";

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
