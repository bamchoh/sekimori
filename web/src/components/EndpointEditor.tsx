import type { Endpoint } from "../model";
import { useT } from "../i18n";
import { NumInput, Select, TextInput } from "./Fields";

export function EndpointEditor(props: {
  value: Endpoint | undefined;
  onChange: (e: Endpoint) => void;
  allowBuiltin: boolean;
}) {
  const { t } = useT();
  const e = props.value ?? {};
  const type = e.type ?? "tcp";
  const types = (props.allowBuiltin ? (["builtin", "tcp", "udp", "serial"] as const) : (["tcp", "udp", "serial"] as const)).map(
    (v) => ({ value: v, label: t(`form.type.${v}`) }),
  );
  const setType = (v: Endpoint["type"]) => {
    if (v === "builtin") props.onChange({ type: v });
    else if (v === "serial") props.onChange({ type: v, port: e.type === "serial" ? e.port : "COM1", baud_rate: e.baud_rate });
    else props.onChange({ type: v, host: e.host ?? "127.0.0.1", port: e.type === "serial" ? 502 : (e.port ?? 502) });
  };
  return (
    <div className="row">
      <Select label={t("form.type")} value={type} options={types} onChange={(v) => setType(v ?? "tcp")} />
      {(type === "tcp" || type === "udp") && (
        <>
          <TextInput label={t("form.host")} value={e.host} placeholder="127.0.0.1" onChange={(v) => props.onChange({ ...e, host: v })} />
          <NumInput label={t("form.port")} value={e.port} placeholder="502" onChange={(v) => props.onChange({ ...e, port: v })} />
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
