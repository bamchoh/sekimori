// The YAML as text, with line numbers. The line an error names ("line 3: ..." / "3 行目: ...")
// is marked in the gutter.
import { useRef } from "react";

// The line number an error message starts with, if any.
export function errorLine(message: string | undefined): number | undefined {
  if (!message) return undefined;
  const m = /^(?:line (\d+):|(\d+) 行目:)/.exec(message);
  const n = m ? Number(m[1] ?? m[2]) : NaN;
  return Number.isInteger(n) && n > 0 ? n : undefined;
}

export function YamlEditor(props: { value: string; onChange: (v: string) => void; errorLine?: number }) {
  const gutter = useRef<HTMLDivElement>(null);
  const lines = props.value.split("\n").length;
  return (
    <div className="yaml-editor">
      <div className="yaml-gutter mono" ref={gutter} aria-hidden="true">
        {Array.from({ length: lines }, (_, i) => (
          <div key={i} className={i + 1 === props.errorLine ? "error-line" : undefined}>
            {i + 1}
          </div>
        ))}
      </div>
      <textarea
        className="yaml mono"
        spellCheck={false}
        wrap="off"
        value={props.value}
        onChange={(e) => props.onChange(e.target.value)}
        onScroll={(e) => {
          if (gutter.current) gutter.current.scrollTop = e.currentTarget.scrollTop;
        }}
        aria-label="YAML"
      />
    </div>
  );
}
