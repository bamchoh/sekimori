// A protocol's own number keys (Modbus: unit; FINS: node, source_node), as fields.
// Keys that are not numbers (a tag protocol's tags) are written in the YAML.
import { useT, type Key } from "../i18n";
import type { Scalar } from "../model";
import { NumInput } from "./Fields";

const NUMBER_KEYS: Record<string, { label: Key; placeholder: string }> = {
  unit: { label: "form.unit", placeholder: "1" },
  node: { label: "form.node", placeholder: "0" },
  source_node: { label: "form.sourceNode", placeholder: "0" },
};

export const isNumberKey = (key: string) => key in NUMBER_KEYS;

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
      {props.keys.filter(isNumberKey).map((k) => (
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
