// The running server's values, 100 at a time, read again twice a second.
// A value can be clicked and overwritten.
import { useEffect, useState } from "react";
import { api } from "../api";
import { useT } from "../i18n";
import { formatWord, parseWord, type WordFormat } from "../memory";
import { AREAS, type Area } from "../model";

const PAGE = 100;
const COLUMNS = 10;

export function MemoryView({ running }: { running: boolean }) {
  const { t } = useT();
  const [area, setArea] = useState<Area>("holding_registers");
  const [start, setStart] = useState(0);
  const [startText, setStartText] = useState("0");
  const [format, setFormat] = useState<WordFormat>("dec");
  const [values, setValues] = useState<number[]>([]);
  const [error, setError] = useState("");
  const [editing, setEditing] = useState<{ index: number; text: string } | null>(null);
  const bits = area === "coils" || area === "discrete_inputs";
  const count = Math.min(PAGE, 65536 - start);

  useEffect(() => {
    if (!running) return;
    let alive = true;
    const read = () =>
      api
        .memory(area, start, count)
        .then((m) => {
          if (!alive) return;
          setValues(m.values);
          setError("");
        })
        .catch((e) => alive && setError(t("mem.cannotRead", (e as Error).message)));
    read();
    const timer = setInterval(read, 500);
    return () => {
      alive = false;
      clearInterval(timer);
    };
  }, [running, area, start, count, t]);

  const go = (address: number) => {
    const a = Math.max(0, Math.min(65536 - PAGE, address));
    setStart(a);
    setStartText(String(a));
    setEditing(null);
  };

  const write = async () => {
    if (!editing) return;
    const v = parseWord(editing.text, format, bits);
    if (v === null) {
      setError(t("mem.badValue", editing.text));
      return;
    }
    try {
      await api.writeMemory(area, start + editing.index, [v]);
      setValues((old) => old.map((x, i) => (i === editing.index ? v : x)));
      setEditing(null);
      setError("");
    } catch (e) {
      setError(t("mem.cannotWrite", (e as Error).message));
    }
  };

  const rows: number[][] = [];
  for (let i = 0; i < values.length; i += COLUMNS) rows.push(values.slice(i, i + COLUMNS).map((_, k) => i + k));

  return (
    <div className="memory pad">
      <div className="row">
        <label className="field">
          <span>{t("mem.area")}</span>
          <select value={area} onChange={(e) => { setArea(e.target.value as Area); setEditing(null); }}>
            {AREAS.map((a) => (
              <option key={a} value={a}>
                {a}
              </option>
            ))}
          </select>
        </label>
        <label className="field">
          <span>{t("mem.start")}</span>
          <input
            className="num"
            value={startText}
            onChange={(e) => setStartText(e.target.value)}
            onBlur={() => go(Number(startText) || 0)}
            onKeyDown={(e) => e.key === "Enter" && go(Number(startText) || 0)}
          />
        </label>
        <button type="button" className="icon" title={t("mem.prev")} aria-label={t("mem.prev")} disabled={start === 0} onClick={() => go(start - PAGE)}>
          ◀
        </button>
        <button type="button" className="icon" title={t("mem.next")} aria-label={t("mem.next")} disabled={start + PAGE >= 65536} onClick={() => go(start + PAGE)}>
          ▶
        </button>
        {!bits && (
          <label className="field">
            <span>{t("mem.format")}</span>
            <select value={format} onChange={(e) => setFormat(e.target.value as WordFormat)}>
              <option value="dec">{t("mem.format.dec")}</option>
              <option value="signed">{t("mem.format.signed")}</option>
              <option value="hex">{t("mem.format.hex")}</option>
            </select>
          </label>
        )}
      </div>
      <p className="note small">{t("mem.editHint")}</p>
      {error && <p className="error-text">{error}</p>}
      <table className="memory-table mono">
        <thead>
          <tr>
            <th />
            {Array.from({ length: COLUMNS }, (_, c) => (
              <th key={c}>+{c}</th>
            ))}
          </tr>
        </thead>
        <tbody>
          {rows.map((row, r) => (
            <tr key={r}>
              <th>{start + r * COLUMNS}</th>
              {row.map((i) => (
                <td key={i} className={values[i] ? "nonzero" : ""}>
                  {editing?.index === i ? (
                    <input
                      autoFocus
                      className="cell-input"
                      value={editing.text}
                      aria-label={`${area} ${start + i}`}
                      onChange={(e) => setEditing({ index: i, text: e.target.value })}
                      onKeyDown={(e) => {
                        if (e.key === "Enter") write();
                        if (e.key === "Escape") setEditing(null);
                      }}
                      onBlur={() => setEditing(null)}
                    />
                  ) : (
                    <button
                      type="button"
                      className="cell"
                      title={`${area} ${start + i}`}
                      onClick={() => setEditing({ index: i, text: formatWord(values[i], format, bits) })}
                    >
                      {formatWord(values[i], format, bits)}
                    </button>
                  )}
                </td>
              ))}
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  );
}
