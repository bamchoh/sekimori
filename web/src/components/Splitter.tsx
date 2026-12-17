// A border between two panes that can be dragged (or moved with the arrow keys) to resize them.
import { useRef } from "react";

export function Splitter(props: {
  className: string;
  vertical: boolean; // a vertical line: drags left / right
  label: string;
  value: number; // the size it controls, for aria-valuenow
  onMove: (delta: number) => void; // pixels right / down since the last call
  onReset: () => void;
  onDone?: () => void;
}) {
  const last = useRef<number | null>(null);
  const pos = (e: React.PointerEvent) => (props.vertical ? e.clientX : e.clientY);
  return (
    <div
      className={"splitter " + (props.vertical ? "splitter-v " : "splitter-h ") + props.className}
      role="separator"
      aria-orientation={props.vertical ? "vertical" : "horizontal"}
      aria-label={props.label}
      aria-valuenow={Math.round(props.value)}
      title={props.label}
      tabIndex={0}
      onPointerDown={(e) => {
        if (e.button !== 0) return;
        e.preventDefault();
        e.currentTarget.setPointerCapture(e.pointerId);
        last.current = pos(e);
        document.body.classList.add(props.vertical ? "resizing-v" : "resizing-h");
      }}
      onPointerMove={(e) => {
        if (last.current === null) return;
        const p = pos(e);
        if (p !== last.current) props.onMove(p - last.current);
        last.current = p;
      }}
      onPointerUp={(e) => {
        if (last.current === null) return;
        last.current = null;
        e.currentTarget.releasePointerCapture(e.pointerId);
        document.body.classList.remove("resizing-v", "resizing-h");
        props.onDone?.();
      }}
      onDoubleClick={() => {
        props.onReset();
        props.onDone?.();
      }}
      onKeyDown={(e) => {
        const step = e.shiftKey ? 50 : 10;
        const keys: Record<string, number> = props.vertical ? { ArrowLeft: -step, ArrowRight: step } : { ArrowUp: -step, ArrowDown: step };
        if (keys[e.key] === undefined) return;
        e.preventDefault();
        props.onMove(keys[e.key]);
        props.onDone?.();
      }}
    />
  );
}
