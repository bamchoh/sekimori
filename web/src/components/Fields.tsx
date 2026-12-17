// Small labelled inputs used by the forms.
import type { ReactNode } from "react";
import { fromList, fromScalar, toList, toScalar, type Scalar } from "../model";

export function Field({ label, children, wide }: { label: string; children: ReactNode; wide?: boolean }) {
  return (
    <label className={wide ? "field wide" : "field"}>
      <span>{label}</span>
      {children}
    </label>
  );
}

export function TextInput(props: {
  label: string;
  value: string | undefined;
  onChange: (v: string | undefined) => void;
  placeholder?: string;
  wide?: boolean;
  mono?: boolean;
}) {
  return (
    <Field label={props.label} wide={props.wide}>
      <input
        type="text"
        className={props.mono ? "mono" : undefined}
        value={props.value ?? ""}
        placeholder={props.placeholder}
        onChange={(e) => props.onChange(e.target.value === "" ? undefined : e.target.value)}
      />
    </Field>
  );
}

// A number, or text the server will check (hex "0x10" is fine).
export function NumInput(props: {
  label: string;
  value: Scalar | undefined;
  onChange: (v: Scalar | undefined) => void;
  placeholder?: string;
  small?: boolean;
}) {
  return (
    <Field label={props.label}>
      <input
        type="text"
        inputMode="numeric"
        className={props.small ? "num small" : "num"}
        value={fromScalar(props.value)}
        placeholder={props.placeholder}
        onChange={(e) => props.onChange(toScalar(e.target.value))}
      />
    </Field>
  );
}

export function ListInput(props: {
  label: string;
  value: Scalar | Scalar[] | undefined;
  onChange: (v: Scalar[] | undefined) => void;
  placeholder?: string;
}) {
  return (
    <Field label={props.label} wide>
      <input
        type="text"
        className="mono"
        defaultValue={fromList(props.value)}
        key={fromList(props.value)}
        placeholder={props.placeholder}
        onBlur={(e) => props.onChange(toList(e.target.value))}
      />
    </Field>
  );
}

export function Select<V extends string>(props: {
  label: string;
  value: V | undefined;
  options: { value: V; label: string }[];
  onChange: (v: V | undefined) => void;
  // An extra first choice that leaves the key out ("(any)").
  empty?: string;
  // The option the program uses when the key is left out: shown as chosen, with no extra choice.
  fallback?: V;
}) {
  return (
    <Field label={props.label}>
      <select
        value={props.value ?? props.fallback ?? ""}
        onChange={(e) => props.onChange(e.target.value === "" ? undefined : (e.target.value as V))}
      >
        {props.empty !== undefined && <option value="">{props.empty}</option>}
        {props.options.map((o) => (
          <option key={o.value} value={o.value}>
            {o.label}
          </option>
        ))}
      </select>
    </Field>
  );
}

export function IconButton(props: { title: string; onClick: () => void; children: ReactNode; disabled?: boolean }) {
  return (
    <button type="button" className="icon" title={props.title} aria-label={props.title} onClick={props.onClick} disabled={props.disabled}>
      {props.children}
    </button>
  );
}

// A trash can, for buttons that remove something.
export function TrashIcon() {
  return (
    <svg className="trash" width="14" height="14" viewBox="0 0 16 16" aria-hidden="true">
      <path
        fill="currentColor"
        d="M6 1h4a1 1 0 0 1 1 1v1h3a.75.75 0 0 1 0 1.5h-.6l-.8 9.6A1.5 1.5 0 0 1 11.1 15H4.9a1.5 1.5 0 0 1-1.5-1.4L2.6 4.5H2A.75.75 0 0 1 2 3h3V2a1 1 0 0 1 1-1Zm.5 2h3v-.5h-3V3ZM4.1 4.5l.8 9h6.2l.8-9H4.1Zm2.15 1.75a.75.75 0 0 1 .75.7l.25 5a.75.75 0 1 1-1.5.1l-.25-5a.75.75 0 0 1 .75-.8Zm3.5 0a.75.75 0 0 1 .75.8l-.25 5a.75.75 0 1 1-1.5-.1l.25-5a.75.75 0 0 1 .75-.7Z"
      />
    </svg>
  );
}

// Removes a whole card (a fault, a changing value): the icon with a word, so it reads as
// "remove this", not "clear a field". title says what goes ("Remove fault 2").
export function RemoveButton(props: { label: string; title: string; onClick: () => void }) {
  return (
    <button type="button" className="remove" title={props.title} aria-label={props.title} onClick={props.onClick}>
      <TrashIcon />
      <span>{props.label}</span>
    </button>
  );
}

// A card's top line: its name on the left, the remove button on the right.
export function CardHead(props: { title: string; children: ReactNode }) {
  return (
    <div className="card-head">
      <span className="card-title">{props.title}</span>
      {props.children}
    </div>
  );
}
