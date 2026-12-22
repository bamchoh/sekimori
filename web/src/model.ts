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
  area?: string;
  address?: Scalar; // 100 or "100..110"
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

// An area of the server's values: a Modbus area, or a tag the server file declares.
export type Area = string;

// `if:` of a changing value or a link: one of equals / not / below / above.
export interface Condition {
  area?: Area;
  address?: Scalar;
  bit?: Scalar;
  equals?: Scalar;
  not?: Scalar;
  below?: Scalar;
  above?: Scalar;
}

export const COMPARES = ["equals", "not", "below", "above"] as const;
export type Compare = (typeof COMPARES)[number];

export function compareOf(c: Condition): Compare {
  return COMPARES.find((k) => c[k] !== undefined) ?? "equals";
}

// The condition with this comparison only. An empty value stays 0, so the comparison is kept.
export function withCompare(c: Condition, compare: Compare, value: Scalar | undefined): Condition {
  return { ...c, equals: undefined, not: undefined, below: undefined, above: undefined, [compare]: value ?? 0 };
}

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
  if?: Condition;
}

// A value that follows another one: when the source changes, the action runs on area/address.
export interface LinkRule extends Omit<SimRule, "every_ms"> {
  when?: string;
  from?: Area;
  from_address?: Scalar;
  from_bit?: Scalar;
  from_value?: Scalar;
  for_ms?: Scalar;
  function?: Scalar;
  bit?: Scalar;
  value?: Scalar;
  delay_ms?: Scalar;
}

// What starts a link, and the keys each takes besides from and from_address.
export const LINK_WHENS = {
  change: ["from_bit"],
  on: ["from_bit", "for_ms"],
  off: ["from_bit", "for_ms"],
  equals: ["from_value", "for_ms"],
  not: ["from_value", "for_ms"],
  above: ["from_value", "for_ms"],
  below: ["from_value", "for_ms"],
  increase: [],
  decrease: [],
  write: [],
  unchanged: ["from_bit", "for_ms"],
  request: ["function"],
  connect: [],
  disconnect: [],
  start: [],
} as const satisfies Record<string, readonly (keyof LinkRule)[]>;
export type LinkWhen = keyof typeof LINK_WHENS;

export function linkTakes(when: string, key: keyof LinkRule): boolean {
  return ((LINK_WHENS as Record<string, readonly string[]>)[when] ?? []).includes(key);
}

// These start without a value that changes, so there is no from.
export function hasSource(when: string): boolean {
  return when !== "connect" && when !== "disconnect" && when !== "start";
}
export const LINK_ACTIONS = ["set", "copy", "increment", "decrement", "toggle", "random", "sequence"] as const;
// The actions that can change one bit of a word.
export const LINK_BIT_ACTIONS: readonly string[] = ["set", "copy", "toggle"];

// Changes a link's action, dropping the keys the new one does not take.
export function withLinkAction(r: LinkRule, action: string): LinkRule {
  const counting = action === "increment" || action === "decrement";
  const ranged = counting || action === "toggle" || action === "random";
  return {
    ...r,
    action,
    value: action === "set" ? (r.value ?? 1) : undefined,
    values: action === "sequence" ? (r.values ?? [0, 1]) : undefined,
    bit: LINK_BIT_ACTIONS.includes(action) ? r.bit : undefined,
    step: counting ? r.step : undefined,
    wrap: counting ? r.wrap : undefined,
    min: ranged ? r.min : undefined,
    max: ranged ? r.max : undefined,
  };
}

// Changes what starts a link, dropping the keys the new trigger does not take.
export function withLinkWhen(r: LinkRule, when: string): LinkRule {
  const keep = <K extends keyof LinkRule>(key: K, first?: LinkRule[K]) => (linkTakes(when, key) ? (r[key] ?? first) : undefined);
  const source = hasSource(when);
  const next: LinkRule = {
    ...r,
    when,
    from: source ? r.from : undefined,
    from_address: source ? r.from_address : undefined,
    from_bit: keep("from_bit"),
    from_value: keep("from_value", 1),
    for_ms: keep("for_ms", when === "unchanged" ? 1000 : undefined),
    function: keep("function"),
  };
  // Nothing to copy without a source.
  return !source && r.action === "copy" ? withLinkAction(next, "set") : next;
}

export const SIM_ACTIONS = ["increment", "decrement", "toggle", "random", "sequence"] as const;

export interface ServerConfig {
  protocol?: string;
  listen?: Endpoint;
  unit?: Scalar;
  data?: Record<Area, Record<string, Scalar | Scalar[]> | Scalar | Scalar[]>;
  [key: string]: unknown; // the protocol's own keys (Modbus: unit; tag protocols: tags)
  faults?: Fault[];
  simulate?: SimRule[];
  links?: LinkRule[];
}

export interface Scenario {
  [key: string]: unknown; // the protocol's own keys
  name?: string;
  description?: string;
  protocol?: string;
  target?: Endpoint;
  unit?: Scalar;
  timeout_ms?: Scalar;
  server?: ServerConfig;
  steps?: Step[];
}

// The choices of functions, fault actions and areas come from the protocol (protocols.ts).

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

// A step added with "Add step": no name, a plain read when the form knows the protocol's
// requests (Modbus), and any good answer.
export function newStep(modbusForm: boolean): Step {
  return { request: modbusForm ? structuredClone(NEW_SCENARIO.steps![0].request) : {}, expect: { status: "ok" } };
}

// Whether two fault lists do the same (the server echoes them back; numbers may come as text).
export function sameFaults(a: Fault[] | undefined, b: Fault[] | undefined): boolean {
  const norm = (list: Fault[] | undefined) =>
    JSON.stringify(
      clean(list ?? []).map((f) =>
        Object.fromEntries(
          Object.entries(f)
            .map(([k, v]) => [k, String(v)])
            .sort(([x], [y]) => (x < y ? -1 : 1)),
        ),
      ),
    );
  return norm(a) === norm(b);
}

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
const FLOW_ITEMS = new Set(["faults", "simulate", "links"]);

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

// A plain Modbus TCP server that other machines can reach; values, faults and simulate are
// added in the form when wanted.
export const NEW_SERVER: ServerConfig = {
  protocol: "modbus-tcp",
  listen: { type: "tcp", host: "0.0.0.0", port: 502 },
};

// A server file has what the built-in server needs and nothing of a scenario.
export function isServerFile(v: object): boolean {
  const o = v as Record<string, unknown>;
  return o.steps === undefined && o.target === undefined && (o.listen !== undefined || o.faults !== undefined || o.data !== undefined || o.simulate !== undefined || o.links !== undefined);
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
