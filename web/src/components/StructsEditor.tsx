// A tag protocol's structures (EtherNet/IP `types:`): one card each, with its name and a grid of
// members (name, type, array elements). A member's type can be a built-in type or a structure
// above it. Renaming a structure renames it in the members and tags that use it.
import { useT } from "../i18n";
import { memberProblem, memberTypeChoices, moveItem, newMemberName, newStructName, renameStruct, structNameFree, structRows, typesFromRows, type StructRow } from "../structs";
import type { TagRow } from "../tags";
import { CardHead, IconButton, RemoveButton, TrashIcon } from "./Fields";

export function StructsEditor(props: { types: unknown; tags: unknown; onChange: (types: Record<string, Record<string, string>> | undefined, tags: unknown) => void }) {
  const { t } = useT();
  const rows = structRows(props.types);
  const set = (next: StructRow[], tags: unknown = props.tags) => props.onChange(typesFromRows(next), tags);
  const setMembers = (i: number, members: TagRow[]) => set(rows.map((s, k) => (k === i ? { ...s, members } : s)));
  return (
    <>
      {rows.map((s, i) => {
        const update = (j: number, patch: Partial<TagRow>) => setMembers(i, s.members.map((m, k) => (k === j ? { ...m, ...patch } : m)));
        return (
          <div className="struct" key={i}>
            <CardHead title={t("form.struct", s.name)}>
              <span className="struct-actions">
                <IconButton title={t("form.moveUp")} onClick={() => set(moveItem(rows, i, -1))} disabled={i === 0}>
                  ↑
                </IconButton>
                <IconButton title={t("form.moveDown")} onClick={() => set(moveItem(rows, i, 1))} disabled={i === rows.length - 1}>
                  ↓
                </IconButton>
                <RemoveButton label={t("form.remove")} title={t("form.removeStruct", s.name)} onClick={() => set(rows.filter((_, k) => k !== i))} />
              </span>
            </CardHead>
            <label className="field">
              <span>{t("form.structName")}</span>
              <input
                className="mono"
                aria-label={t("form.structName")}
                defaultValue={s.name}
                key={s.name}
                onBlur={(e) => {
                  const name = e.target.value.trim();
                  if (name !== s.name && structNameFree(name, rows)) {
                    const r = renameStruct(rows, props.tags, s.name, name);
                    set(r.rows, r.tags);
                  } else e.target.value = s.name;
                }}
                onKeyDown={(e) => e.key === "Enter" && (e.target as HTMLInputElement).blur()}
              />
            </label>
            {s.members.length > 0 && (
              <table className="grid tag-grid">
                <thead>
                  <tr>
                    <th>{t("form.member")}</th>
                    <th>{t("form.tagType")}</th>
                    <th>{t("form.tagSize")}</th>
                    <th />
                  </tr>
                </thead>
                <tbody>
                  {s.members.map((m, j) => (
                    <tr key={j}>
                      <td className="tag-name">
                        <input
                          className="mono"
                          aria-label={t("form.member")}
                          defaultValue={m.name}
                          key={m.name}
                          onBlur={(e) => {
                            const name = e.target.value.trim();
                            if (name !== "" && name !== m.name && !s.members.some((x) => x.name === name)) update(j, { name });
                            else e.target.value = m.name;
                          }}
                          onKeyDown={(e) => e.key === "Enter" && (e.target as HTMLInputElement).blur()}
                        />
                      </td>
                      <td>
                        <select aria-label={t("form.tagType")} value={m.type} onChange={(e) => update(j, { type: e.target.value || "DINT" })}>
                          {memberTypeChoices(m.type, rows, i).map((v) => (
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
                          defaultValue={m.size === undefined ? "" : String(m.size)}
                          key={`${m.name}:${m.size ?? ""}`}
                          placeholder={t("form.tagOne")}
                          onBlur={(e) => {
                            const v = e.target.value.trim();
                            const n = Number(v);
                            const size = v === "" || !Number.isInteger(n) || n < 1 ? undefined : n;
                            if (size !== m.size) update(j, { size });
                            else e.target.value = size === undefined ? "" : String(size);
                          }}
                          onKeyDown={(e) => e.key === "Enter" && (e.target as HTMLInputElement).blur()}
                        />
                        {memberProblem(m) === "boolArray" && <div className="error-text small">{t("form.boolArrayInStruct")}</div>}
                      </td>
                      <td className="actions">
                        <IconButton title={t("form.moveUp")} onClick={() => setMembers(i, moveItem(s.members, j, -1))} disabled={j === 0}>
                          ↑
                        </IconButton>
                        <IconButton title={t("form.moveDown")} onClick={() => setMembers(i, moveItem(s.members, j, 1))} disabled={j === s.members.length - 1}>
                          ↓
                        </IconButton>
                        <IconButton title={t("form.remove")} onClick={() => setMembers(i, s.members.filter((_, k) => k !== j))}>
                          <TrashIcon />
                        </IconButton>
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            )}
            <button type="button" className="add" onClick={() => setMembers(i, [...s.members, { name: newMemberName(s.members), type: "DINT" }])}>
              + {t("form.addMember")}
            </button>
          </div>
        );
      })}
      <button type="button" className="add" onClick={() => set([...rows, { name: newStructName(rows), members: [{ name: "Member1", type: "DINT" }] }])}>
        + {t("form.addStruct")}
      </button>
    </>
  );
}
