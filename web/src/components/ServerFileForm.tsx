// A server file (sekimori serve --server, "Start as server"): what the server listens on,
// its memory and its faults. `live` goes under the faults: applying them to the running server.
import type { ReactNode } from "react";
import type { ServerConfig } from "../model";
import { useT } from "../i18n";
import { DataEditor } from "./DataEditor";
import { EndpointEditor } from "./EndpointEditor";
import { FaultList } from "./FaultList";
import { Select } from "./Fields";
import { LinkList } from "./LinkList";
import { KeyFields, shownKeys } from "./ProtocolKeys";
import { SimulateList } from "./SimulateList";
import { StructsEditor } from "./StructsEditor";
import { TagsEditor } from "./TagsEditor";
import { findProtocol, useProtocols } from "../protocols";
import { fitEndpoint } from "../endpoint";

export function ServerFileForm(props: { value: ServerConfig; onChange: (s: ServerConfig) => void; live?: ReactNode }) {
  const { t } = useT();
  const protocols = useProtocols();
  const s = props.value;
  const protocol = findProtocol(protocols, s.protocol);
  const ownKeys = protocol.server_keys.filter((k) => !shownKeys(protocol.server_fields).has(k));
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
            options={protocols.map((p) => ({ value: p.name, label: p.title }))}
            fallback={protocols[0]?.name}
            onChange={(v) => set({ protocol: v, listen: fitEndpoint(s.listen, protocol, findProtocol(protocols, v), false, true) })}
          />
          <KeyFields fields={protocol.server_fields} values={s} onChange={(k, v) => set({ [k]: v })} />
        </div>
        {ownKeys.length > 0 && <p className="note">{t("form.protocolKeys", ownKeys.join(", "))}</p>}
        <EndpointEditor allowBuiltin={false} transports={protocol.transports} defaultPort={protocol.default_port} value={s.listen} onChange={(e) => set({ listen: e })} />
      </section>
      {protocol.server_keys.includes("types") && (
        <section className="card">
          <h3>{t("form.structs")}</h3>
          <p className="note small">{t("form.structsNote")}</p>
          <StructsEditor types={s.types} tags={s.tags} onChange={(types, tags) => set({ types, tags })} />
        </section>
      )}
      {protocol.server_keys.includes("tags") && (
        <section className="card">
          <h3>{t("form.tags")}</h3>
          <TagsEditor tags={s.tags} types={s.types} onChange={(tags) => set({ tags })} />
        </section>
      )}
      <section className="card">
        <h3>{t("form.data")}</h3>
        <DataEditor data={s.data} protocol={protocol} onChange={(d) => set({ data: d })} />
      </section>
      <section className="card">
        <h3>{t("sim.title")}</h3>
        <SimulateList rules={s.simulate} protocol={protocol} onChange={(r) => set({ simulate: r })} />
      </section>
      <section className="card">
        <h3>{t("link.title")}</h3>
        <LinkList rules={s.links} protocol={protocol} onChange={(r) => set({ links: r })} />
      </section>
      <section className="card">
        <h3>{t("form.serverFaults")}</h3>
        <FaultList faults={s.faults} protocol={protocol} onChange={(f) => set({ faults: f })} />
        {props.live}
      </section>
    </div>
  );
}
