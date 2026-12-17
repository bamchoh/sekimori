// Showing and typing register values in the memory view.
export type WordFormat = "dec" | "signed" | "hex";

export function formatWord(v: number, format: WordFormat, bits: boolean): string {
  if (bits) return v ? "1" : "0";
  if (format === "hex") return v.toString(16).toUpperCase().padStart(4, "0");
  if (format === "signed") return String(v >= 0x8000 ? v - 0x10000 : v);
  return String(v);
}

// "100", "-1", "0x1F", "1F" (in hex view), "on"/"off". Returns null when it is not a value.
export function parseWord(text: string, format: WordFormat, bits: boolean): number | null {
  const s = text.trim().toLowerCase();
  if (bits) {
    if (["1", "on", "true"].includes(s)) return 1;
    if (["0", "off", "false"].includes(s)) return 0;
    return null;
  }
  let v: number;
  if (/^0x[0-9a-f]+$/.test(s)) v = parseInt(s.slice(2), 16);
  else if (format === "hex" && /^[0-9a-f]+$/.test(s)) v = parseInt(s, 16);
  else if (/^-?\d+$/.test(s)) v = Number(s);
  else return null;
  if (v < -32768 || v > 65535) return null;
  return v < 0 ? v + 0x10000 : v;
}
