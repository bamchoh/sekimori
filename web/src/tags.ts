// A tag protocol's `tags:` map ({ Speed: REAL, Counts: "DINT[10]" }) as rows for the form.

export const TAG_TYPES = ["BOOL", "SINT", "INT", "DINT", "LINT", "USINT", "UINT", "UDINT", "ULINT", "REAL", "LREAL"] as const;

export interface TagRow {
  name: string;
  type: string; // one of TAG_TYPES, or what the YAML had
  size?: number; // an array of size elements; undefined for one value
}

// "DINT[10]" -> { type: DINT, size: 10 }; "REAL" -> { type: REAL }.
export function parseTagType(text: string): { type: string; size?: number } {
  const m = /^\s*([A-Za-z]+)\s*(?:\[\s*(\d+)\s*\])?\s*$/.exec(text);
  if (!m) return { type: text };
  return m[2] === undefined ? { type: m[1].toUpperCase() } : { type: m[1].toUpperCase(), size: Number(m[2]) };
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
