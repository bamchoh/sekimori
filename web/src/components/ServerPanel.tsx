// The running server: whether it runs and its values. Its settings and faults are edited
// in one place, the server file's form; this panel only shows the server and stops it.
import { api, type ServerState } from "../api";
import { useT } from "../i18n";
import { MemoryView } from "./MemoryView";
import { TagValuesView } from "./TagValuesView";

export function ServerPanel(props: {
  state: ServerState | null;
  onState: (s: ServerState) => void;
  onMessage: (text: string, error?: boolean) => void;
  foldable: boolean; // only beside a scenario, which has its own test server
  folded: boolean;
  onFold: (folded: boolean) => void;
}) {
  const { t } = useT();
  const { state } = props;

  const stop = async () => {
    try {
      props.onState(await api.stopServer());
      props.onMessage(t("msg.serverStopped"));
    } catch (e) {
      props.onMessage((e as Error).message, true);
    }
  };

  return (
    <div className={"server-panel" + (props.folded ? " folded" : "")}>
      <div className="panel-head">
        {!props.foldable ? (
          <h2>{t("server.title")}</h2>
        ) : (
        <button
          type="button"
          className="fold-head"
          title={t(props.folded ? "layout.showServer" : "layout.hideServer")}
          aria-expanded={!props.folded}
          onClick={() => props.onFold(!props.folded)}
        >
          <span className="chevron" aria-hidden="true">{props.folded ? "▸" : "▾"}</span>
          <h2>{t("server.title")}</h2>
        </button>
        )}
        {state?.running ? (
          <span className="badge on">
            {state.title ?? state.protocol} {state.listen}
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
      {!props.folded &&
        (state?.running ? (
          state.address_style === "tags" ? (
            <TagValuesView running areas={state.areas ?? []} />
          ) : (
            <MemoryView running areas={state.areas ?? []} />
          )
        ) : (
          <p className="muted pad">{t("server.notRunning")}</p>
        ))}
    </div>
  );
}
