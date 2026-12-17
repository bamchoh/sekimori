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
export function withType(e: Endpoint, type: EndpointType, listen: boolean): Endpoint {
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
    port: network && e.port !== undefined ? e.port : 502,
  };
}

// The endpoint after the protocol changed from one running over `from` to one running over `to`.
// An endpoint on the old protocol's usual type moves to the new one's usual type (Modbus TCP on tcp
// -> Modbus RTU on serial); one the new protocol cannot use moves too; any other stays as it is.
export function fitEndpoint(
  e: Endpoint | undefined,
  from: string[],
  to: string[],
  allowBuiltin: boolean,
  listen: boolean,
): Endpoint | undefined {
  const type = e?.type ?? defaultType(from);
  if (type === "builtin" && allowBuiltin) return e;
  const usual = endpointTypes(to, false)[0] ?? "tcp";
  const wasUsual = type === (endpointTypes(from, false)[0] ?? "tcp");
  if (endpointTypes(to, allowBuiltin).includes(type) && (!wasUsual || type === usual)) return e;
  return withType(e ?? {}, usual, listen);
}
