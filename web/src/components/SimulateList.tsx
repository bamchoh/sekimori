// Editing the rules that change the built-in server's values by themselves.
import { AREAS, SIM_ACTIONS, type SimRule } from "../model";
import { useT, type Key } from "../i18n";
import { IconButton, ListInput, NumInput, Select } from "./Fields";

export function SimulateList({ rules, onChange }: { rules: SimRule[] | undefined; onChange: (r: SimRule[] | undefined) => void }) {
  const { t } = useT();
  const list = rules ?? [];
  const set = (i: number, r: SimRule) => onChange(list.map((x, k) => (k === i ? r : x)));
  const remove = (i: number) => {
    const next = list.filter((_, k) => k !== i);
    onChange(next.length ? next : undefined);
  };
  return (
    <div className="fault-list">
      {list.map((r, i) => {
        const counting = r.action === "increment" || r.action === "decrement";
        return (
          <div className="fault sim" key={i}>
            <Select
              label={t("sim.action")}
              value={r.action}
              options={SIM_ACTIONS.map((a) => ({ value: a, label: `${a} — ${t(`sim.${a}` as Key)}` }))}
              onChange={(a) => set(i, { ...r, action: a ?? "increment", values: a === "sequence" ? (r.values ?? [0, 1]) : undefined })}
            />
            <Select
              label={t("form.area")}
              value={r.area}
              options={AREAS.map((a) => ({ value: a, label: a }))}
              fallback="holding_registers"
              onChange={(v) => set(i, { ...r, area: v })}
            />
            <NumInput small label={t("form.address")} value={r.address} onChange={(v) => set(i, { ...r, address: v })} />
            <NumInput small label={t("sim.count")} value={r.count} placeholder="1" onChange={(v) => set(i, { ...r, count: v })} />
            <NumInput label={t("sim.every")} value={r.every_ms} placeholder="1000" onChange={(v) => set(i, { ...r, every_ms: v })} />
            {counting && <NumInput small label={t("sim.step")} value={r.step} placeholder="1" onChange={(v) => set(i, { ...r, step: v })} />}
            {r.action !== "sequence" && (
              <>
                <NumInput small label={t("sim.min")} value={r.min} placeholder="0" onChange={(v) => set(i, { ...r, min: v })} />
                <NumInput small label={t("sim.max")} value={r.max} placeholder={r.area === "coils" || r.area === "discrete_inputs" ? "1" : "65535"} onChange={(v) => set(i, { ...r, max: v })} />
              </>
            )}
            {counting && (
              <label className="field check">
                <input type="checkbox" checked={r.wrap !== false} onChange={(e) => set(i, { ...r, wrap: e.target.checked ? undefined : false })} />
                <span>{t("sim.wrap")}</span>
              </label>
            )}
            {r.action === "sequence" && <ListInput label={t("sim.values")} value={r.values} onChange={(v) => set(i, { ...r, values: v })} />}
            <IconButton title={t("form.remove")} onClick={() => remove(i)}>
              ✕
            </IconButton>
          </div>
        );
      })}
      <button type="button" className="add" onClick={() => onChange([...list, { action: "increment", address: 0, every_ms: 1000 }])}>
        + {t("sim.add")}
      </button>
    </div>
  );
}
