// The built-in server: whether it runs, and its faults changed while it runs.
import { useEffect, useState } from "react";
import YAML from "yaml";
import { api, type ServerState } from "../api";
import { useT } from "../i18n";
import { clean, type Fault } from "../model";
import { FaultList } from "./FaultList";
import { MemoryView } from "./MemoryView";

// The server reports function codes as numbers; the form uses names.
const FUNCTION_NAMES: Record<number, string> = {
  1: "read_coils",
  2: "read_discrete_inputs",
  3: "read_holding_registers",
  4: "read_input_registers",
  5: "write_single_coil",
  6: "write_single_register",
  15: "write_multiple_coils",
  16: "write_multiple_registers",
};

function toFaults(state: ServerState): Fault[] | undefined {
  const list = (state.faults ?? []).map((f) => {
    const fault = { ...f } as unknown as Fault;
    if (typeof fault.function === "number") fault.function = FUNCTION_NAMES[fault.function] ?? fault.function;
    return fault;
  });
  return list.length ? list : undefined;
}

export function ServerPanel(props: { state: ServerState | null; onState: (s: ServerState) => void; onMessage: (text: string, error?: boolean) => void }) {
  const { t } = useT();
  const { state } = props;
  const [draft, setDraft] = useState<Fault[] | undefined>(undefined);
  const [dirty, setDirty] = useState(false);
  const [tab, setTab] = useState<"values" | "faults">("values");

  // Take the server's faults unless the user is editing them.
  useEffect(() => {
    if (state && !dirty) setDraft(toFaults(state));
  }, [state, dirty]);

  const apply = async () => {
    try {
      const faults = clean(draft ?? []);
      const s = await api.setFaults(YAML.stringify({ faults }));
      setDirty(false);
      props.onState(s);
      props.onMessage(t("msg.faultsApplied", faults.length));
    } catch (e) {
      props.onMessage(t("msg.cannotApply", (e as Error).message), true);
    }
  };
  const stop = async () => {
    try {
      props.onState(await api.stopServer());
      setDirty(false);
      props.onMessage(t("msg.serverStopped"));
    } catch (e) {
      props.onMessage((e as Error).message, true);
    }
  };

  return (
    <div className="server-panel">
      <div className="panel-head">
        <h2>{t("server.title")}</h2>
        {state?.running ? (
          <span className="badge on">
            {state.protocol} {state.listen}
            {state.unit !== undefined ? ` unit ${state.unit}` : ""}
          </span>
        ) : (
          <span className="badge">{t("server.stopped")}</span>
        )}
        {state?.running && (
          <button type="button" onClick={stop}>
            {t("server.stop")}
          </button>
        )}
      </div>
      {state?.running && (
        <div className="tabs small" role="tablist">
          <button type="button" role="tab" aria-selected={tab === "values"} className={tab === "values" ? "selected" : ""} onClick={() => setTab("values")}>
            {t("server.tabValues")}
          </button>
          <button type="button" role="tab" aria-selected={tab === "faults"} className={tab === "faults" ? "selected" : ""} onClick={() => setTab("faults")}>
            {t("server.tabFaults")} {draft?.length ? `(${draft.length})` : ""}
          </button>
          {state.persist && <span className="message muted">{t("server.persist", state.persist)}</span>}
        </div>
      )}
      {state?.running && tab === "values" ? (
        <MemoryView running />
      ) : state?.running ? (
        <div className="pad">
          <FaultList
            faults={draft}
            onChange={(f) => {
              setDraft(f);
              setDirty(true);
            }}
          />
          <button type="button" className="primary" disabled={!dirty} onClick={apply}>
            {t("server.apply")}
          </button>
        </div>
      ) : (
        <p className="muted pad">{t("server.notRunning")}</p>
      )}
    </div>
  );
}
