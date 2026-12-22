// Editing the rules that change the built-in server's values by themselves.
import { SIM_ACTIONS, type SimRule } from "../model";
import { useT, type Key } from "../i18n";
import { isBitType, type ProtocolInfo } from "../protocols";
import { ConditionFields } from "./ConditionFields";
import { AreaInput } from "./DataEditor";
import { CardHead, ListInput, NumInput, RemoveButton, Select } from "./Fields";

export function SimulateList({
  rules,
  protocol,
  onChange,
}: {
  rules: SimRule[] | undefined;
  protocol: ProtocolInfo;
  onChange: (r: SimRule[] | undefined) => void;
}) {
  const { t } = useT();
  const firstArea = protocol.areas.find((a) => a.name === "holding_registers")?.name ?? protocol.areas[0]?.name;
  const list = rules ?? [];
  const set = (i: number, r: SimRule) => onChange(list.map((x, k) => (k === i ? r : x)));
  const remove = (i: number) => {
    const next = list.filter((_, k) => k !== i);
    onChange(next.length ? next : undefined);
  };
  return (
    <div className="fault-list">
      {list.map((r, i) => (
          <div className="fault sim" key={i}>
            <CardHead title={t("sim.card", String(i + 1))}>
              <RemoveButton label={t("form.remove")} title={t("sim.remove", String(i + 1))} onClick={() => remove(i)} />
            </CardHead>
            <Select
              label={t("sim.action")}
              value={r.action}
              options={SIM_ACTIONS.map((a) => ({ value: a, label: `${a} — ${t(`sim.${a}` as Key)}` }))}
              onChange={(a) => set(i, { ...r, action: a ?? "increment", values: a === "sequence" ? (r.values ?? [0, 1]) : undefined })}
            />
            <AreaInput protocol={protocol} value={r.area} fallback="holding_registers" onChange={(v) => set(i, { ...r, area: v })} />
            <NumInput small label={t("form.address")} value={r.address} onChange={(v) => set(i, { ...r, address: v })} />
            <NumInput small label={t("sim.count")} value={r.count} placeholder="1" onChange={(v) => set(i, { ...r, count: v })} />
            <NumInput label={t("sim.every")} value={r.every_ms} placeholder="1000" onChange={(v) => set(i, { ...r, every_ms: v })} />
            <ChangeFields rule={r} protocol={protocol} onChange={(x) => set(i, { ...r, ...x })} />
            <ConditionFields value={r.if} protocol={protocol} onChange={(c) => set(i, { ...r, if: c })} />
          </div>
      ))}
      <button
        type="button"
        className="add"
        onClick={() => onChange([...list, { action: "increment", area: firstArea === "holding_registers" ? undefined : firstArea, address: 0, every_ms: 1000 }])}
      >
        + {t("sim.add")}
      </button>
    </div>
  );
}

// How the value moves: step, min, max, wrap, values (the ones the action takes). Links use it too.
export function ChangeFields({ rule: r, protocol, onChange }: { rule: SimRule; protocol: ProtocolInfo; onChange: (patch: Partial<SimRule>) => void }) {
  const { t } = useT();
  const counting = r.action === "increment" || r.action === "decrement";
  if (r.action === "sequence") return <ListInput label={t("sim.values")} value={r.values} onChange={(v) => onChange({ values: v })} />;
  return (
    <>
      {counting && <NumInput small label={t("sim.step")} value={r.step} placeholder="1" onChange={(v) => onChange({ step: v })} />}
      <NumInput small label={t("sim.min")} value={r.min} placeholder="0" onChange={(v) => onChange({ min: v })} />
      <NumInput small label={t("sim.max")} value={r.max} placeholder={maxPlaceholder(protocol, r.area ?? "holding_registers")} onChange={(v) => onChange({ max: v })} />
      {counting && (
        <label className="field check">
          <input type="checkbox" checked={r.wrap !== false} onChange={(e) => onChange({ wrap: e.target.checked ? undefined : false })} />
          <span>{t("sim.wrap")}</span>
        </label>
      )}
    </>
  );
}

// The default max the program uses (see simulate.hpp), for the placeholder.
function maxPlaceholder(protocol: ProtocolInfo, area: string): string {
  const type = protocol.areas.find((a) => a.name === area)?.type;
  if (type === undefined) return "";
  if (isBitType(type)) return "1";
  const max: Record<string, string> = {
    SINT: "127",
    INT: "32767",
    DINT: "2147483647",
    USINT: "255",
    UINT: "65535",
    UDINT: "4294967295",
    REAL: "100",
    LREAL: "100",
  };
  return max[type] ?? "";
}
