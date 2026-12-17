// Initial values of the built-in server's memory: one row per area and start address.
import { AREAS, fromList, toList, type Area, type Scalar, type ServerConfig } from "../model";
import { useT } from "../i18n";
import { Field, IconButton, NumInput, Select } from "./Fields";

type Data = ServerConfig["data"];

interface DataRow {
  area: Area;
  address: string;
  values: Scalar | Scalar[];
}

function toRows(data: Data): DataRow[] {
  const rows: DataRow[] = [];
  for (const area of AREAS) {
    for (const [address, values] of Object.entries(data?.[area] ?? {})) rows.push({ area, address, values });
  }
  return rows;
}

function fromRows(rows: DataRow[]): Data {
  const data: NonNullable<Data> = {};
  for (const r of rows) (data[r.area] ??= {})[r.address] = r.values;
  return Object.keys(data).length ? data : undefined;
}

export function DataEditor({ data, onChange }: { data: Data; onChange: (d: Data) => void }) {
  const { t } = useT();
  const rows = toRows(data);
  const update = (i: number, patch: Partial<DataRow>) => onChange(fromRows(rows.map((x, k) => (k === i ? { ...x, ...patch } : x))));
  return (
    <>
      {rows.map((r, i) => (
        <div className="row" key={i}>
          <Select
            label={t("form.area")}
            value={r.area}
            options={AREAS.map((a) => ({ value: a, label: a }))}
            onChange={(v) => update(i, { area: v ?? r.area })}
          />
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
            ✕
          </IconButton>
        </div>
      ))}
      <button
        type="button"
        className="add"
        onClick={() => {
          let address = 0;
          while (rows.some((r) => r.area === "holding_registers" && r.address === String(address))) address += 10;
          onChange(fromRows([...rows, { area: "holding_registers", address: String(address), values: [0] }]));
        }}
      >
        + {t("form.addData")}
      </button>
    </>
  );
}
