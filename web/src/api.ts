// Calls to the sekimori HTTP API (see src/core/http/api.hpp).
import type { Lang } from "./i18n";
import type { AreaInfo, ProtocolInfo } from "./protocols";

let currentLang: Lang = "ja";
export function setApiLang(lang: Lang) {
  currentLang = lang;
}

export class ApiError extends Error {}

async function call<T>(method: string, url: string, body?: string): Promise<T> {
  const headers: Record<string, string> = { "Accept-Language": currentLang };
  if (body !== undefined) headers["Content-Type"] = "text/plain; charset=utf-8";
  let res: Response;
  try {
    res = await fetch(url, { method, body, headers });
  } catch (e) {
    throw new ApiError(String(e));
  }
  const type = res.headers.get("Content-Type") ?? "";
  const data = type.includes("json") ? await res.json() : await res.text();
  if (!res.ok) throw new ApiError((data && (data as { error?: string }).error) || res.statusText);
  return data as T;
}

const encodePath = (p: string) => p.split("/").map(encodeURIComponent).join("/");

export interface Status {
  name: string;
  version: string;
  workspace: string;
  server: boolean;
  lang: string;
}
export interface FileInfo {
  path: string;
  size: number;
  kind?: "server" | "scenario"; // YAML files the program could read
}
export interface StepResult {
  name: string;
  index: number;
  iteration: number;
  passed: boolean;
  reasons: string[];
  status?: string;
  message?: string;
  elapsed_ms?: number;
  request?: string;
  response?: string;
  exception_code?: number;
  values?: number[];
}
export interface LogEntry {
  seq: number;
  at: number;
  source: string;
  kind: "rx" | "tx" | "info" | "fault" | "error";
  peer: string;
  data: string;
  text: string;
}
export interface RunResult {
  run: number;
  name: string;
  passed: boolean;
  error: string;
  elapsed_ms: number;
  summary: { steps: number; passed: number; failed: number };
  steps: StepResult[];
}
export interface ServerState {
  running: boolean;
  protocol?: string;
  title?: string;
  address_style?: "registers" | "tags";
  areas?: AreaInfo[];
  listen?: string;
  faults?: Record<string, unknown>[];
  simulate?: number;
}
export interface Memory {
  area: string;
  address: number;
  values: number[];
}

export const api = {
  status: () => call<Status>("GET", "/api/status"),
  protocols: () => call<ProtocolInfo[]>("GET", "/api/protocols"),
  files: () => call<{ files: FileInfo[] }>("GET", "/api/files"),
  read: (path: string) => call<string>("GET", "/api/files/" + encodePath(path)),
  save: (path: string, text: string) => call<{ saved: string }>("PUT", "/api/files/" + encodePath(path), text),
  remove: (path: string) => call<{ deleted: string }>("DELETE", "/api/files/" + encodePath(path)),
  validate: (yaml: string) =>
    call<{ ok: boolean; error?: string; kind?: "scenario" | "server"; name?: string; steps?: number; protocol?: string; listen?: string }>(
      "POST",
      "/api/validate",
      yaml,
    ),
  run: (yaml: string) => call<RunResult>("POST", "/api/run", yaml),
  cancel: () => call<{ running: number }>("POST", "/api/run/cancel"),
  server: () => call<ServerState>("GET", "/api/server"),
  startServer: (yaml: string) => call<ServerState>("POST", "/api/server", yaml),
  stopServer: () => call<ServerState>("DELETE", "/api/server"),
  restartServer: () => call<ServerState>("POST", "/api/server/restart"),
  setFaults: (yaml: string) => call<ServerState>("PUT", "/api/server/faults", yaml),
  memory: (area: string, address: number, count: number) =>
    call<Memory>("GET", `/api/server/memory?area=${encodeURIComponent(area)}&address=${address}&count=${count}`),
  writeMemory: (area: string, address: number, values: number[]) =>
    call<{ written: number }>("PUT", "/api/server/memory", JSON.stringify({ area, address, values })),
  log: (since: number) => call<{ last: number; entries: LogEntry[] }>("GET", "/api/log?since=" + since),
};

export type Event =
  | { type: "hello" }
  | { type: "log"; entry: LogEntry }
  | { type: "run_started"; run: number; name: string; steps: number }
  | { type: "step"; run: number; step: StepResult }
  | { type: "run_finished"; run: number; passed: boolean; error: string };

// Keeps a WebSocket to /api/events open, reconnecting after it drops.
export function connectEvents(onEvent: (e: Event) => void, onState: (live: boolean) => void): () => void {
  let ws: WebSocket | null = null;
  let stopped = false;
  let timer: ReturnType<typeof setTimeout> | undefined;
  const open = () => {
    const proto = location.protocol === "https:" ? "wss:" : "ws:";
    ws = new WebSocket(`${proto}//${location.host}/api/events`);
    ws.onopen = () => onState(true);
    ws.onmessage = (m) => {
      try {
        onEvent(JSON.parse(m.data as string) as Event);
      } catch {
        /* not ours */
      }
    };
    ws.onclose = () => {
      onState(false);
      if (!stopped) timer = setTimeout(open, 2000);
    };
  };
  open();
  return () => {
    stopped = true;
    clearTimeout(timer);
    ws?.close();
  };
}
