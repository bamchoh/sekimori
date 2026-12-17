import type { Endpoint } from "../model";
import { useT } from "../i18n";
import { NumInput, Select, TextInput } from "./Fields";
import { defaultType, endpointTypes, withType, type EndpointType } from "../endpoint";

// A target (allowBuiltin) or a listen endpoint. Only the types the protocol runs over are
// offered (transports, from the protocol), and the fields follow the type.
export function EndpointEditor(props: {
  value: Endpoint | undefined;
  onChange: (e: Endpoint) => void;
  allowBuiltin: boolean;
  transports: string[];
  defaultPort?: number; // the protocol's port, used when tcp / udp is chosen and shown as the hint
}) {
  const { t } = useT();
  const e = props.value ?? {};
  const type = e.type ?? defaultType(props.transports);
  const listen = !props.allowBuiltin;
  const types = endpointTypes(props.transports, props.allowBuiltin).map((v) => ({ value: v, label: t(`form.type.${v}`) }));
  const setType = (v: EndpointType) => props.onChange(withType(e, v, listen, props.defaultPort));
  return (
    <div className="row">
      <Select label={t("form.type")} value={type} options={types} onChange={(v) => setType((v ?? types[0]?.value ?? "tcp") as EndpointType)} />
      {(type === "tcp" || type === "udp") && (
        <>
          <TextInput label={t("form.host")} value={e.host} placeholder={listen ? "0.0.0.0" : "127.0.0.1"} onChange={(v) => props.onChange({ ...e, host: v })} />
          <NumInput label={t("form.port")} value={e.port} placeholder={String(props.defaultPort ?? 502)} onChange={(v) => props.onChange({ ...e, port: v })} />
        </>
      )}
      {type === "serial" && (
        <>
          <TextInput
            label={t("form.serialPort")}
            value={e.port === undefined ? undefined : String(e.port)}
            placeholder="COM3"
            onChange={(v) => props.onChange({ ...e, port: v })}
          />
          <NumInput label={t("form.baud")} value={e.baud_rate} placeholder="9600" onChange={(v) => props.onChange({ ...e, baud_rate: v })} />
          <Select
            label={t("form.dataBits")}
            value={e.data_bits === undefined ? undefined : String(e.data_bits)}
            options={[
              { value: "8", label: "8" },
              { value: "7", label: "7" },
            ]}
            fallback="8"
            onChange={(v) => props.onChange({ ...e, data_bits: v === undefined ? undefined : Number(v) })}
          />
          <Select
            label={t("form.parity")}
            value={e.parity}
            options={[
              { value: "none", label: "none" },
              { value: "even", label: "even" },
              { value: "odd", label: "odd" },
            ]}
            fallback="none"
            onChange={(v) => props.onChange({ ...e, parity: v })}
          />
          <Select
            label={t("form.stopBits")}
            value={e.stop_bits === undefined ? undefined : String(e.stop_bits)}
            options={[
              { value: "1", label: "1" },
              { value: "2", label: "2" },
            ]}
            fallback="1"
            onChange={(v) => props.onChange({ ...e, stop_bits: v === undefined ? undefined : Number(v) })}
          />
        </>
      )}
    </div>
  );
}
