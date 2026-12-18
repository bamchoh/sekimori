// Initial values of the built-in server's memory: one row per area (or tag) and start address.
import { fromList, toList, type Area, type Scalar, type ServerConfig } from "../model";
import { useT } from "../i18n";
import { areaLabel, type ProtocolInfo } from "../protocols";
import { Field, IconButton, TrashIcon, NumInput, Select, TextInput } from "./Fields";

// An area: a choice of the protocol's fixed areas, or a name typed in (tags the server declares).
export function AreaInput(props: { protocol: ProtocolInfo; value: string | undefined; fallback?: string; onChange: (v: string | undefined) => void }) {
  const { t } = useT();
  const { protocol } = props;
  if (protocol.areas.length === 0) {
    return <TextInput mono label={t("form.tag")} value={props.value} onChange={props.onChange} />;
  }
  return (
    <Select
      label={t("form.area")}
      value={props.value}
      options={protocol.areas.map((a) => ({ value: a.name, label: areaLabel(a) }))}
      fallback={props.fallback}
      onChange={props.onChange}
    />
  );
}

type Data = ServerConfig["data"];

interface DataRow {
  area: Area;
  address: string;
  values: Scalar | Scalar[];
}

function toRows(data: Data): DataRow[] {
  const rows: DataRow[] = [];
  for (const [area, byAddress] of Object.entries(data ?? {})) {
    // `Counter: 5` / `Speeds: [1, 2]` is from address 0.
    if (typeof byAddress !== "object" || Array.isArray(byAddress)) {
      rows.push({ area, address: "0", values: byAddress as Scalar | Scalar[] });
      continue;
    }
    for (const [address, values] of Object.entries(byAddress)) rows.push({ area, address, values });
  }
  return rows;
}

function fromRows(rows: DataRow[]): Data {
  const data: Record<string, Record<string, Scalar | Scalar[]>> = {};
  for (const r of rows) (data[r.area] ??= {})[r.address] = r.values;
  return Object.keys(data).length ? data : undefined;
}

export function DataEditor({ data, protocol, onChange }: { data: Data; protocol: ProtocolInfo; onChange: (d: Data) => void }) {
  const { t } = useT();
  const rows = toRows(data);
  const update = (i: number, patch: Partial<DataRow>) => onChange(fromRows(rows.map((x, k) => (k === i ? { ...x, ...patch } : x))));
  return (
    <>
      {rows.map((r, i) => (
        <div className="row" key={i}>
          <AreaInput protocol={protocol} value={r.area} onChange={(v) => update(i, { area: v ?? "" })} />
          <NumInput small label={t("form.address")} value={r.address} onChange={(v) => update(i, { address: v === undefined ? "0" : String(v) })} />
          <Field label={t("form.values")} wide>
            <input
              className="mono"
              defaultValue={fromList(r.values)}
              key={fromList(r.values)}
              onBlur={(e) => update(i, { values: toList(e.target.value) ?? [0] })}
            />
          </Field>
          <IconButton title={t("form.remove")} onClick={() => onChange(fromRows(rows.filter((_, k) => k !== i)))}>
            <TrashIcon />
          </IconButton>
        </div>
      ))}
      <button
        type="button"
        className="add"
        onClick={() => {
          const area = protocol.areas.find((a) => a.name === "holding_registers")?.name ?? protocol.areas[0]?.name ?? "";
          let address = 0;
          while (rows.some((r) => r.area === area && r.address === String(address))) address += 10;
          onChange(fromRows([...rows, { area, address: String(address), values: [0] }]));
        }}
      >
        + {t("form.addData")}
      </button>
    </>
  );
}
