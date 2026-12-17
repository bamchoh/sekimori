// The whole scenario as a form. Changes go straight back as a new Scenario.
import { NEW_SCENARIO, type Scenario, type ServerConfig, type Step } from "../model";
import { useT } from "../i18n";
import { EndpointEditor } from "./EndpointEditor";
import { NumInput, Select, TextInput } from "./Fields";
import { DataEditor } from "./DataEditor";
import { SimulateList } from "./SimulateList";
import { FaultList } from "./FaultList";
import type { StepResult } from "../api";
import { useProtocols, findProtocol } from "../protocols";
import { fitEndpoint } from "../endpoint";

export function ScenarioForm(props: { value: Scenario; onChange: (s: Scenario) => void; results?: StepResult[] }) {
  const { t } = useT();
  const protocols = useProtocols();
  const s = props.value;
  const protocol = findProtocol(protocols, s.protocol);
  const hasUnit = protocol.client_keys.includes("unit");
  const serverUnit = protocol.server_keys.includes("unit");
  const ownServerKeys = protocol.server_keys.filter((k) => k !== "unit");
  const set = (patch: Partial<Scenario>) => props.onChange({ ...s, ...patch });
  const steps = s.steps ?? [];
  const builtin = s.target?.type === "builtin";
  const hasServer = builtin || s.server !== undefined;
  const server = s.server ?? {};
  const setServer = (patch: Partial<ServerConfig>) => set({ server: { ...server, ...patch } });

  const setStep = (i: number, step: Step) => set({ steps: steps.map((x, k) => (k === i ? step : x)) });
  const move = (i: number, d: number) => {
    const next = [...steps];
    const [item] = next.splice(i, 1);
    next.splice(i + d, 0, item);
    set({ steps: next });
  };

  const resultOf = (i: number) => {
    const rs = props.results?.filter((r) => r.index === i + 1);
    if (!rs || rs.length === 0) return undefined;
    return { passed: rs.every((r) => r.passed) };
  };

  return (
    <div className="form">
      <section className="card">
        <h3>{t("form.basic")}</h3>
        <div className="row">
          <TextInput wide label={t("form.name")} value={s.name} onChange={(v) => set({ name: v })} />
        </div>
        <div className="row">
          <TextInput wide label={t("form.description")} value={s.description} onChange={(v) => set({ description: v })} />
        </div>
        <div className="row">
          <Select
            label={t("form.protocol")}
            value={s.protocol}
            options={protocols.map((p) => ({ value: p.name, label: p.title }))}
            fallback={protocols[0]?.name}
            onChange={(v) => {
              const from = protocol.transports;
              const to = findProtocol(protocols, v).transports;
              const patch: Partial<Scenario> = { protocol: v, target: fitEndpoint(s.target, from, to, true, false) };
              if (s.server?.listen) patch.server = { ...s.server, listen: fitEndpoint(s.server.listen, from, to, false, true) };
              set(patch);
            }}
          />
          {hasUnit && <NumInput small label={t("form.unit")} value={s.unit} placeholder="1" onChange={(v) => set({ unit: v })} />}
          <NumInput label={t("form.timeout")} value={s.timeout_ms} placeholder="1000" onChange={(v) => set({ timeout_ms: v })} />
        </div>
      </section>

      <section className="card">
        <h3>{t("form.target")}</h3>
        <EndpointEditor allowBuiltin transports={protocol.transports} value={s.target} onChange={(e) => set({ target: e })} />
      </section>

      <section className="card">
        <h3>{t("form.server")}</h3>
        {builtin ? (
          <p className="note">{t("form.serverAlways")}</p>
        ) : (
          <label className="field check">
            <input
              type="checkbox"
              checked={s.server !== undefined}
              onChange={(e) => set({ server: e.target.checked ? {} : undefined })}
            />
            <span>{t("form.useServer")}</span>
          </label>
        )}
        {hasServer && (
          <>
            <div className="row">
              {!builtin && (
                <label className="field check">
                  <input
                    type="checkbox"
                    checked={server.listen === undefined}
                    onChange={(e) => setServer({ listen: e.target.checked ? undefined : { ...s.target } })}
                  />
                  <span>
                    {t("form.listen")}: {t("form.listenSame")}
                  </span>
                </label>
              )}
              {serverUnit && (
                <NumInput small label={t("form.unit")} value={server.unit as string | number | undefined} placeholder={t("form.anyUnit")} onChange={(v) => setServer({ unit: v })} />
              )}
            </div>
            {ownServerKeys.length > 0 && <p className="note">{t("form.protocolKeys", ownServerKeys.join(", "))}</p>}
            {!builtin && server.listen !== undefined && (
              <EndpointEditor allowBuiltin={false} transports={protocol.transports} value={server.listen} onChange={(e) => setServer({ listen: e })} />
            )}
            <h4>{t("form.data")}</h4>
            <DataEditor data={server.data} protocol={protocol} onChange={(d) => setServer({ data: d })} />
            <h4>{t("sim.title")}</h4>
            <SimulateList rules={server.simulate} protocol={protocol} onChange={(r) => setServer({ simulate: r })} />
            <h4>{t("form.baseFaults")}</h4>
            <FaultList faults={server.faults} protocol={protocol} onChange={(f) => setServer({ faults: f })} />
          </>
        )}
      </section>

      <section className="card">
        <h3>
          {t("form.steps")} <span className="muted">({steps.length})</span>
        </h3>
        {steps.map((step, i) => (
          <StepEditorItem
            key={i}
            step={step}
            protocol={protocol}
            index={i}
            count={steps.length}
            hasServer={hasServer}
            result={resultOf(i)}
            onChange={(x) => setStep(i, x)}
            onMove={(d) => move(i, d)}
            onDuplicate={() => set({ steps: [...steps.slice(0, i + 1), structuredClone(step), ...steps.slice(i + 1)] })}
            onRemove={() => set({ steps: steps.filter((_, k) => k !== i) })}
          />
        ))}
        <button
          type="button"
          className="add"
          onClick={() => set({ steps: [...steps, structuredClone(NEW_SCENARIO.steps![0])] })}
        >
          + {t("form.addStep")}
        </button>
      </section>
    </div>
  );
}

import { StepEditor as StepEditorItem } from "./StepEditor";
