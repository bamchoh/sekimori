// One step of a scenario: what to send, faults for this step, what should come back.
import { useState } from "react";
import YAML from "yaml";
import { STATUSES, isWrite as isModbusWrite, stepKind, type Expect, type Request, type Step, type StepKind } from "../model";
import { useT } from "../i18n";
import { functionLabel, type ProtocolInfo } from "../protocols";
import { IconButton, TrashIcon, ListInput, NumInput, Select, TextInput } from "./Fields";
import { FaultList } from "./FaultList";

// A request the form has no fields for (a protocol whose request_form is "yaml"): its YAML.
function YamlRequest(props: { value: Request | undefined; onChange: (r: Request) => void }) {
  const { t } = useT();
  const text = props.value === undefined ? "" : YAML.stringify(props.value).trimEnd();
  const [error, setError] = useState("");
  return (
    <label className="field wide">
      <span>{t("form.requestYaml")}</span>
      <textarea
        className="mono"
        rows={Math.max(2, text.split("\n").length)}
        defaultValue={text}
        key={text}
        onBlur={(e) => {
          try {
            const v: unknown = YAML.parse(e.target.value);
            if (v === null || typeof v !== "object" || Array.isArray(v)) throw new Error(t("form.requestYamlMap"));
            setError("");
            props.onChange(v as Request);
          } catch (err) {
            setError((err as Error).message);
          }
        }}
      />
      {error && <span className="error-text">{error}</span>}
    </label>
  );
}

export function StepEditor(props: {
  step: Step;
  protocol: ProtocolInfo;
  index: number;
  count: number;
  hasServer: boolean;
  result?: { passed: boolean };
  onChange: (s: Step) => void;
  onMove: (delta: number) => void;
  onDuplicate: () => void;
  onRemove: () => void;
}) {
  const { t } = useT();
  const { step } = props;
  const kind = stepKind(step);
  const req: Request = step.request ?? {};
  const exp: Expect = step.expect ?? {};
  const setReq = (r: Request) => props.onChange({ ...step, request: r });
  const setExp = (e: Expect) => props.onChange({ ...step, expect: e });
  const modbusForm = props.protocol.request_form === "modbus";
  const isWrite = (fn: Request["function"]) => modbusForm && isModbusWrite(fn);
  const useRaw = modbusForm && req.raw !== undefined;
  const newRequest = (): Request => (modbusForm ? { function: "read_holding_registers", address: 0, count: 1 } : {});

  const setKind = (k: StepKind | undefined) => {
    if (k === "wait") props.onChange({ name: step.name, wait_ms: step.wait_ms ?? 100 });
    else if (k === "reconnect") props.onChange({ ...step, reconnect: true, request: step.request ?? newRequest() });
    else props.onChange({ ...step, reconnect: undefined, request: step.request ?? newRequest() });
  };

  const fn = req.function === undefined ? undefined : String(req.function);
  const single = fn === "write_single_register" || fn === "write_single_coil" || fn === "5" || fn === "6";

  return (
    <div className={"step" + (props.result ? (props.result.passed ? " pass" : " fail") : "")}>
      <div className="step-head">
        <span className="step-no">{props.index + 1}</span>
        <input
          className="step-name"
          value={step.name ?? ""}
          placeholder={t("result.step") + " " + (props.index + 1)}
          onChange={(e) => props.onChange({ ...step, name: e.target.value || undefined })}
        />
        <select value={kind} onChange={(e) => setKind(e.target.value as StepKind)} title={t("form.kind")}>
          <option value="request">{t("form.kind.request")}</option>
          <option value="wait">{t("form.kind.wait")}</option>
          <option value="reconnect">{t("form.kind.reconnect")}</option>
        </select>
        <IconButton title={t("form.moveUp")} onClick={() => props.onMove(-1)} disabled={props.index === 0}>
          ↑
        </IconButton>
        <IconButton title={t("form.moveDown")} onClick={() => props.onMove(1)} disabled={props.index === props.count - 1}>
          ↓
        </IconButton>
        <IconButton title={t("form.duplicate")} onClick={props.onDuplicate}>
          ⧉
        </IconButton>
        <IconButton title={t("form.remove")} onClick={props.onRemove}>
          <TrashIcon />
        </IconButton>
      </div>

      {kind === "wait" ? (
        <div className="row">
          <NumInput label={t("form.wait")} value={step.wait_ms} onChange={(v) => props.onChange({ ...step, wait_ms: v })} />
        </div>
      ) : (
        <>
          <div className="row">
            {modbusForm && (
              <label className="field check">
                <input
                  type="checkbox"
                  checked={useRaw}
                  onChange={(e) => setReq(e.target.checked ? { raw: "03 00 00 00 01" } : newRequest())}
                />
                <span>{t("form.useRaw")}</span>
              </label>
            )}
            {!modbusForm ? (
              <YamlRequest value={step.request} onChange={setReq} />
            ) : useRaw ? (
              <TextInput wide mono label={t("form.raw")} value={req.raw} onChange={(v) => setReq({ raw: v ?? "" })} />
            ) : (
              <>
                <Select
                  label={t("form.function")}
                  value={fn}
                  options={props.protocol.functions.map((f) => ({ value: f, label: functionLabel(props.protocol, f) }))}
                  onChange={(v) => setReq({ ...req, function: v })}
                />
                <NumInput label={t("form.address")} value={req.address} onChange={(v) => setReq({ ...req, address: v })} />
                {!isWrite(req.function) && <NumInput small label={t("form.count")} value={req.count} onChange={(v) => setReq({ ...req, count: v })} />}
                {isWrite(req.function) && single && (
                  <NumInput label={t("form.value")} value={req.value} onChange={(v) => setReq({ ...req, value: v, values: undefined })} />
                )}
                {isWrite(req.function) && !single && (
                  <ListInput label={t("form.values")} value={req.values} onChange={(v) => setReq({ ...req, values: v, value: undefined })} />
                )}
              </>
            )}
            <NumInput small label={t("form.repeat")} value={step.repeat} placeholder="1" onChange={(v) => props.onChange({ ...step, repeat: v })} />
          </div>

          {props.hasServer && (
            <details open={!!step.faults?.length}>
              <summary>
                {t("form.stepFaults")} {step.faults?.length ? `(${step.faults.length})` : ""}
              </summary>
              <FaultList faults={step.faults} protocol={props.protocol} onChange={(f) => props.onChange({ ...step, faults: f })} />
            </details>
          )}

          <div className="expect">
            <span className="expect-label">{t("form.expect")}</span>
            <div className="row">
              <Select
                label={t("form.status")}
                value={exp.status}
                options={STATUSES.map((s) => ({ value: s, label: t(`status.${s}`) }))}
                fallback="ok"
                onChange={(v) => setExp({ ...exp, status: v })}
              />
              {(exp.status === "exception" || exp.exception !== undefined) && (
                <NumInput small label={t("form.exception")} value={exp.exception} onChange={(v) => setExp({ ...exp, exception: v })} />
              )}
              {!isWrite(req.function) && (exp.status ?? "ok") === "ok" && (
                <ListInput label={t("form.expectValues")} value={exp.values} onChange={(v) => setExp({ ...exp, values: v })} />
              )}
              <NumInput small label={t("form.minMs")} value={exp.min_ms} onChange={(v) => setExp({ ...exp, min_ms: v })} />
              <NumInput small label={t("form.maxMs")} value={exp.max_ms} onChange={(v) => setExp({ ...exp, max_ms: v })} />
            </div>
          </div>
        </>
      )}
    </div>
  );
}
