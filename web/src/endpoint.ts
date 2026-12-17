// Which channel types a target or listen form offers, and keeping an endpoint valid when the
// protocol changes. The protocol says what it runs over (ProtocolInfo.transports, usual first).
import type { Endpoint } from "./model";

export type EndpointType = NonNullable<Endpoint["type"]>;

// The type a map without `type:` gets (as the program reads it): tcp when allowed, else the first.
export function defaultType(transports: string[]): EndpointType {
  if (transports.includes("tcp") || transports.length === 0) return "tcp";
  return transports[0] as EndpointType;
}

export function endpointTypes(transports: string[], allowBuiltin: boolean): EndpointType[] {
  const list = transports.filter((t): t is EndpointType => t === "tcp" || t === "udp" || t === "serial");
  return allowBuiltin ? ["builtin", ...list] : list;
}

// The endpoint switched to another type, keeping what still fits. A server listens on every
// address (0.0.0.0) by default; a client connects to 127.0.0.1.
export function withType(e: Endpoint, type: EndpointType, listen: boolean, defaultPort = 502): Endpoint {
  if (type === "builtin") return { type };
  if (type === "serial") {
    const wasSerial = e.type === "serial";
    return {
      type,
      port: wasSerial ? e.port : "COM1",
      baud_rate: wasSerial ? e.baud_rate : undefined,
      data_bits: wasSerial ? e.data_bits : undefined,
      parity: wasSerial ? e.parity : undefined,
      stop_bits: wasSerial ? e.stop_bits : undefined,
    };
  }
  const network = e.type === "tcp" || e.type === "udp" || (e.type === undefined && e.host !== undefined);
  return {
    type,
    host: network && e.host !== undefined ? e.host : listen ? "0.0.0.0" : "127.0.0.1",
    port: network && e.port !== undefined ? e.port : defaultPort,
  };
}

// What fitEndpoint needs of a protocol (ProtocolInfo has both).
export interface EndpointProtocol {
  transports: string[];
  default_port: number;
}

// The endpoint after the protocol changed. An endpoint on the old protocol's usual type moves to
// the new one's usual type (Modbus TCP on tcp -> Modbus RTU on serial); one the new protocol cannot
// use moves too; any other keeps its type. A network port left at the old protocol's default port
// becomes the new one's (Modbus 502 -> SLMP 5007); a port set to something else is kept.
export function fitEndpoint(
  e: Endpoint | undefined,
  from: EndpointProtocol,
  to: EndpointProtocol,
  allowBuiltin: boolean,
  listen: boolean,
): Endpoint | undefined {
  const type = e?.type ?? defaultType(from.transports);
  if (type === "builtin" && allowBuiltin) return e;
  const usual = endpointTypes(to.transports, false)[0] ?? "tcp";
  const wasUsual = type === (endpointTypes(from.transports, false)[0] ?? "tcp");
  const keepsType = endpointTypes(to.transports, allowBuiltin).includes(type) && (!wasUsual || type === usual);
  const out = keepsType ? e : withType(e ?? {}, usual, listen, to.default_port);
  const outType = out?.type ?? (out?.host !== undefined ? "tcp" : undefined);
  if (out === undefined || (outType !== "tcp" && outType !== "udp") || from.default_port === to.default_port) return out;
  if (out.port !== undefined && Number(out.port) !== from.default_port && Number(out.port) !== to.default_port) return out;
  return { ...out, port: to.default_port };
}
