// The built-in server: whether it runs, and its faults changed while it runs.
import { useEffect, useState } from "react";
import YAML from "yaml";
import { api, type ServerState } from "../api";
import { useT } from "../i18n";
import { clean, type Fault } from "../model";
import { FaultList } from "./FaultList";
import { MemoryView } from "./MemoryView";
import { TagValuesView } from "./TagValuesView";
import { useProtocol } from "../protocols";

function toFaults(state: ServerState): Fault[] | undefined {
  const list = (state.faults ?? []).map((f) => {
    return { ...f } as unknown as Fault;
  });
  return list.length ? list : undefined;
}

export function ServerPanel(props: { state: ServerState | null; onState: (s: ServerState) => void; onMessage: (text: string, error?: boolean) => void }) {
  const { t } = useT();
  const { state } = props;
  const protocol = useProtocol(state?.protocol);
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
  const restart = async () => {
    try {
      props.onState(await api.restartServer());
      setDirty(false);
      props.onMessage(t("msg.serverRestarted"));
    } catch (e) {
      props.onMessage(t("msg.cannotStartServer", (e as Error).message), true);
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
            {state.title ?? state.protocol} {state.listen}
          </span>
        ) : (
          <span className="badge">{t("server.stopped")}</span>
        )}
        {state?.running && (
          <>
            <button type="button" title={t("server.restartTitle")} onClick={restart}>
              ⟲ {t("server.restart")}
            </button>
            <button type="button" onClick={stop}>
              {t("server.stop")}
            </button>
          </>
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
        </div>
      )}
      {state?.running && tab === "values" ? (
        state.address_style === "tags" ? (
          <TagValuesView running areas={state.areas ?? []} />
        ) : (
          <MemoryView running areas={state.areas ?? []} />
        )
      ) : state?.running ? (
        <div className="pad">
          <FaultList
            faults={draft}
            protocol={protocol}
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
