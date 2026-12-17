// A protocol's own number keys (Modbus: unit; FINS: node, source_node; SLMP: network, pc), as fields.
// Keys that are not numbers (a tag protocol's tags) are written in the YAML.
import { useT, type Key } from "../i18n";
import type { Scalar } from "../model";
import { NumInput, Select } from "./Fields";

const NUMBER_KEYS: Record<string, { label: Key; placeholder: string }> = {
  unit: { label: "form.unit", placeholder: "1" },
  node: { label: "form.node", placeholder: "0" },
  source_node: { label: "form.sourceNode", placeholder: "0" },
  network: { label: "form.network", placeholder: "0" },
  pc: { label: "form.pc", placeholder: "255" },
};

// Keys with a few fixed values (SLMP: frame), the first is the default.
const CHOICE_KEYS: Record<string, { label: Key; values: string[] }> = {
  frame: { label: "form.frame", values: ["3e", "4e"] },
};

export const isNumberKey = (key: string) => key in NUMBER_KEYS || key in CHOICE_KEYS;

// server: the server's keys ("any" when empty), otherwise a client's.
export function NumberKeys(props: {
  keys: string[];
  values: Record<string, unknown>;
  server?: boolean;
  onChange: (key: string, value: Scalar | undefined) => void;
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
    </>
  );
}
