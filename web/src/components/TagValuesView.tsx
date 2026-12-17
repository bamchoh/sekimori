// The running tag server's values (EtherNet/IP): every tag in one list with its type and value,
// read again twice a second. An array shows its first values until it is opened; then its elements
// are listed, TAG_PAGE at a time. A value can be clicked and overwritten.
import { Fragment, useEffect, useMemo, useState } from "react";
import { api } from "../api";
import { useT } from "../i18n";
import { formatValue, hasFormats, isBool, parseValue, type WordFormat } from "../memory";
import type { AreaInfo } from "../protocols";
import { filterTags, TAG_PAGE, tagPreview, tagReadCount } from "../tags";

interface Editing {
  tag: string;
  index: number;
  text: string;
}

export function TagValuesView({ running, areas }: { running: boolean; areas: AreaInfo[] }) {
  const { t } = useT();
  const [format, setFormat] = useState<WordFormat>("dec");
  const [filter, setFilter] = useState("");
  const [open, setOpen] = useState<Record<string, number>>({}); // tag -> elements listed
  const [values, setValues] = useState<Record<string, number[]>>({});
  const [error, setError] = useState("");
  const [editing, setEditing] = useState<Editing | null>(null);

  const shown = useMemo(() => filterTags(areas, filter), [areas, filter]);
  // What to read: one key per tag and count, so the timer restarts only when that changes.
  const plan = useMemo(() => shown.map((a) => ({ name: a.name, count: tagReadCount(a.size, a.name in open, open[a.name] ?? 0) })), [shown, open]);
  const planKey = JSON.stringify(plan);

  useEffect(() => {
    if (!running || plan.length === 0) return;
    let alive = true;
    const read = () =>
      Promise.all(plan.map((p) => api.memory(p.name, 0, p.count).then((m) => [p.name, m.values] as const)))
        .then((list) => {
          if (!alive) return;
          setValues(Object.fromEntries(list));
          setError("");
        })
        .catch((e) => alive && setError(t("mem.cannotRead", (e as Error).message)));
    read();
    const timer = setInterval(read, 500);
    return () => {
      alive = false;
      clearInterval(timer);
    };
  }, [running, planKey, t]);

  const anyFormats = areas.some((a) => hasFormats(a.type) && !isBool(a.type));
  const show = (a: AreaInfo, v: number | undefined) => (v === undefined ? "" : formatValue(v, format, a.type));

  const write = async () => {
    if (!editing) return;
    const a = areas.find((x) => x.name === editing.tag);
    if (!a) return;
    const v = parseValue(editing.text, format, a.type);
    if (v === null) {
      setError(t("mem.badValue", editing.text));
      return;
    }
    try {
      await api.writeMemory(a.name, editing.index, [v]);
      const e = editing;
      setValues((old) => ({ ...old, [e.tag]: (old[e.tag] ?? []).map((x, i) => (i === e.index ? v : x)) }));
      setEditing(null);
      setError("");
    } catch (e) {
      setError(t("mem.cannotWrite", (e as Error).message));
    }
  };

  const toggle = (name: string) =>
    setOpen((o) => {
      const next = { ...o };
      if (name in next) delete next[name];
      else next[name] = TAG_PAGE;
      return next;
    });

  const cell = (a: AreaInfo, index: number, label: string) => {
    const v = values[a.name]?.[index];
    if (editing?.tag === a.name && editing.index === index)
      return (
        <input
          autoFocus
          className="cell-input"
          value={editing.text}
          aria-label={label}
          onChange={(e) => setEditing({ ...editing, text: e.target.value })}
          onKeyDown={(e) => {
            if (e.key === "Enter") write();
            if (e.key === "Escape") setEditing(null);
          }}
          onBlur={() => setEditing(null)}
        />
      );
    return (
      <button type="button" className={"cell" + (v ? " nonzero" : "")} title={label} onClick={() => setEditing({ tag: a.name, index, text: show(a, v) })}>
        {show(a, v)}
      </button>
    );
  };

  return (
    <div className="memory pad">
      <div className="row">
        <label className="field">
          <span>{t("tagv.filter")}</span>
          <input type="search" value={filter} placeholder={t("tagv.filterHint")} onChange={(e) => setFilter(e.target.value)} />
        </label>
        {anyFormats && (
          <label className="field">
            <span>{t("mem.format")}</span>
            <select value={format} onChange={(e) => setFormat(e.target.value as WordFormat)}>
              <option value="dec">{t("mem.format.dec")}</option>
              <option value="signed">{t("mem.format.signed")}</option>
              <option value="hex">{t("mem.format.hex")}</option>
            </select>
          </label>
        )}
        <span className="muted tag-count">{t("tagv.count", String(shown.length), String(areas.length))}</span>
      </div>
      <p className="note small">{t("mem.editHint")}</p>
      {error && <p className="error-text">{error}</p>}
      <table className="grid tag-values mono">
        <thead>
          <tr>
            <th>{t("form.tag")}</th>
            <th>{t("form.tagType")}</th>
            <th className="value">{t("tagv.value")}</th>
          </tr>
        </thead>
        <tbody>
          {shown.map((a) => {
            const isArray = a.size > 1;
            const listed = open[a.name];
            const opened = listed !== undefined;
            const got = values[a.name] ?? [];
            return (
              <Fragment key={a.name}>
                <tr className={isArray ? "array" : undefined}>
                  <td className="name">
                    {isArray ? (
                      <button type="button" className="fold-tag" aria-expanded={opened} onClick={() => toggle(a.name)}>
                        <span className="caret">{opened ? "▾" : "▸"}</span>
                        {a.name}
                      </button>
                    ) : (
                      <span className="leaf">{a.name}</span>
                    )}
                  </td>
                  <td className="type">{isArray ? `${a.type}[${a.size}]` : a.type}</td>
                  <td className="value">
                    {isArray ? (
                      opened ? null : (
                        <button type="button" className="preview" onClick={() => toggle(a.name)}>
                          {tagPreview(got.map((v) => show(a, v)), a.size)}
                        </button>
                      )
                    ) : (
                      cell(a, 0, a.name)
                    )}
                  </td>
                </tr>
                {opened &&
                  Array.from({ length: Math.min(a.size, listed) }, (_, i) => (
                    <tr key={i} className="element">
                      <td className="name">
                        <span className="index">[{i}]</span>
                      </td>
                      <td className="type">{a.type}</td>
                      <td className="value">{cell(a, i, `${a.name}[${i}]`)}</td>
                    </tr>
                  ))}
                {opened && a.size > listed && (
                  <tr className="element">
                    <td colSpan={3}>
                      <button type="button" className="link" onClick={() => setOpen((o) => ({ ...o, [a.name]: listed + TAG_PAGE }))}>
                        {t("tagv.more", String(a.size - listed))}
                      </button>
                    </td>
                  </tr>
                )}
              </Fragment>
            );
          })}
        </tbody>
      </table>
      {areas.length === 0 && <p className="muted">{t("tagv.none")}</p>}
    </div>
  );
}
