// The UI's settings (language, pane sizes, folded panes). The page's own storage does not last in
// sekimori.exe: the page's address has a new port each start, and storage belongs to the address.
// So the settings are kept by the program (GET / PUT /api/ui-state, a file in the user's app data)
// and read once before the page is drawn. localStorage is still written, for a browser on `serve`.
let state: Record<string, string> = {};
let timer: ReturnType<typeof setTimeout> | undefined;

export async function loadUiState(): Promise<void> {
  try {
    const res = await fetch("/api/ui-state");
    if (!res.ok) return;
    const data = (await res.json()) as Record<string, unknown>;
    for (const [k, v] of Object.entries(data)) if (typeof v === "string") state[k] = v;
  } catch {
    // no program (tests, a page opened from disk): localStorage only
  }
}

export function getSetting(key: string): string | null {
  if (key in state) return state[key];
  try {
    return localStorage.getItem(key);
  } catch {
    return null;
  }
}

export function setSetting(key: string, value: string) {
  state = { ...state, [key]: value };
  try {
    localStorage.setItem(key, value);
  } catch {
    // storage may be off
  }
  // Pane sizes change on every mouse move while dragging: write once it settles.
  if (timer) clearTimeout(timer);
  timer = setTimeout(() => {
    timer = undefined;
    fetch("/api/ui-state", { method: "PUT", body: JSON.stringify(state) }).catch(() => {});
  }, 300);
}

// For tests.
export function resetUiState(values: Record<string, string> = {}) {
  state = { ...values };
}
