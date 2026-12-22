// Editing the links: values of the built-in server that follow another value (a coil turns on,
// a register changes).
import { LINK_ACTIONS, LINK_BIT_ACTIONS, LINK_WHENS, withLinkAction, withLinkWhen, type LinkRule } from "../model";
import { useT, type Key } from "../i18n";
import { isBitType, type ProtocolInfo } from "../protocols";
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
  const list = rules ?? [];
  const set = (i: number, r: LinkRule) => onChange(list.map((x, k) => (k === i ? r : x)));
  const remove = (i: number) => {
    const next = list.filter((_, k) => k !== i);
    onChange(next.length ? next : undefined);
  };
  // Only a word has bits to pick (a tag's type is not known here).
  const hasBits = (area: string) => {
    const type = protocol.areas.find((a) => a.name === area)?.type;
    return type === undefined || !(isBitType(type) || type === "REAL" || type === "LREAL");
  };
  return (
    <div className="fault-list">
      <p className="note small">{t("link.note")}</p>
      {list.map((r, i) => {
        const when = r.when ?? "change";
        const moves = r.action !== "set" && r.action !== "copy";
        const showFromBit = r.from_bit !== undefined || (when !== "equals" && hasBits(r.from ?? "coils"));
        const showBit = r.bit !== undefined || (LINK_BIT_ACTIONS.includes(r.action) && hasBits(r.area ?? "holding_registers"));
        return (
          <div className="fault link" key={i}>
            <CardHead title={t("link.card", String(i + 1))}>
              <RemoveButton label={t("form.remove")} title={t("link.remove", String(i + 1))} onClick={() => remove(i)} />
            </CardHead>
            <div className="row">
              <span className="link-side">{t("link.from")}</span>
              <AreaInput protocol={protocol} value={r.from} fallback="coils" onChange={(v) => set(i, { ...r, from: v })} />
              <NumInput small label={t("form.address")} value={r.from_address} placeholder="0" onChange={(v) => set(i, { ...r, from_address: v })} />
              {showFromBit && <NumInput small label={t("link.bit")} value={r.from_bit} onChange={(v) => set(i, { ...r, from_bit: v })} />}
              <Select
                label={t("link.when")}
                value={when}
                options={LINK_WHENS.map((w) => ({ value: w, label: `${w} — ${t(`link.when.${w}` as Key)}` }))}
                onChange={(w) => set(i, withLinkWhen(r, w ?? "change"))}
              />
              {when === "equals" && <NumInput small label={t("form.value")} value={r.from_value} onChange={(v) => set(i, { ...r, from_value: v })} />}
            </div>
            <div className="row">
              <span className="link-side">{t("link.to")}</span>
              <AreaInput protocol={protocol} value={r.area} fallback="holding_registers" onChange={(v) => set(i, { ...r, area: v })} />
              <NumInput small label={t("form.address")} value={r.address} placeholder="0" onChange={(v) => set(i, { ...r, address: v })} />
              {showBit && <NumInput small label={t("link.bit")} value={r.bit} onChange={(v) => set(i, { ...r, bit: v })} />}
              <Select
                label={t("sim.action")}
                value={r.action}
                options={LINK_ACTIONS.map((a) => ({ value: a, label: `${a} — ${t((a === "set" || a === "copy" ? `link.${a}` : `sim.${a}`) as Key)}` }))}
                onChange={(a) => set(i, withLinkAction(r, a ?? "set"))}
              />
              {r.action === "set" && <NumInput small label={t("form.value")} value={r.value} onChange={(v) => set(i, { ...r, value: v })} />}
              {moves && r.bit === undefined && <ChangeFields rule={r} protocol={protocol} onChange={(x) => set(i, { ...r, ...x })} />}
              <NumInput small label={t("sim.count")} value={r.count} placeholder="1" onChange={(v) => set(i, { ...r, count: v })} />
              <NumInput small label={t("link.delay")} value={r.delay_ms} placeholder="0" onChange={(v) => set(i, { ...r, delay_ms: v })} />
            </div>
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
