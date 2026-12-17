// A server file (sekimori serve --server, "Start as server"): what the built-in server
// listens on, its memory and its faults.
import type { ServerConfig } from "../model";
import { useT } from "../i18n";
import { DataEditor } from "./DataEditor";
import { EndpointEditor } from "./EndpointEditor";
import { FaultList } from "./FaultList";
import { NumInput, Select, TextInput } from "./Fields";
import { SimulateList } from "./SimulateList";

export function ServerFileForm(props: { value: ServerConfig; onChange: (s: ServerConfig) => void }) {
  const { t } = useT();
  const s = props.value;
  const set = (patch: Partial<ServerConfig>) => props.onChange({ ...s, ...patch });
  return (
    <div className="form">
      <p className="note">{t("form.serverFile")}</p>
      <section className="card">
        <h3>{t("form.listen")}</h3>
        <div className="row">
          <Select
            label={t("form.protocol")}
            value={s.protocol}
            options={[
              { value: "modbus-tcp", label: "Modbus TCP" },
              { value: "modbus-rtu", label: "Modbus RTU" },
            ]}
            fallback="modbus-tcp"
            onChange={(v) => set({ protocol: v })}
          />
          <NumInput small label={t("form.unit")} value={s.unit} placeholder={t("form.anyUnit")} onChange={(v) => set({ unit: v })} />
        </div>
        <EndpointEditor allowBuiltin={false} value={s.listen} onChange={(e) => set({ listen: e })} />
      </section>
      <section className="card">
        <h3>{t("form.data")}</h3>
        <DataEditor data={s.data} onChange={(d) => set({ data: d })} />
      </section>
      <section className="card">
        <h3>{t("sim.title")}</h3>
        <SimulateList rules={s.simulate} onChange={(r) => set({ simulate: r })} />
      </section>
      <section className="card">
        <h3>{t("persist.title")}</h3>
        <p className="note">{t("persist.note")}</p>
        <div className="row">
          <TextInput wide mono label={t("persist.file")} value={s.persist} placeholder="state/values.yaml" onChange={(v) => set({ persist: v })} />
        </div>
      </section>
      <section className="card">
        <h3>{t("form.serverFaults")}</h3>
        <FaultList faults={s.faults} onChange={(f) => set({ faults: f })} />
      </section>
    </div>
  );
}
