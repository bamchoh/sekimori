// A tag protocol's structures (EtherNet/IP `types:`): { Motor: { Speed: REAL, Faults: "DINT[4]" } }
// as rows for the form. Members are written like tags (TYPE or "TYPE[n]").
import { TAG_TYPES, formatTagType, parseTagType, tagRows, type TagRow } from "./tags";

export interface StructRow {
  name: string;
  members: TagRow[];
}

export function structRows(types: unknown): StructRow[] {
  if (!types || typeof types !== "object" || Array.isArray(types)) return [];
  return Object.entries(types as Record<string, unknown>).map(([name, m]) => ({ name, members: tagRows(m) }));
}

// Rows back to the map, in their order; undefined when there are none. A structure with no
// members stays ({}) so the server can say what is wrong with it.
export function typesFromRows(rows: StructRow[]): Record<string, Record<string, string>> | undefined {
  if (rows.length === 0) return undefined;
  const out: Record<string, Record<string, string>> = {};
  for (const s of rows) {
    const members: Record<string, string> = {};
    for (const m of s.members) members[m.name] = formatTagType(m);
    out[s.name] = members;
  }
  return out;
}

// A member's choices: the built-in types and the structures above this one (a member can only be
// an earlier structure), and what the member has if it is none of them.
export function memberTypeChoices(current: string, rows: StructRow[], index: number): string[] {
  const out: string[] = [...TAG_TYPES, ...rows.slice(0, index).map((r) => r.name)];
  if (!out.some((v) => v.toUpperCase() === current.toUpperCase())) out.unshift(current);
  return out;
}

// A name not used yet by a structure or a built-in type: Struct1, Struct2, ...
export function newStructName(rows: StructRow[]): string {
  for (let i = 1; ; ++i) if (!rows.some((r) => r.name === `Struct${i}`)) return `Struct${i}`;
}

// Whether a name can be a new structure name (not empty, not a built-in type, not taken).
export function structNameFree(name: string, rows: StructRow[]): boolean {
  if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(name)) return false;
  if ((TAG_TYPES as readonly string[]).includes(name.toUpperCase())) return false;
  return !rows.some((r) => r.name === name);
}

// A new member name: Member1, Member2, ...
export function newMemberName(members: TagRow[]): string {
  for (let i = 1; ; ++i) if (!members.some((m) => m.name === `Member${i}`)) return `Member${i}`;
}

// Why a member cannot be used, or "" (the server says the same when the file is loaded).
export function memberProblem(m: TagRow): "" | "boolArray" {
  return m.type === "BOOL" && m.size !== undefined ? "boolArray" : "";
}

// A type text with the structure renamed ("Motor[2]" -> "Pump[2]"); others unchanged.
function renameIn(text: string, from: string, to: string): string {
  const t = parseTagType(text);
  return t.type === from ? formatTagType({ type: to, size: t.size }) : text;
}

// Renames a structure and every member and tag that uses it.
export function renameStruct(rows: StructRow[], tags: unknown, from: string, to: string): { rows: StructRow[]; tags: unknown } {
  const nextRows = rows.map((s) => ({
    name: s.name === from ? to : s.name,
    members: s.members.map((m) => (m.type === from ? { ...m, type: to } : m)),
  }));
  let nextTags = tags;
  if (tags && typeof tags === "object" && !Array.isArray(tags)) {
    const out: Record<string, unknown> = {};
    for (const [k, v] of Object.entries(tags as Record<string, unknown>)) out[k] = typeof v === "string" ? renameIn(v, from, to) : v;
    nextTags = out;
  }
  return { rows: nextRows, tags: nextTags };
}

// Moves item i by d (-1 up, +1 down); the same array when it cannot move.
export function moveItem<T>(items: T[], i: number, d: number): T[] {
  const j = i + d;
  if (j < 0 || j >= items.length) return items;
  const out = items.slice();
  [out[i], out[j]] = [out[j], out[i]];
  return out;
}
