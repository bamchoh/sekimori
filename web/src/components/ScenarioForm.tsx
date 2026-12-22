// The whole scenario as a form. Changes go straight back as a new Scenario.
import { newStep, type Scenario, type ServerConfig, type Step } from "../model";
import { useT } from "../i18n";
import { EndpointEditor } from "./EndpointEditor";
import { NumInput, Select, TextInput } from "./Fields";
import { DataEditor } from "./DataEditor";
import { LinkList } from "./LinkList";
import { SimulateList } from "./SimulateList";
import { FaultList } from "./FaultList";
import type { StepResult } from "../api";
import { useProtocols, findProtocol } from "../protocols";
import { fitEndpoint } from "../endpoint";
import { KeyFields, shownKeys } from "./ProtocolKeys";
import { StructsEditor } from "./StructsEditor";
import { TagsEditor } from "./TagsEditor";

export function ScenarioForm(props: { value: Scenario; onChange: (s: Scenario) => void; results?: StepResult[] }) {
  const { t } = useT();
  const protocols = useProtocols();
  const s = props.value;
  const protocol = findProtocol(protocols, s.protocol);
  const ownServerKeys = protocol.server_keys.filter((k) => !shownKeys(protocol.server_fields).has(k));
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
              const from = protocol;
              const to = findProtocol(protocols, v);
              const patch: Partial<Scenario> = { protocol: v, target: fitEndpoint(s.target, from, to, true, false) };
              if (s.server?.listen) patch.server = { ...s.server, listen: fitEndpoint(s.server.listen, from, to, false, true) };
              set(patch);
            }}
          />
          <KeyFields fields={protocol.client_fields} values={s} onChange={(k, v) => set({ [k]: v })} />
          <NumInput label={t("form.timeout")} value={s.timeout_ms} placeholder="1000" onChange={(v) => set({ timeout_ms: v })} />
        </div>
      </section>

      <section className="card">
        <h3>{t("form.target")}</h3>
        <EndpointEditor allowBuiltin transports={protocol.transports} defaultPort={protocol.default_port} value={s.target} onChange={(e) => set({ target: e })} />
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
              <KeyFields fields={protocol.server_fields} values={server} onChange={(k, v) => setServer({ [k]: v })} />
            </div>
            {ownServerKeys.length > 0 && <p className="note">{t("form.protocolKeys", ownServerKeys.join(", "))}</p>}
            {!builtin && server.listen !== undefined && (
              <EndpointEditor allowBuiltin={false} transports={protocol.transports} defaultPort={protocol.default_port} value={server.listen} onChange={(e) => setServer({ listen: e })} />
            )}
            {protocol.server_keys.includes("types") && (
              <>
                <h4>{t("form.structs")}</h4>
                <p className="note small">{t("form.structsNote")}</p>
                <StructsEditor types={server.types} tags={server.tags} onChange={(types, tags) => setServer({ types, tags })} />
              </>
            )}
            {protocol.server_keys.includes("tags") && (
              <>
                <h4>{t("form.tags")}</h4>
                <TagsEditor tags={server.tags} types={server.types} onChange={(tags) => setServer({ tags })} />
              </>
            )}
            <h4>{t("form.data")}</h4>
            <DataEditor data={server.data} protocol={protocol} onChange={(d) => setServer({ data: d })} />
            <h4>{t("sim.title")}</h4>
            <SimulateList rules={server.simulate} protocol={protocol} onChange={(r) => setServer({ simulate: r })} />
            <h4>{t("link.title")}</h4>
            <LinkList rules={server.links} protocol={protocol} onChange={(r) => setServer({ links: r })} />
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
          onClick={() => set({ steps: [...steps, newStep(protocol.request_form === "modbus")] })}
        >
          + {t("form.addStep")}
        </button>
      </section>
    </div>
  );
}

import { StepEditor as StepEditorItem } from "./StepEditor";
