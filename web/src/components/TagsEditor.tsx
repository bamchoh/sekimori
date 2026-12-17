// A tag protocol's tags (EtherNet/IP: `tags: { Speed: REAL, Counts: "DINT[10]" }`), as a grid:
// one header line, then one row per tag.
// Structures (`types:`) are written in the YAML; their names are offered as tag types here.
import { useT } from "../i18n";
import { newTagName, tagTypeChoices, tagRows, tagsFromRows, type TagRow } from "../tags";
import { IconButton, TrashIcon } from "./Fields";

export function TagsEditor(props: { tags: unknown; types?: unknown; onChange: (tags: Record<string, string> | undefined) => void }) {
  const { t } = useT();
  const rows = tagRows(props.tags);
  const set = (next: TagRow[]) => props.onChange(tagsFromRows(next));
  const update = (i: number, patch: Partial<TagRow>) => set(rows.map((r, k) => (k === i ? { ...r, ...patch } : r)));
  return (
    <>
      {rows.length > 0 && (
        <table className="grid tag-grid">
          <thead>
            <tr>
              <th>{t("form.tag")}</th>
              <th>{t("form.tagType")}</th>
              <th>{t("form.tagSize")}</th>
              <th />
            </tr>
          </thead>
          <tbody>
            {rows.map((r, i) => (
              <tr key={i}>
                <td className="tag-name">
                  <input
                    className="mono"
                    aria-label={t("form.tag")}
                    defaultValue={r.name}
                    key={r.name}
                    onBlur={(e) => {
                      const name = e.target.value.trim();
                      if (name !== "" && name !== r.name && !rows.some((x) => x.name === name)) update(i, { name });
                      else e.target.value = r.name;
                    }}
                  />
                </td>
                <td>
                  <select aria-label={t("form.tagType")} value={r.type} onChange={(e) => update(i, { type: e.target.value || "DINT" })}>
                    {tagTypeChoices(r.type, props.types).map((v) => (
                      <option key={v} value={v}>
                        {v}
                      </option>
                    ))}
                  </select>
                </td>
                <td>
                  <input
                    type="text"
                    inputMode="numeric"
                    className="num small"
                    aria-label={t("form.tagSize")}
                    defaultValue={r.size === undefined ? "" : String(r.size)}
                    key={`${r.name}:${r.size ?? ""}`}
                    placeholder={t("form.tagOne")}
                    onBlur={(e) => {
                      const v = e.target.value.trim();
                      const n = Number(v);
                      const size = v === "" || !Number.isInteger(n) || n < 1 ? undefined : n;
                      if (size !== r.size) update(i, { size });
                      else e.target.value = size === undefined ? "" : String(size);
                    }}
                    onKeyDown={(e) => e.key === "Enter" && (e.target as HTMLInputElement).blur()}
                  />
                </td>
                <td className="actions">
                  <IconButton title={t("form.remove")} onClick={() => set(rows.filter((_, k) => k !== i))}>
                    <TrashIcon />
                  </IconButton>
                </td>
              </tr>
            ))}
          </tbody>
        </table>
      )}
      <button type="button" className="add" onClick={() => set([...rows, { name: newTagName(rows), type: "DINT" }])}>
        + {t("form.addTag")}
      </button>
    </>
  );
}
