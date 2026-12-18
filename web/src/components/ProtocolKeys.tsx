// A protocol's own keys as fields. The protocol says which keys get a field, of which kind, with
// which choices (GET /api/protocols: client_fields / server_fields), so a key's choices belong to
// its protocol: Memory Link's `frame` is Ethernet or serial, SLMP's is 3E or 4E. Keys without a
// field (lists and maps) are written in the YAML, apart from tags and types, which have their own editors.
import type { KeyField } from "../protocols";
import type { Scalar } from "../model";
import { NumInput, Select, TextInput } from "./Fields";

// The keys a form shows itself: the fields, tags (TagsEditor) and types (StructsEditor).
export function shownKeys(fields: KeyField[]): Set<string> {
  return new Set([...fields.map((f) => f.name), "tags", "types"]);
}

// A switch's state from what the YAML holds: true / false, or "on" / "off" as some protocols also read.
export function switchState(value: unknown, on: boolean): boolean {
  if (value === true || value === "true" || value === "on") return true;
  if (value === false || value === "false" || value === "off") return false;
  return on;
}

export function KeyFields(props: {
  fields: KeyField[];
  values: Record<string, unknown>;
  onChange: (key: string, value: Scalar | boolean | undefined) => void;
}) {
  return (
    <>
      {props.fields.map((f) => {
        const value = props.values[f.name];
        switch (f.kind) {
          case "choice":
            return (
              <Select
                key={f.name}
                label={f.label}
                value={value === undefined ? undefined : String(value)}
                options={f.choices}
                fallback={f.choices[0]?.value}
                onChange={(v) => props.onChange(f.name, v)}
              />
            );
          case "switch": {
            const checked = switchState(value, f.on);
            return (
              <label className="field check" key={f.name}>
                <input
                  type="checkbox"
                  checked={checked}
                  // Back to the default: leave the key out.
                  onChange={(e) => props.onChange(f.name, e.target.checked === f.on ? undefined : e.target.checked)}
                />
                <span>{f.label}</span>
              </label>
            );
          }
          case "text":
            return (
              <TextInput
                key={f.name}
                label={f.label}
                value={value === undefined ? undefined : String(value)}
                placeholder={f.hint}
                onChange={(v) => props.onChange(f.name, v)}
              />
            );
          default:
            return (
              <NumInput
                key={f.name}
                small
                label={f.label}
                value={value as Scalar | undefined}
                placeholder={f.hint}
                onChange={(v) => props.onChange(f.name, v)}
              />
            );
        }
      })}
    </>
  );
}
