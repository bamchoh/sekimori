// `if:` of a changing value or a link: act only while another value is so.
import { COMPARES, compareOf, withCompare, type Condition } from "../model";
import { useT, type Key } from "../i18n";
import { hasBits, type ProtocolInfo } from "../protocols";
import { AreaInput } from "./DataEditor";
import { NumInput, Select } from "./Fields";

export function ConditionFields(props: { value: Condition | undefined; protocol: ProtocolInfo; onChange: (c: Condition | undefined) => void }) {
  const { t } = useT();
  const { value: c, protocol, onChange } = props;
  const areas = protocol.areas;
  const first = areas.find((a) => a.name === "holding_registers") ?? areas[0];
  const compare = c ? compareOf(c) : "equals";
  return (
    <div className="row condition">
      <label className="field check">
        <input
          type="checkbox"
          checked={c !== undefined}
          onChange={(e) => onChange(e.target.checked ? { area: first?.name === "holding_registers" ? undefined : first?.name, address: 0, equals: 1 } : undefined)}
        />
        <span>{t("if.use")}</span>
      </label>
      {c && (
        <>
          <AreaInput protocol={protocol} value={c.area} fallback="holding_registers" onChange={(v) => onChange({ ...c, area: v })} />
          <NumInput small label={t("form.address")} value={c.address} placeholder="0" onChange={(v) => onChange({ ...c, address: v })} />
          {(c.bit !== undefined || hasBits(protocol, c.area ?? "holding_registers")) && (
            <NumInput small label={t("link.bit")} value={c.bit} onChange={(v) => onChange({ ...c, bit: v })} />
          )}
          <Select
            label={t("link.when")}
            value={compare}
            options={COMPARES.map((k) => ({ value: k, label: `${k} — ${t(`if.${k}` as Key)}` }))}
            onChange={(k) => onChange(withCompare(c, k ?? "equals", c[compare]))}
          />
          <NumInput small label={t("form.value")} value={c[compare]} onChange={(v) => onChange(withCompare(c, compare, v))} />
        </>
      )}
    </div>
  );
}
