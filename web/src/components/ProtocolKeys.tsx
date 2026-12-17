// A protocol's own keys as fields: numbers (Modbus: unit; FINS: node, source_node; SLMP: network, pc;
// EtherNet/IP: slot; MC serial: station; ADS: ams_port, source_port; BACnet/IP: device_instance), choices (SLMP: frame, code; MC serial: mc_frame, format, sum_check; DF1: check; LS XGT: cpu, bit_index; DirectNET: mode; S-Bus: framing) and switches (EtherNet/IP: connected). A tag protocol's
// tags have their own editor (TagsEditor); other keys are written in the YAML.
import { useT, type Key } from "../i18n";
import type { Scalar } from "../model";
import { NumInput, Select } from "./Fields";

const NUMBER_KEYS: Record<string, { label: Key; placeholder: string }> = {
  unit: { label: "form.unit", placeholder: "1" },
  node: { label: "form.node", placeholder: "0" },
  source_node: { label: "form.sourceNode", placeholder: "0" },
  network: { label: "form.network", placeholder: "0" },
  pc: { label: "form.pc", placeholder: "255" },
  slot: { label: "form.slot", placeholder: "-" },
  station: { label: "form.station", placeholder: "0" },
  // ADS
  ams_port: { label: "form.amsPort", placeholder: "851" },
  source_port: { label: "form.sourcePort", placeholder: "32905" },
  // BACnet/IP (server)
  device_instance: { label: "form.deviceInstance", placeholder: "1234" },
};

// Keys with a few fixed values (SLMP: frame), the first is the default.
const CHOICE_KEYS: Record<string, { label: Key; values: string[] }> = {
  frame: { label: "form.frame", values: ["3e", "4e"] },
  code: { label: "form.code", values: ["binary", "ascii"] },
  // MC protocol (serial)
  mc_frame: { label: "form.mcFrame", values: ["4c", "3c", "2c", "1c"] },
  format: { label: "form.format", values: ["4", "5"] },
  sum_check: { label: "form.sumCheck", values: ["on", "off"] },
  // DF1
  check: { label: "form.check", values: ["crc", "bcc"] },
  // LS ELECTRIC XGT
  cpu: { label: "form.cpu", values: ["xgk", "xgi", "xgr"] },
  bit_index: { label: "form.bitIndex", values: ["decimal", "hex"] },
  // KOYO DirectNET
  mode: { label: "form.dnetMode", values: ["hex", "ascii"] },
  // SAIA S-Bus (client)
  framing: { label: "form.framing", values: ["ether", "serial"] },
};

// Keys that are true or false (EtherNet/IP: connected), false when left out.
const BOOL_KEYS: Record<string, { label: Key }> = {
  connected: { label: "form.connected" },
};

// Keys with a field here or an editor of their own (tags).
export const isNumberKey = (key: string) => key in NUMBER_KEYS || key in CHOICE_KEYS || key in BOOL_KEYS || key === "tags";

// server: the server's keys ("any" when empty), otherwise a client's.
export function NumberKeys(props: {
  keys: string[];
  values: Record<string, unknown>;
  server?: boolean;
  onChange: (key: string, value: Scalar | boolean | undefined) => void;
}) {
  const { t } = useT();
  return (
    <>
      {props.keys
        .filter((k) => k in CHOICE_KEYS)
        .map((k) => (
          <Select
            key={k}
            label={t(CHOICE_KEYS[k].label)}
            value={props.values[k] as string | undefined}
            options={CHOICE_KEYS[k].values.map((v) => ({ value: v, label: v.toUpperCase() }))}
            fallback={CHOICE_KEYS[k].values[0]}
            onChange={(v) => props.onChange(k, v)}
          />
        ))}
      {props.keys.filter((k) => k in NUMBER_KEYS).map((k) => (
        <NumInput
          key={k}
          small
          label={t(NUMBER_KEYS[k].label)}
          value={props.values[k] as Scalar | undefined}
          placeholder={props.server ? t("form.anyUnit") : NUMBER_KEYS[k].placeholder}
          onChange={(v) => props.onChange(k, v)}
        />
      ))}
      {props.keys.filter((k) => k in BOOL_KEYS).map((k) => (
        <label className="field check" key={k}>
          <input type="checkbox" checked={props.values[k] === true} onChange={(e) => props.onChange(k, e.target.checked ? true : undefined)} />
          <span>{t(BOOL_KEYS[k].label)}</span>
        </label>
      ))}
    </>
  );
}
