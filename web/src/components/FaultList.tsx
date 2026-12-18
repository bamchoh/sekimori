// Editing a list of fault rules.
import { FAULT_PARAMS, type Fault } from "../model";
import { hasKey, useT, type Key } from "../i18n";
import { areaLabel, functionLabel, type ProtocolInfo } from "../protocols";
import { CardHead, NumInput, RemoveButton, Select, TextInput } from "./Fields";

const PARAM_LABEL: Partial<Record<keyof Fault, Key>> = {
  exception_code: "fault.exceptionCode",
  offset: "fault.offset",
  xor: "fault.xor",
  length: "fault.length",
  data: "fault.data",
  split_at: "fault.splitAt",
  split_delay_ms: "fault.splitDelay",
};

// The actions and functions offered are the protocol's.
export function FaultList({
  faults,
  protocol,
  onChange,
}: {
  faults: Fault[] | undefined;
  protocol: ProtocolInfo;
  onChange: (f: Fault[] | undefined) => void;
}) {
  const { t } = useT();
  const list = faults ?? [];
  const set = (i: number, f: Fault) => onChange(list.map((x, k) => (k === i ? f : x)));
  const remove = (i: number) => {
    const next = list.filter((_, k) => k !== i);
    onChange(next.length ? next : undefined);
  };
  return (
    <div className="fault-list">
      {list.map((f, i) => (
        <div className="fault" key={i}>
          <CardHead title={t("fault.card", String(i + 1))}>
            <RemoveButton label={t("form.remove")} title={t("fault.remove", String(i + 1))} onClick={() => remove(i)} />
          </CardHead>
          <Select
            label={t("fault.action")}
            value={f.action}
            options={protocol.fault_actions.map((a) => {
              const key = `fault.${a}.title`;
              return { value: a, label: hasKey(key) ? t(key) : a };
            })}
            onChange={(a) => set(i, { ...f, action: a ?? "delay" })}
          />
          <Select
            label={t("fault.function")}
            value={f.function === undefined ? undefined : String(f.function)}
            options={protocol.functions.map((fn) => ({ value: fn, label: functionLabel(protocol, fn) }))}
            empty={t("form.any")}
            onChange={(v) => set(i, { ...f, function: v })}
          />
          <NumInput small label={t("fault.unit")} value={f.unit} onChange={(v) => set(i, { ...f, unit: v })} />
          {protocol.areas.length > 0 ? (
            <Select
              label={t("fault.area")}
              value={f.area}
              options={protocol.areas.map((a) => ({ value: a.name, label: areaLabel(a) }))}
              empty={t("form.any")}
              onChange={(v) => set(i, { ...f, area: v })}
            />
          ) : (
            <TextInput mono label={t("fault.tag")} value={f.area} placeholder={t("form.any")} onChange={(v) => set(i, { ...f, area: v })} />
          )}
          <TextInput
            mono
            label={t("fault.address")}
            value={f.address === undefined ? undefined : String(f.address)}
            placeholder={t("fault.addressPlaceholder")}
            onChange={(v) => set(i, { ...f, address: v !== undefined && /^\d+$/.test(v) ? Number(v) : v })}
          />
          <NumInput small label={t("fault.delay")} value={f.delay_ms} onChange={(v) => set(i, { ...f, delay_ms: v })} />
          <NumInput small label={t("fault.skip")} value={f.skip} onChange={(v) => set(i, { ...f, skip: v })} />
          <NumInput small label={t("fault.count")} value={f.count} onChange={(v) => set(i, { ...f, count: v })} />
          <NumInput small label={t("fault.probability")} value={f.probability} onChange={(v) => set(i, { ...f, probability: v })} />
          {(FAULT_PARAMS[f.action] ?? []).map((p) =>
            p === "data" ? (
              <TextInput key={p} mono label={t(PARAM_LABEL[p]!)} value={f.data} onChange={(v) => set(i, { ...f, data: v })} />
            ) : (
              <NumInput
                key={p}
                small
                label={t(PARAM_LABEL[p]!)}
                value={f[p] as string | number | undefined}
                onChange={(v) => set(i, { ...f, [p]: v })}
              />
            ),
          )}
        </div>
      ))}
      <button type="button" className="add" onClick={() => onChange([...list, { action: "no_response" }])}>
        + {t("form.addFault")}
      </button>
    </div>
  );
}
