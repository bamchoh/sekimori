// The file list: filtered by a word, in groups by kind (server files first: the tool is mostly
// used as a server).
import type { FileInfo } from "./api";

export type FileGroup = { kind: "server" | "scenario" | "other"; files: FileInfo[] };

export function groupFiles(files: FileInfo[], filter: string): FileGroup[] {
  const word = filter.trim().toLowerCase();
  const shown = word ? files.filter((f) => f.path.toLowerCase().includes(word)) : files;
  const groups: FileGroup[] = [
    { kind: "server", files: shown.filter((f) => f.kind === "server") },
    { kind: "scenario", files: shown.filter((f) => f.kind === "scenario") },
    { kind: "other", files: shown.filter((f) => f.kind === undefined) },
  ];
  return groups.filter((g) => g.files.length > 0);
}

// A path for a new file, so Save works at once: servers/<protocol>.yaml or
// scenarios/new-scenario.yaml, with -2, -3... when the name is taken.
export function suggestPath(kind: "server" | "scenario", protocol: string | undefined, files: FileInfo[]): string {
  const base = kind === "server" ? `servers/${protocol || "server"}` : "scenarios/new-scenario";
  const taken = new Set(files.map((f) => f.path));
  if (!taken.has(`${base}.yaml`)) return `${base}.yaml`;
  for (let n = 2; ; n++) if (!taken.has(`${base}-${n}.yaml`)) return `${base}-${n}.yaml`;
}
