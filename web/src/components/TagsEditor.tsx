// A tag protocol's tags (EtherNet/IP: `tags: { Speed: REAL, Counts: "DINT[10]" }`), one row each.
// Structures (`types:`) are written in the YAML; their names are offered as tag types here.
import { useT } from "../i18n";
import { newTagName, tagTypeChoices, tagRows, tagsFromRows, type TagRow } from "../tags";
import { Field, IconButton, TrashIcon, NumInput, Select } from "./Fields";

export function TagsEditor(props: { tags: unknown; types?: unknown; onChange: (tags: Record<string, string> | undefined) => void }) {
  const { t } = useT();
  const rows = tagRows(props.tags);
  const set = (next: TagRow[]) => props.onChange(tagsFromRows(next));
  const update = (i: number, patch: Partial<TagRow>) => set(rows.map((r, k) => (k === i ? { ...r, ...patch } : r)));
  return (
    <>
      {rows.map((r, i) => (
        <div className="row" key={i}>
          <Field label={t("form.tag")}>
            <input
              className="mono"
              defaultValue={r.name}
              key={r.name}
              onBlur={(e) => {
                const name = e.target.value.trim();
                if (name !== "" && name !== r.name && !rows.some((x) => x.name === name)) update(i, { name });
                else e.target.value = r.name;
              }}
            />
          </Field>
          <Select
            label={t("form.tagType")}
            value={r.type}
            options={tagTypeChoices(r.type, props.types).map((v) => ({ value: v, label: v }))}
            onChange={(v) => update(i, { type: v ?? "DINT" })}
          />
          <NumInput
            small
            label={t("form.tagSize")}
            value={r.size}
            placeholder={t("form.tagOne")}
            onChange={(v) => {
              const n = Number(v);
              update(i, { size: v === undefined || !Number.isInteger(n) || n < 1 ? undefined : n });
            }}
          />
          <IconButton title={t("form.remove")} onClick={() => set(rows.filter((_, k) => k !== i))}>
            <TrashIcon />
          </IconButton>
        </div>
      ))}
      <button type="button" className="add" onClick={() => set([...rows, { name: newTagName(rows), type: "DINT" }])}>
        + {t("form.addTag")}
      </button>
    </>
  );
}
