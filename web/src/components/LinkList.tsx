// Editing the links: values of the built-in server that follow another value (a coil turns on,
// a register changes).
import { LINK_ACTIONS, LINK_BIT_ACTIONS, LINK_WHENS, hasSource, linkTakes, withLinkAction, withLinkWhen, type LinkRule, type LinkWhen } from "../model";
import { useT, type Key } from "../i18n";
import { functionLabel, hasBits, isBitType, type ProtocolInfo } from "../protocols";
import { ConditionFields } from "./ConditionFields";
import { AreaInput } from "./DataEditor";
import { CardHead, NumInput, RemoveButton, Select } from "./Fields";
import { ChangeFields } from "./SimulateList";

export function LinkList({
  rules,
  protocol,
  onChange,
}: {
  rules: LinkRule[] | undefined;
  protocol: ProtocolInfo;
  onChange: (r: LinkRule[] | undefined) => void;
}) {
  const { t } = useT();
  const fallback = newLink(protocol).from ?? "coils";
  const list = rules ?? [];
  const set = (i: number, r: LinkRule) => onChange(list.map((x, k) => (k === i ? r : x)));
  const remove = (i: number) => {
    const next = list.filter((_, k) => k !== i);
    onChange(next.length ? next : undefined);
  };
  return (
    <div className="fault-list">
      <p className="note small">{t("link.note")}</p>
      {list.map((r, i) => {
        const when = r.when ?? "change";
        const source = hasSource(when);
        // Every request: `from` is left out, which only the YAML does.
        const anyRequest = when === "request" && r.from === undefined;
        const moves = r.action !== "set" && r.action !== "copy";
        const showFromBit = r.from_bit !== undefined || (linkTakes(when, "from_bit") && hasBits(protocol, r.from ?? "coils"));
        const showBit = r.bit !== undefined || (LINK_BIT_ACTIONS.includes(r.action) && hasBits(protocol, r.area ?? "holding_registers"));
        return (
          <div className="fault link" key={i}>
            <CardHead title={t("link.card", String(i + 1))}>
              <RemoveButton label={t("form.remove")} title={t("link.remove", String(i + 1))} onClick={() => remove(i)} />
            </CardHead>
            <div className="row">
              <span className="link-side">{t("link.from")}</span>
              <Select
                label={t("link.when")}
                value={when}
                options={(Object.keys(LINK_WHENS) as LinkWhen[]).map((w) => ({ value: w as string, label: `${w} — ${t(`link.when.${w}` as Key)}` }))}
                onChange={(w) => {
                  const next = withLinkWhen(r, w ?? "change");
                  set(i, w === "request" ? { ...next, from: next.from ?? fallback, from_address: next.from_address ?? 0 } : next);
                }}
              />
              {when === "request" && (
                <>
                  <Select
                    label={t("fault.function")}
                    value={r.function === undefined ? undefined : String(r.function)}
                    options={protocol.functions.map((fn) => ({ value: fn, label: functionLabel(protocol, fn) }))}
                    empty={t("form.any")}
                    onChange={(v) => set(i, { ...r, function: v })}
                  />
                  <label className="field check">
                    <input
                      type="checkbox"
                      checked={!anyRequest}
                      disabled={r.action === "copy"}
                      onChange={(e) => set(i, { ...r, from: e.target.checked ? fallback : undefined, from_address: e.target.checked ? 0 : undefined })}
                    />
                    <span>{t("link.oneAddress")}</span>
                  </label>
                </>
              )}
              {source && !anyRequest && (
                <>
                  <AreaInput protocol={protocol} value={r.from} fallback="coils" onChange={(v) => set(i, { ...r, from: v })} />
                  <NumInput small label={t("form.address")} value={r.from_address} placeholder="0" onChange={(v) => set(i, { ...r, from_address: v })} />
                </>
              )}
              {showFromBit && <NumInput small label={t("link.bit")} value={r.from_bit} onChange={(v) => set(i, { ...r, from_bit: v })} />}
              {linkTakes(when, "from_value") && (
                <NumInput small label={t("form.value")} value={r.from_value} onChange={(v) => set(i, { ...r, from_value: v ?? 0 })} />
              )}
              {linkTakes(when, "for_ms") && (
                <NumInput small label={t("link.for")} value={r.for_ms} placeholder="0" onChange={(v) => set(i, { ...r, for_ms: v })} />
              )}
            </div>
            <div className="row">
              <span className="link-side">{t("link.to")}</span>
              <AreaInput protocol={protocol} value={r.area} fallback="holding_registers" onChange={(v) => set(i, { ...r, area: v })} />
              <NumInput small label={t("form.address")} value={r.address} placeholder="0" onChange={(v) => set(i, { ...r, address: v })} />
              {showBit && <NumInput small label={t("link.bit")} value={r.bit} onChange={(v) => set(i, { ...r, bit: v })} />}
              <Select
                label={t("sim.action")}
                value={r.action}
                options={LINK_ACTIONS.filter((a) => a !== "copy" || r.action === "copy" || (source && !anyRequest)).map((a) => ({ value: a, label: `${a} — ${t((a === "set" || a === "copy" ? `link.${a}` : `sim.${a}`) as Key)}` }))}
                onChange={(a) => set(i, withLinkAction(r, a ?? "set"))}
              />
              {r.action === "set" && <NumInput small label={t("form.value")} value={r.value} onChange={(v) => set(i, { ...r, value: v })} />}
              {moves && r.bit === undefined && <ChangeFields rule={r} protocol={protocol} onChange={(x) => set(i, { ...r, ...x })} />}
              <NumInput small label={t("sim.count")} value={r.count} placeholder="1" onChange={(v) => set(i, { ...r, count: v })} />
              <NumInput small label={t("link.delay")} value={r.delay_ms} placeholder="0" onChange={(v) => set(i, { ...r, delay_ms: v })} />
            </div>
            <ConditionFields value={r.if} protocol={protocol} onChange={(c) => set(i, { ...r, if: c })} />
          </div>
        );
      })}
      <button type="button" className="add" onClick={() => onChange([...list, newLink(protocol)])}>
        + {t("link.add")}
      </button>
    </div>
  );
}

// A bit turns on, a word becomes 1. Modbus needs no area names: they are the program's defaults.
function newLink(protocol: ProtocolInfo): LinkRule {
  const areas = protocol.areas;
  const bit = areas.find((a) => isBitType(a.type)) ?? areas[0];
  const word = areas.find((a) => a.name === "holding_registers") ?? areas.find((a) => !isBitType(a.type)) ?? areas[0];
  return {
    when: "on",
    from: bit?.name === "coils" ? undefined : bit?.name,
    from_address: 0,
    action: "set",
    area: word?.name === "holding_registers" ? undefined : word?.name,
    address: 0,
    value: 1,
  };
}
