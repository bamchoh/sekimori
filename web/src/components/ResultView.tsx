// Verdicts of the last run, step by step. Filled live from the event stream.
import type { StepResult } from "../api";
import { hasKey, useT, type Key } from "../i18n";

const ms = (v: number) => (v >= 100 ? v.toFixed(0) : v >= 10 ? v.toFixed(1) : v.toFixed(2));

export interface RunView {
  name: string;
  running: boolean;
  total: number;
  passed?: boolean;
  error?: string;
  elapsed_ms?: number;
  steps: StepResult[];
}

export function ResultView({ run }: { run: RunView | null }) {
  const { t } = useT();
  if (!run) return <p className="muted pad">{t("result.empty")}</p>;
  const ok = run.steps.filter((s) => s.passed).length;
  const verdict = run.running ? t("result.running") : run.passed ? t("result.passed") : t("result.failed");
  const cls = run.running ? "running" : run.passed ? "pass" : "fail";
  return (
    <div className="results">
      <div className={"verdict " + cls}>
        <strong>{verdict}</strong>{" "}
        {t("result.summary", run.name || "-", ok, run.running ? Math.max(run.total, run.steps.length) : run.steps.length, run.elapsed_ms === undefined ? "…" : ms(run.elapsed_ms))}
      </div>
      {run.error && <div className="error-box">{run.error}</div>}
      <table className="result-table">
        <thead>
          <tr>
            <th>#</th>
            <th>{t("result.step")}</th>
            <th>{t("result.status")}</th>
            <th>{t("result.time")}</th>
            <th>{t("result.detail")}</th>
          </tr>
        </thead>
        <tbody>
          {run.steps.map((s, i) => (
            <tr key={i} className={s.passed ? "pass" : "fail"}>
              <td className="num">
                {s.index}
                {s.iteration > 1 ? `.${s.iteration}` : ""}
              </td>
              <td>
                <span className="mark">{s.passed ? "✔" : "✘"}</span> {s.name}
              </td>
              <td>
                {s.status && hasKey(`status.${s.status}`) ? t(`status.${s.status}` as Key) : (s.status ?? "")}
                {s.exception_code !== undefined ? ` (${s.exception_code})` : ""}
              </td>
              <td className="num">{s.elapsed_ms !== undefined ? `${ms(s.elapsed_ms)} ms` : ""}</td>
              <td className="detail">
                {s.reasons.map((r, k) => (
                  <div key={k} className="reason">
                    {r}
                  </div>
                ))}
                {s.message && <div className="muted">{s.message}</div>}
                {s.values && s.values.length > 0 && <div className="mono">[{s.values.join(", ")}]</div>}
                {s.request && <div className="mono bytes">→ {s.request}</div>}
                {s.response && <div className="mono bytes">← {s.response}</div>}
              </td>
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  );
}
