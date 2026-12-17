// The scenario as the form edits it: the same shape as the YAML file
// (see README.md), so converting between the two loses only comments.
import YAML, { isMap, isPair, isScalar, isSeq } from "yaml";

export type Scalar = number | string;

export interface Endpoint {
  type?: "builtin" | "tcp" | "udp" | "serial";
  host?: string;
  port?: Scalar;
  baud_rate?: Scalar;
  data_bits?: Scalar;
  parity?: "none" | "odd" | "even";
  stop_bits?: Scalar;
}

export interface Fault {
  action: string;
  function?: Scalar;
  unit?: Scalar;
  skip?: Scalar;
  count?: Scalar;
  probability?: Scalar;
  delay_ms?: Scalar;
  exception_code?: Scalar;
  offset?: Scalar;
  xor?: Scalar;
  length?: Scalar;
  data?: string;
  split_at?: Scalar;
  split_delay_ms?: Scalar;
}

export interface Request {
  function?: Scalar;
  address?: Scalar;
  count?: Scalar;
  value?: Scalar;
  values?: Scalar[];
  raw?: string;
}

export interface Expect {
  status?: string;
  exception?: Scalar;
  values?: Scalar[];
  response?: string;
  max_ms?: Scalar;
  min_ms?: Scalar;
}

export interface Step {
  name?: string;
  wait_ms?: Scalar;
  reconnect?: boolean;
  request?: Request;
  faults?: Fault[];
  expect?: Expect;
  repeat?: Scalar;
}

export type Area = "coils" | "discrete_inputs" | "holding_registers" | "input_registers";
export const AREAS: Area[] = ["holding_registers", "input_registers", "coils", "discrete_inputs"];

export interface SimRule {
  action: string;
  area?: Area;
  address?: Scalar;
  count?: Scalar;
  every_ms?: Scalar;
  step?: Scalar;
  min?: Scalar;
  max?: Scalar;
  wrap?: boolean;
  values?: Scalar[];
}

export const SIM_ACTIONS = ["increment", "decrement", "toggle", "random", "sequence"] as const;

export interface ServerConfig {
  protocol?: string;
  listen?: Endpoint;
  unit?: Scalar;
  data?: Partial<Record<Area, Record<string, Scalar | Scalar[]>>>;
  faults?: Fault[];
  simulate?: SimRule[];
  persist?: string;
}

export interface Scenario {
  name?: string;
  description?: string;
  protocol?: string;
  target?: Endpoint;
  unit?: Scalar;
  timeout_ms?: Scalar;
  server?: ServerConfig;
  steps?: Step[];
}

export const FUNCTIONS = [
  "read_holding_registers",
  "read_input_registers",
  "read_coils",
  "read_discrete_inputs",
  "write_single_register",
  "write_multiple_registers",
  "write_single_coil",
  "write_multiple_coils",
] as const;

export const FAULT_ACTIONS = [
  "delay",
  "no_response",
  "exception",
  "corrupt",
  "truncate",
  "bad_checksum",
  "wrong_transaction_id",
  "wrong_unit",
  "wrong_function",
  "garbage",
  "duplicate",
  "split",
  "disconnect",
  "close_after_reply",
] as const;

// The parameters each action uses, besides the common ones.
export const FAULT_PARAMS: Record<string, (keyof Fault)[]> = {
  exception: ["exception_code"],
  corrupt: ["offset", "xor"],
  truncate: ["length"],
  garbage: ["data"],
  split: ["split_at", "split_delay_ms"],
};

export const STATUSES = ["ok", "exception", "timeout", "error"] as const;

export const NEW_SCENARIO: Scenario = {
  name: "new scenario",
  protocol: "modbus-tcp",
  target: { type: "builtin" },
  unit: 1,
  timeout_ms: 500,
  server: { data: { holding_registers: { "0": [1, 2, 3] } } },
  steps: [
    {
      name: "read",
      request: { function: "read_holding_registers", address: 0, count: 3 },
      expect: { status: "ok", values: [1, 2, 3] },
    },
  ],
};

// "12" -> 12, "0x1F" stays text (the server reads it), "" -> undefined.
export function toScalar(text: string): Scalar | undefined {
  const s = text.trim();
  if (s === "") return undefined;
  if (/^-?\d+$/.test(s)) return Number(s);
  if (/^-?\d*\.\d+$/.test(s)) return Number(s);
  return s;
}

export function fromScalar(v: Scalar | undefined): string {
  return v === undefined ? "" : String(v);
}

// "1, 2 0x10" -> [1, 2, "0x10"]
export function toList(text: string): Scalar[] | undefined {
  const items = text
    .split(/[\s,]+/)
    .map(toScalar)
    .filter((v): v is Scalar => v !== undefined);
  return items.length ? items : undefined;
}

export function fromList(v: Scalar | Scalar[] | undefined): string {
  if (v === undefined) return "";
  return Array.isArray(v) ? v.join(", ") : String(v);
}

// Drops empty values so the YAML stays short.
export function clean<T>(value: T): T {
  if (Array.isArray(value)) return value.map(clean) as T;
  if (value && typeof value === "object") {
    const out: Record<string, unknown> = {};
    for (const [k, v] of Object.entries(value as Record<string, unknown>)) {
      if (v === undefined || v === null || v === "") continue;
      const c = clean(v);
      if (Array.isArray(c) && c.length === 0 && k !== "steps") continue;
      if (c && typeof c === "object" && !Array.isArray(c) && Object.keys(c).length === 0 && k !== "target") continue;
      out[k] = c;
    }
    return out as T;
  }
  return value;
}

// Keys whose maps read better on one line, and lists whose items do.
const FLOW_MAPS = new Set(["target", "listen", "request", "expect", "data_row"]);
const FLOW_ITEMS = new Set(["faults", "simulate"]);

export function toYaml(s: Scenario | ServerConfig): string {
  const doc = new YAML.Document(clean(s));
  YAML.visit(doc, {
    Pair(_, pair) {
      const key = isScalar(pair.key) ? String(pair.key.value) : "";
      if (FLOW_MAPS.has(key) && isMap(pair.value)) pair.value.flow = true;
      if (FLOW_ITEMS.has(key) && isSeq(pair.value)) {
        for (const item of pair.value.items) if (isMap(item)) item.flow = true;
      }
      if (key === "data" && isMap(pair.value)) {
        for (const area of pair.value.items) {
          if (!isPair(area) || !isMap(area.value)) continue;
          area.value.flow = true;
          // Addresses are numbers, not quoted text.
          for (const entry of area.value.items) {
            if (isPair(entry) && isScalar(entry.key) && /^\d+$/.test(String(entry.key.value))) {
              entry.key.value = Number(entry.key.value);
            }
          }
        }
      }
      // A blank line between steps.
      if (key === "steps" && isSeq(pair.value)) {
        pair.value.items.forEach((item, i) => {
          if (i > 0 && isMap(item)) item.spaceBefore = true;
        });
      }
      // Value lists on one line.
      if (isSeq(pair.value) && pair.value.items.every((i) => isScalar(i))) pair.value.flow = true;
    },
  });
  return doc.toString({ lineWidth: 0, flowCollectionPadding: true });
}

export const NEW_SERVER: ServerConfig = {
  protocol: "modbus-tcp",
  listen: { type: "tcp", host: "0.0.0.0", port: 1502 },
  unit: 1,
  data: { holding_registers: { "0": [1, 2, 3, 4, 5] } },
  faults: [{ action: "delay", function: "read_holding_registers", delay_ms: 200, probability: 0.1 }],
  simulate: [{ action: "increment", area: "holding_registers", address: 10, every_ms: 1000 }],
};

// A server file has what the built-in server needs and nothing of a scenario.
export function isServerFile(v: object): boolean {
  const o = v as Record<string, unknown>;
  return o.steps === undefined && o.target === undefined && (o.listen !== undefined || o.faults !== undefined || o.data !== undefined || o.simulate !== undefined || o.persist !== undefined);
}

export class YamlError extends Error {}

export function fromYaml(text: string): Scenario {
  const doc = YAML.parseDocument(text, { uniqueKeys: false });
  if (doc.errors.length) throw new YamlError(doc.errors[0].message);
  const value = doc.toJS() as unknown;
  if (value === null || value === undefined) return { steps: [] };
  if (typeof value !== "object" || Array.isArray(value)) throw new YamlError("not a map");
  const s = value as Scenario;
  if (s.steps !== undefined && !Array.isArray(s.steps)) throw new YamlError("steps must be a list");
  return s;
}

export function hasComments(text: string): boolean {
  return /(^|\s)#/.test(text);
}

export type StepKind = "request" | "wait" | "reconnect";

export function stepKind(step: Step): StepKind {
  if (step.reconnect) return "reconnect";
  if (!step.request && step.wait_ms !== undefined) return "wait";
  return "request";
}

export function isWrite(fn: Scalar | undefined): boolean {
  return typeof fn === "string" ? fn.startsWith("write_") : [5, 6, 15, 16].includes(Number(fn));
}
