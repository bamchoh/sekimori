// What the program says about each protocol (GET /api/protocols), so the forms offer the right
// choices: functions and fault actions for fault rules, areas for data and simulate, the request
// form, and the protocol's own keys. A new protocol in the C++ code shows up here by itself.
import { createContext, useContext } from "react";

export interface AreaInfo {
  name: string;
  type: string; // BOOL, INT, UINT, DINT, REAL, ...
  size: number;
  title?: string; // a name for people, in the language asked for
}

// A protocol key the form shows as a field; labels come in the language asked for.
export type KeyField =
  | { name: string; label: string; kind: "number"; hint: string; min?: number; max?: number }
  | { name: string; label: string; kind: "text"; hint: string }
  | { name: string; label: string; kind: "choice"; choices: { value: string; label: string }[] }
  | { name: string; label: string; kind: "switch"; on: boolean };

export interface ProtocolInfo {
  name: string;
  title: string;
  default_port: number;
  transports: string[]; // what it runs over ("tcp", "udp", "serial"), the usual one first
  address_style: "registers" | "tags";
  functions: string[];
  function_titles?: Record<string, string>; // names for people, in the language asked for
  fault_actions: string[];
  client_keys: string[];
  server_keys: string[];
  client_fields: KeyField[];
  server_fields: KeyField[];
  request_form: string; // "modbus", or "yaml" (a text box)
  areas: AreaInfo[]; // fixed areas of a register protocol; [] for tags (the server file declares them)
}

const MODBUS_AREAS: AreaInfo[] = [
  { name: "coils", type: "BOOL", size: 65536 },
  { name: "discrete_inputs", type: "BOOL", size: 65536 },
  { name: "holding_registers", type: "UINT", size: 65536 },
  { name: "input_registers", type: "UINT", size: 65536 },
];

const modbus = (name: string, title: string, transports: string[]): ProtocolInfo => ({
  name,
  title,
  default_port: 502,
  transports,
  address_style: "registers",
  functions: [
    "read_coils",
    "read_discrete_inputs",
    "read_holding_registers",
    "read_input_registers",
    "write_single_coil",
    "write_single_register",
    "write_multiple_coils",
    "write_multiple_registers",
  ],
  fault_actions: [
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
  ],
  client_keys: ["unit"],
  server_keys: ["unit"],
  client_fields: [{ name: "unit", label: "Unit id", kind: "number", hint: "1", min: 0, max: 255 }],
  server_fields: [{ name: "unit", label: "Unit id", kind: "number", hint: "any", min: 0, max: 255 }],
  request_form: "modbus",
  areas: MODBUS_AREAS,
});

// Used until the program answers (and in tests).
export const KNOWN_PROTOCOLS: ProtocolInfo[] = [
  modbus("modbus-tcp", "Modbus TCP", ["tcp", "udp"]),
  modbus("modbus-rtu", "Modbus RTU", ["serial", "tcp", "udp"]),
  modbus("modbus-ascii", "Modbus ASCII", ["serial", "tcp", "udp"]),
];

export const ProtocolsContext = createContext<ProtocolInfo[]>(KNOWN_PROTOCOLS);

export function useProtocols(): ProtocolInfo[] {
  return useContext(ProtocolsContext);
}

// The protocol by name; the first one (the default) when the name is missing or unknown.
export function findProtocol(list: ProtocolInfo[], name: string | undefined): ProtocolInfo {
  return list.find((p) => p.name === name) ?? list[0] ?? KNOWN_PROTOCOLS[0];
}

export function useProtocol(name: string | undefined): ProtocolInfo {
  return findProtocol(useProtocols(), name);
}

export const isBitType = (type: string | undefined) => type === "BOOL";

// What a choice shows: the YAML name, then the name for people (like the simulate actions).
function withName(name: string, title?: string): string {
  return title && title !== name ? `${name} — ${title}` : name;
}

export function areaLabel(area: AreaInfo): string {
  return withName(area.name, area.title);
}

export function functionLabel(protocol: ProtocolInfo, fn: string): string {
  return withName(fn, protocol.function_titles?.[fn]);
}

// Whether an area holds words, so one bit of it can be picked. A tag's type is not known here: yes.
export function hasBits(protocol: ProtocolInfo, area: string): boolean {
  const type = protocol.areas.find((a) => a.name === area)?.type;
  return type === undefined || !(isBitType(type) || type === "REAL" || type === "LREAL");
}
