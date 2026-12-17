// Showing and typing values in the memory view, for any type the program reports
// (BOOL, SINT..LINT, USINT..ULINT, REAL, LREAL).
export type WordFormat = "dec" | "signed" | "hex";

interface IntType {
  bits: number;
  signed: boolean;
}

const INT_TYPES: Record<string, IntType> = {
  SINT: { bits: 8, signed: true },
  INT: { bits: 16, signed: true },
  DINT: { bits: 32, signed: true },
  LINT: { bits: 64, signed: true },
  USINT: { bits: 8, signed: false },
  UINT: { bits: 16, signed: false },
  UDINT: { bits: 32, signed: false },
  ULINT: { bits: 64, signed: false },
};

export const isReal = (type: string) => type === "REAL" || type === "LREAL";
export const isBool = (type: string) => type === "BOOL";
// Whether the dec / signed / hex choice means something for this type.
export const hasFormats = (type: string) => INT_TYPES[type] !== undefined;

export function formatValue(v: number, format: WordFormat, type: string): string {
  if (isBool(type)) return v ? "1" : "0";
  const it = INT_TYPES[type];
  if (!it || it.bits > 32) return String(v);
  const range = 2 ** it.bits;
  const unsigned = v < 0 ? v + range : v;
  if (format === "hex") return unsigned.toString(16).toUpperCase().padStart(it.bits / 4, "0");
  if (format === "signed") return String(unsigned >= range / 2 ? unsigned - range : unsigned);
  return String(it.signed ? v : unsigned);
}

// "100", "-1", "0x1F", "1F" (in hex view), "on"/"off", "2.5" (REAL). Returns null when it is not
// a value of the type. An unsigned type takes negative values as their bit pattern (-1 -> 65535).
export function parseValue(text: string, format: WordFormat, type: string): number | null {
  const s = text.trim().toLowerCase();
  if (isBool(type)) {
    if (["1", "on", "true"].includes(s)) return 1;
    if (["0", "off", "false"].includes(s)) return 0;
    return null;
  }
  if (isReal(type)) {
    if (!/^[-+]?(\d+\.?\d*|\.\d+)(e[-+]?\d+)?$/.test(s)) return null;
    return Number(s);
  }
  const it = INT_TYPES[type] ?? INT_TYPES.UINT;
  let v: number;
  if (/^0x[0-9a-f]+$/.test(s)) v = parseInt(s.slice(2), 16);
  else if (format === "hex" && /^[0-9a-f]+$/.test(s)) v = parseInt(s, 16);
  else if (/^-?\d+$/.test(s)) v = Number(s);
  else return null;
  if (it.bits > 32) return Number.isSafeInteger(v) ? v : null;
  const range = 2 ** it.bits;
  const min = -range / 2;
  const max = it.signed ? range / 2 - 1 : range - 1;
  if (v < min || v > (it.signed && format === "hex" ? range - 1 : max)) return null;
  if (it.signed) return v >= range / 2 ? v - range : v; // hex typed for a signed type
  return v < 0 ? v + range : v;
}

// The old names, for a 16-bit register or a bit.
export const formatWord = (v: number, format: WordFormat, bits: boolean) => formatValue(v, format, bits ? "BOOL" : "UINT");
export const parseWord = (text: string, format: WordFormat, bits: boolean) => parseValue(text, format, bits ? "BOOL" : "UINT");
