// A tag protocol's `tags:` map ({ Speed: REAL, Counts: "DINT[10]" }) as rows for the form.

export const TAG_TYPES = ["BOOL", "SINT", "INT", "DINT", "LINT", "USINT", "UINT", "UDINT", "ULINT", "REAL", "LREAL", "STRING"] as const;

// The structure names of a `types:` map ({ Motor: { Speed: REAL } } -> [Motor]).
export function typeNames(types: unknown): string[] {
  if (!types || typeof types !== "object" || Array.isArray(types)) return [];
  return Object.keys(types as Record<string, unknown>);
}

// The choices for a row: the built-in types, the file's structures, and what the row has if it is none of them.
export function tagTypeChoices(current: string, types: unknown): string[] {
  const out: string[] = [...TAG_TYPES, ...typeNames(types)];
  if (!out.some((v) => v.toUpperCase() === current.toUpperCase())) out.unshift(current);
  return out;
}

export interface TagRow {
  name: string;
  type: string; // one of TAG_TYPES, or what the YAML had
  size?: number; // an array of size elements; undefined for one value
}

// "DINT[10]" -> { type: DINT, size: 10 }; "REAL" -> { type: REAL }; a structure keeps its case ("Motor").
export function parseTagType(text: string): { type: string; size?: number } {
  const m = /^\s*([A-Za-z_][A-Za-z0-9_]*)\s*(?:\[\s*(\d+)\s*\])?\s*$/.exec(text);
  if (!m) return { type: text };
  const up = m[1].toUpperCase();
  const type = (TAG_TYPES as readonly string[]).includes(up) ? up : m[1];
  return m[2] === undefined ? { type } : { type, size: Number(m[2]) };
}

export function formatTagType(row: { type: string; size?: number }): string {
  return row.size === undefined ? row.type : `${row.type}[${row.size}]`;
}

export function tagRows(tags: unknown): TagRow[] {
  if (!tags || typeof tags !== "object" || Array.isArray(tags)) return [];
  return Object.entries(tags as Record<string, unknown>).map(([name, t]) => ({ name, ...parseTagType(String(t)) }));
}

// Rows back to the map, in their order; undefined when there are none.
export function tagsFromRows(rows: TagRow[]): Record<string, string> | undefined {
  if (rows.length === 0) return undefined;
  const out: Record<string, string> = {};
  for (const r of rows) out[r.name] = formatTagType(r);
  return out;
}

// A name not used yet: Tag1, Tag2, ...
export function newTagName(rows: TagRow[]): string {
  for (let i = 1; ; ++i) if (!rows.some((r) => r.name === `Tag${i}`)) return `Tag${i}`;
}

// The values view of a running tag server: every tag in one list; an array shows a few values
// until it is opened, then its elements, TAG_PAGE at a time.
export const TAG_PREVIEW = 4;
export const TAG_PAGE = 100;

// How many values to read for a tag of `size` elements (open: the array is unfolded; shown: how
// many of its elements are listed).
export function tagReadCount(size: number, open: boolean, shown: number): number {
  if (size <= 1) return Math.max(0, size);
  return Math.min(size, open ? Math.max(1, shown) : TAG_PREVIEW);
}

// "1, 2, 3, 4, …" for a folded array.
export function tagPreview(values: string[], size: number): string {
  const head = values.slice(0, Math.min(values.length, TAG_PREVIEW)).join(", ");
  return size > TAG_PREVIEW ? `${head}, …` : head;
}

// The tags whose name has the text in it (case ignored); all of them for "".
export function filterTags<T extends { name: string }>(tags: T[], text: string): T[] {
  const s = text.trim().toLowerCase();
  return s === "" ? tags : tags.filter((t) => t.name.toLowerCase().includes(s));
}
