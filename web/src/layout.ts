// Pane sizes: kept with the UI settings (uiState.ts), clamped to the window.
import { getSetting, setSetting } from "./uiState";
export interface PaneSizes {
  files: number; // width of the file list
  side: number; // width of the results / server column
  bottom: number; // height of the log
  server: number; // height of the server panel in the side column
}

export const DEFAULT_SIZES: PaneSizes = { files: 230, side: 480, bottom: 150, server: 300 };
const KEY = "sekimori.panes";

// Keeps every pane usable: the editor at least 320 px wide, the editor row at least 160 px high.
export function clampSizes(s: PaneSizes, width: number, height: number): PaneSizes {
  const clamp = (v: number, lo: number, hi: number) => Math.round(Math.min(Math.max(v, lo), Math.max(lo, hi)));
  const files = clamp(s.files, 140, Math.min(600, width - 320 - 260));
  const side = clamp(s.side, 260, width - files - 320);
  const bottom = clamp(s.bottom, 60, height - 40 - 160);
  const server = clamp(s.server, 80, height - 40 - bottom - 100);
  return { files, side, bottom, server };
}

export function loadSizes(): PaneSizes {
  try {
    const v = JSON.parse(getSetting(KEY) ?? "null") as Partial<PaneSizes> | null;
    if (v && typeof v === "object") {
      const out = { ...DEFAULT_SIZES };
      for (const k of Object.keys(DEFAULT_SIZES) as (keyof PaneSizes)[]) {
        if (typeof v[k] === "number" && Number.isFinite(v[k])) out[k] = v[k] as number;
      }
      return out;
    }
  } catch {
    // ignore a broken entry
  }
  return { ...DEFAULT_SIZES };
}

export function saveSizes(s: PaneSizes) {
  try {
    setSetting(KEY, JSON.stringify(s));
  } catch {
    // storage may be off; sizes then last until the window closes
  }
}

// Panes folded down to a strip or a heading: the file list, the log and the results.
// The results start folded: the tool is mostly used as a server; running a scenario opens them.
export interface Folded {
  files: boolean;
  log: boolean;
  results: boolean;
}
const FOLD_KEY = "sekimori.folded";

export function loadFolded(): Folded {
  try {
    const v = JSON.parse(getSetting(FOLD_KEY) ?? "null") as Partial<Folded> | null;
    return { files: v?.files === true, log: v?.log === true, results: v?.results !== false };
  } catch {
    return { files: false, log: false, results: true };
  }
}

export function saveFolded(f: Folded) {
  try {
    setSetting(FOLD_KEY, JSON.stringify(f));
  } catch {
    // ignore
  }
}
