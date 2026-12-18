// The traffic and events log of the built-in server and the runs.
import { useEffect, useRef, useState } from "react";
import type { LogEntry } from "../api";
import { useT } from "../i18n";

const KINDS = ["tx", "rx", "fault", "info", "error"] as const;

function time(ms: number) {
  const d = new Date(ms);
  const p = (n: number, w = 2) => String(n).padStart(w, "0");
  return `${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}.${p(d.getMilliseconds(), 3)}`;
}

export function LogView(props: { entries: LogEntry[]; onClear: () => void; folded: boolean; onFold: (folded: boolean) => void }) {
  const { t } = useT();
  const [paused, setPaused] = useState(false);
  const [kind, setKind] = useState<string>("");
  const [shown, setShown] = useState<LogEntry[]>(props.entries);
  const box = useRef<HTMLDivElement>(null);

  useEffect(() => {
    if (!paused) setShown(props.entries);
  }, [props.entries, paused]);

  useEffect(() => {
    const el = box.current;
    if (el && !paused) el.scrollTop = el.scrollHeight;
  }, [shown, paused]);

  const list = kind ? shown.filter((e) => e.kind === kind) : shown;
  return (
    <div className={"log" + (props.folded ? " folded" : "")}>
      <div className="panel-head">
        <button
          type="button"
          className="fold-head"
          title={t(props.folded ? "layout.showLog" : "layout.hideLog")}
          aria-expanded={!props.folded}
          onClick={() => props.onFold(!props.folded)}
        >
          <span className="chevron" aria-hidden="true">{props.folded ? "▸" : "▾"}</span>
          <h2>{t("log.title")}</h2>
        </button>
        <select value={kind} onChange={(e) => setKind(e.target.value)} aria-label={t("log.title")}>
          <option value="">{t("log.all")}</option>
          {KINDS.map((k) => (
            <option key={k} value={k}>
              {k}
            </option>
          ))}
        </select>
        <button type="button" onClick={() => setPaused(!paused)}>
          {paused ? t("log.resume") : t("log.pause")}
        </button>
        <button type="button" onClick={props.onClear}>
          {t("log.clear")}
        </button>
        <span className="muted">{list.length}</span>
      </div>
      <div className="log-lines" ref={box} hidden={props.folded}>
        {props.entries.length === 0 && <p className="muted pad">{t("log.empty")}</p>}
        {list.map((e) => (
          <div key={e.seq} className={"log-line k-" + e.kind}>
            <span className="at">{time(e.at)}</span>
            <span className="src">{e.source}</span>
            <span className="kind">{e.kind}</span>
            {e.peer && <span className="peer">{e.peer}</span>}
            <span className="text">
              {e.data && <span className="mono">{e.data}</span>}
              {e.data && e.text ? "  " : ""}
              {e.text}
            </span>
          </div>
        ))}
      </div>
    </div>
  );
}
