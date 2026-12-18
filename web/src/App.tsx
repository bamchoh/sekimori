// The whole page: files on the left, the scenario editor in the middle,
// results and the built-in server on the right, the log at the bottom.
import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import YAML from "yaml";
import { api, connectEvents, setApiLang, type Event, type FileInfo, type LogEntry, type ServerState, type Status } from "./api";
import { initialLang, LangContext, translate, type Key, type Lang } from "./i18n";
import { clampSizes, DEFAULT_SIZES, loadFolded, loadSizes, saveFolded, saveSizes, type Folded, type PaneSizes } from "./layout";
import { Splitter } from "./components/Splitter";
import { clean, fromYaml, hasComments, isServerFile, NEW_SCENARIO, NEW_SERVER, sameFaults, toYaml, type Fault, type Scenario, type ServerConfig } from "./model";
import { ScenarioForm } from "./components/ScenarioForm";
import { ResultView, type RunView } from "./components/ResultView";
import { LogView } from "./components/LogView";
import { groupFiles, suggestPath } from "./fileList";
import { YamlEditor, errorLine } from "./components/YamlEditor";
import { ServerPanel } from "./components/ServerPanel";
import { KNOWN_PROTOCOLS, ProtocolsContext, type ProtocolInfo } from "./protocols";
import { ServerFileForm } from "./components/ServerFileForm";
import { setSetting } from "./uiState";

const LOG_LIMIT = 3000;

interface Message {
  text: string;
  error?: boolean;
}

export default function App() {
  const [lang, setLang] = useState<Lang>(initialLang);
  setApiLang(lang);
  const t = useCallback((key: Key, ...args: (string | number)[]) => translate(lang, key, ...args), [lang]);
  const ctx = useMemo(() => ({ lang, t }), [lang, t]);

  const [status, setStatus] = useState<Status | null>(null);
  const [reachable, setReachable] = useState(true);
  const [live, setLive] = useState(false);
  const [files, setFiles] = useState<FileInfo[]>([]);
  const [filesError, setFilesError] = useState("");

  // The tool is mostly used as a server: it opens on a new server file.
  const initialText = useMemo(() => toYaml(NEW_SERVER), []);
  const [path, setPath] = useState(() => suggestPath("server", NEW_SERVER.protocol, []));
  // Which editor content started the running server: its settings and faults are then
  // changed from here ("Restart with the changes", "Apply to the running server").
  const docId = useRef(0);
  const [serverDoc, setServerDoc] = useState<{ id: number; path: string } | null>(null);
  // In a scenario the running server is folded (the scenario has its own test server).
  const [serverFolded, setServerFolded] = useState(false);
  const [text, setText] = useState(initialText);
  const [savedText, setSavedText] = useState(initialText);
  const [mode, setMode] = useState<"form" | "yaml">("form");
  const [scenario, setScenario] = useState<Scenario>(NEW_SCENARIO);
  const [serverFile, setServerFile] = useState<ServerConfig | null>(NEW_SERVER);
  const [message, setMessage] = useState<Message | null>(null);

  const [run, setRun] = useState<RunView | null>(null);
  const runId = useRef<number | null>(null);
  const [server, setServer] = useState<ServerState | null>(null);
  const [protocols, setProtocols] = useState<ProtocolInfo[]>(KNOWN_PROTOCOLS);
  const [log, setLog] = useState<LogEntry[]>([]);
  const lastSeq = useRef(0);

  const dirty = text !== savedText;
  const say = (text: string, error?: boolean) => setMessage({ text, error });

  const changeLang = (l: Lang) => {
    setSetting("sekimori.lang", l);
    setApiLang(l);
    setLang(l);
    document.documentElement.lang = l;
    setMessage(null);
  };

  const loadFiles = useCallback(async () => {
    try {
      setFiles((await api.files()).files);
      setFilesError("");
    } catch (e) {
      setFilesError((e as Error).message);
    }
  }, []);

  const addLog = useCallback((entries: LogEntry[]) => {
    const fresh = entries.filter((e) => e.seq > lastSeq.current);
    if (!fresh.length) return;
    lastSeq.current = fresh[fresh.length - 1].seq;
    setLog((old) => {
      const next = old.concat(fresh);
      return next.length > LOG_LIMIT ? next.slice(next.length - LOG_LIMIT) : next;
    });
  }, []);

  // Status, files, server state and the log once at start.
  useEffect(() => {
    api
      .status()
      .then((s) => {
        setStatus(s);
        setReachable(true);
      })
      .catch(() => setReachable(false));
    loadFiles();
    api.server().then(setServer).catch(() => {});
    api.log(0).then((r) => addLog(r.entries)).catch(() => {});
  }, [loadFiles, addLog]);

  // The protocols' field labels come in the language asked for: ask again when it changes.
  useEffect(() => {
    api
      .protocols()
      .then((list) => list.length && setProtocols(list))
      .catch(() => {});
  }, [lang]);

  // Live events. When the socket is down, poll instead.
  useEffect(() => {
    const onEvent = (e: Event) => {
      if (e.type === "log") addLog([e.entry]);
      else if (e.type === "run_started") {
        if (runId.current === null) runId.current = e.run;
        if (runId.current === e.run) setRun((r) => (r ? { ...r, name: e.name, total: e.steps } : r));
      } else if (e.type === "step" && e.run === runId.current) {
        setRun((r) => (r ? { ...r, steps: [...r.steps, e.step] } : r));
      } else if (e.type === "hello") {
        api.log(lastSeq.current).then((r) => addLog(r.entries)).catch(() => {});
      }
    };
    return connectEvents(onEvent, setLive);
  }, [addLog]);

  useEffect(() => {
    const timer = setInterval(
      () => {
        api.server().then(setServer).catch(() => {});
        api
          .status()
          .then(() => setReachable(true))
          .catch(() => setReachable(false));
        if (!live) api.log(lastSeq.current).then((r) => addLog(r.entries)).catch(() => {});
      },
      live ? 3000 : 1000,
    );
    return () => clearInterval(timer);
  }, [live, addLog]);

  useEffect(() => {
    const warn = (e: BeforeUnloadEvent) => {
      if (dirty) e.preventDefault();
    };
    window.addEventListener("beforeunload", warn);
    return () => window.removeEventListener("beforeunload", warn);
  }, [dirty]);

  // Loads new content into the editor (the form follows when it can read it).
  const load = (content: string, newPath: string, saved: boolean) => {
    setText(content);
    setSavedText(saved ? content : "\u0000");
    setPath(newPath);
    setRun(null);
    docId.current++;
    let server = false;
    try {
      server = isServerFile(fromYaml(content));
    } catch {
      // read again below
    }
    setServerFolded(!server);
    if (!server) fold("results", false);
    try {
      readForm(content);
    } catch {
      setMode("yaml");
    }
  };

  // Puts YAML into the form state; throws when it cannot be read.
  const readForm = (content: string) => {
    const v = fromYaml(content);
    if (isServerFile(v)) setServerFile(v as ServerConfig);
    else {
      setServerFile(null);
      setScenario(v);
    }
  };

  // A server file is started, not run: 実行 is hidden and "Start as server" is the main button.
  const serverText = useMemo(() => {
    try {
      return isServerFile(fromYaml(text));
    } catch {
      return false;
    }
  }, [text]);

  const confirmDiscard = () => !dirty || window.confirm(t("editor.discard"));

  const openFile = async (p: string) => {
    if (!confirmDiscard()) return;
    try {
      load(await api.read(p), p, true);
      say(t("msg.opened", p));
    } catch (e) {
      say(t("msg.cannotOpen", p, (e as Error).message), true);
    }
  };

  const newFile = (server: boolean) => {
    if (!confirmDiscard()) return;
    const content = toYaml(server ? NEW_SERVER : NEW_SCENARIO);
    load(content, suggestPath(server ? "server" : "scenario", NEW_SERVER.protocol, files), false);
    setSavedText(content);
    setMode("form");
    say(t(server ? "msg.newServer" : "msg.newScenario"));
  };

  const fileInput = useRef<HTMLInputElement>(null);
  const openLocal = async (file: File | undefined) => {
    if (!file || !confirmDiscard()) return;
    load(await file.text(), file.name, false);
    say(t("msg.openedLocal", file.name));
  };

  const save = async () => {
    const p = path.trim();
    if (!p) {
      say(t("msg.needPath"), true);
      return;
    }
    try {
      await api.save(p, text);
      setSavedText(text);
      setPath(p);
      say(t("msg.saved", p));
      loadFiles();
    } catch (e) {
      say(t("msg.cannotSave", (e as Error).message), true);
    }
  };

  const download = async () => {
    const name = path.trim().split("/").pop() || "scenario.yaml";
    // In the WebView2 window, ask where to save (a plain download would go to Downloads unasked).
    const picker = (window as unknown as { showSaveFilePicker?: (o: object) => Promise<FileSystemFileHandle> })
      .showSaveFilePicker;
    if (picker) {
      try {
        const handle = await picker({
          suggestedName: name,
          types: [{ description: "YAML", accept: { "text/yaml": [".yaml", ".yml"] } }],
        });
        const w = await handle.createWritable();
        await w.write(text);
        await w.close();
        say(t("msg.savedLocal", handle.name));
      } catch (e) {
        if ((e as Error).name !== "AbortError") say(t("msg.cannotSave", (e as Error).message), true);
      }
      return;
    }
    const url = URL.createObjectURL(new Blob([text], { type: "text/yaml" }));
    const a = document.createElement("a");
    a.href = url;
    a.download = name;
    a.click();
    URL.revokeObjectURL(url);
  };

  const remove = async (p: string) => {
    if (!window.confirm(t("files.deleteConfirm", p))) return;
    try {
      await api.remove(p);
      loadFiles();
    } catch (e) {
      say((e as Error).message, true);
    }
  };

  const runScenario = async () => {
    fold("results", false);
    runId.current = null;
    setRun({ name: scenario.name ?? "", running: true, total: scenario.steps?.length ?? 0, steps: [] });
    say(t("msg.running"));
    try {
      const r = await api.run(text);
      runId.current = r.run;
      setRun({ name: r.name, running: false, total: r.summary.steps, passed: r.passed, error: r.error, elapsed_ms: r.elapsed_ms, steps: r.steps });
      say(r.passed ? t("msg.passed") : r.error || t("msg.failed"), !r.passed);
    } catch (e) {
      setRun((old) => (old ? { ...old, running: false, passed: false, error: (e as Error).message } : old));
      say((e as Error).message, true);
    }
  };

  const cancel = () => api.cancel().catch(() => {});

  // The running server was started from what is in the editor (not another file).
  // (the same editor content, or the same file opened again).
  const ownServer = !!server?.running && !!serverDoc && (serverDoc.id === docId.current || (serverDoc.path !== "" && serverDoc.path === path.trim()));
  const liveFaults = (server?.faults ?? []) as unknown as Fault[];
  const applyFaults = async () => {
    try {
      const faults = clean(serverFile?.faults ?? []);
      setServer(await api.setFaults(YAML.stringify({ faults })));
      say(t("msg.faultsApplied", faults.length));
    } catch (e) {
      say(t("msg.cannotApply", (e as Error).message), true);
    }
  };
  const liveApply =
    ownServer && serverFile ? (
      sameFaults(serverFile.faults, liveFaults) ? (
        <p className="live-apply muted">{t("fault.liveSame")}</p>
      ) : (
        <div className="live-apply">
          <span>{t("fault.liveDiffers")}</span>
          <button type="button" className="primary" onClick={applyFaults}>
            {t("fault.applyLive")}
          </button>
        </div>
      )
    ) : null;

  const startServer = async () => {
    try {
      const s = await api.startServer(text);
      setServer(s);
      setServerDoc({ id: docId.current, path: path.trim() });
      say(t("msg.serverStarted", `${s.title ?? s.protocol} ${s.listen}`));
    } catch (e) {
      say(t("msg.cannotStartServer", (e as Error).message), true);
    }
  };

  const switchMode = (m: "form" | "yaml") => {
    if (m === mode) return;
    if (m === "form") {
      try {
        readForm(text);
      } catch (e) {
        say(t("editor.cannotForm", (e as Error).message), true);
        return;
      }
      if (hasComments(text)) say(t("editor.commentsLost"));
    }
    setMode(m);
  };

  const editForm = (s: Scenario) => {
    setScenario(s);
    setText(toYaml(s));
  };
  const editServerFile = (s: ServerConfig) => {
    setServerFile(s);
    setText(toYaml(s));
  };

  const running = run?.running ?? false;

  // Pane sizes: the borders between panes can be dragged; kept between runs.
  const [paneSizes, setPaneSizes] = useState<PaneSizes>(loadSizes);
  const [windowSize, setWindowSize] = useState({ w: window.innerWidth, h: window.innerHeight });
  useEffect(() => {
    const onResize = () => setWindowSize({ w: window.innerWidth, h: window.innerHeight });
    window.addEventListener("resize", onResize);
    return () => window.removeEventListener("resize", onResize);
  }, []);
  const sizes = clampSizes(paneSizes, windowSize.w, windowSize.h);
  // A move starts from the clamped size, so a drag answers at once even after a limit.
  const resize = (key: keyof PaneSizes, delta: number) =>
    setPaneSizes((old) => {
      const now = clampSizes(old, windowSize.w, windowSize.h);
      return { ...now, [key]: now[key] + delta };
    });
  const resetSize = (key: keyof PaneSizes) => setPaneSizes((old) => ({ ...old, [key]: DEFAULT_SIZES[key] }));
  const sizesRef = useRef(paneSizes);
  sizesRef.current = paneSizes;
  const keepSizes = () => setTimeout(() => saveSizes(sizesRef.current), 0);
  // The file list and the log can be folded to a strip.
  const [folded, setFolded] = useState<Folded>(loadFolded);
  const [fileFilter, setFileFilter] = useState("");
  const fold = (key: keyof Folded, value: boolean) =>
    setFolded((old) => {
      const next = { ...old, [key]: value };
      saveFolded(next);
      return next;
    });
  const appStyle = {
    "--files-w": folded.files ? "34px" : `${sizes.files}px`,
    "--side-w": `${sizes.side}px`,
    "--bottom-h": folded.log ? "auto" : `${sizes.bottom}px`,
    "--server-h": `${sizes.server}px`,
  } as React.CSSProperties;

  return (
    <LangContext.Provider value={ctx}>
      <ProtocolsContext.Provider value={protocols}>
      <div className="app" style={appStyle}>
        <header>
          <h1>
            sekimori <span className="muted">{status?.version}</span>
          </h1>
          {status && (
            <span className="muted workspace" title={status.workspace}>
              {t("app.workspace")}: {status.workspace}
            </span>
          )}
          {!reachable && <span className="badge err">{t("app.disconnected")}</span>}
          {reachable && !live && <span className="badge">● {t("app.offline")}</span>}
          <div className="lang" role="group" aria-label="Language">
            <button type="button" className={lang === "ja" ? "selected" : ""} onClick={() => changeLang("ja")}>
              日本語
            </button>
            <button type="button" className={lang === "en" ? "selected" : ""} onClick={() => changeLang("en")}>
              English
            </button>
          </div>
        </header>

        {folded.files ? (
          <aside className="files folded">
            <button type="button" className="unfold" title={t("layout.showFiles")} aria-label={t("layout.showFiles")} onClick={() => fold("files", false)}>
              <span aria-hidden="true">»</span>
              <span className="unfold-label">{t("files.title")}</span>
            </button>
          </aside>
        ) : (
        <aside className="files">
          <div className="panel-head">
            <h2>{t("files.title")}</h2>
            <button type="button" className="icon" title={t("files.refresh")} aria-label={t("files.refresh")} onClick={loadFiles}>
              ⟳
            </button>
            <button type="button" className="icon" title={t("layout.hideFiles")} aria-label={t("layout.hideFiles")} onClick={() => fold("files", true)}>
              «
            </button>
          </div>
          <div className="file-actions">
            <button type="button" onClick={() => newFile(true)}>
              {t("files.newServer")}
            </button>
            <button type="button" onClick={() => newFile(false)}>
              {t("files.new")}
            </button>
            <button type="button" title={t("files.openLocalTitle")} onClick={() => fileInput.current?.click()}>
              {t("files.openLocal")}
            </button>
            <input
              ref={fileInput}
              type="file"
              accept=".yaml,.yml,text/yaml,text/plain"
              hidden
              onChange={(e) => {
                openLocal(e.target.files?.[0]);
                e.target.value = "";
              }}
            />
          </div>
          {filesError && <p className="error-text">{t("files.cannotList", filesError)}</p>}
          {files.length === 0 && !filesError && <p className="guide">{t("files.guide")}</p>}
          {files.length > 0 && (
            <div className="file-filter">
              <input type="search" value={fileFilter} placeholder={t("files.filter")} aria-label={t("files.filter")} onChange={(e) => setFileFilter(e.target.value)} />
            </div>
          )}
          {groupFiles(files, fileFilter).map((g) => (
            <div key={g.kind} className="file-group">
              <h3>{t(g.kind === "server" ? "files.servers" : g.kind === "scenario" ? "files.scenarios" : "files.others")}</h3>
              <ul>
                {g.files.map((f) => (
                  <li key={f.path} className={f.path === path ? "current" : ""}>
                    <button type="button" className="file" onClick={() => openFile(f.path)} title={f.path}>
                      {f.path}
                    </button>
                    <button type="button" className="icon" title={t("files.delete")} aria-label={t("files.delete") + " " + f.path} onClick={() => remove(f.path)}>
                      ✕
                    </button>
                  </li>
                ))}
              </ul>
            </div>
          ))}
          {files.length > 0 && groupFiles(files, fileFilter).length === 0 && <p className="muted pad">{t("files.noMatch")}</p>}
        </aside>
        )}

        <main className="editor">
          <div className="toolbar">
            <div className="toolbar-row">
              <input
                className="path mono"
                value={path}
                placeholder={t("editor.pathPlaceholder")}
                onChange={(e) => setPath(e.target.value)}
                aria-label={t("editor.pathPlaceholder")}
              />
              {dirty && (
                <span className="dirty" title={t("editor.unsaved")}>
                  ●
                </span>
              )}
              <button type="button" onClick={save}>
                {t("editor.save")}
              </button>
              <button type="button" title={t("editor.downloadTitle")} onClick={download}>
                {t("editor.download")}
              </button>
            </div>
            <div className="toolbar-row">
              {!serverText &&
                (running ? (
                  <button type="button" className="danger" onClick={cancel}>
                    {t("editor.cancel")}
                  </button>
                ) : (
                  <button type="button" className="primary" onClick={runScenario}>
                    ▶ {t("editor.run")}
                  </button>
                ))}
              {serverText &&
                (!server?.running ? (
                  <button type="button" className="primary" title={t("editor.startServerFileTitle")} onClick={startServer}>
                    ▶ {t("editor.startServer")}
                  </button>
                ) : ownServer ? (
                  <button type="button" className="primary" title={t("editor.restartServerTitle")} onClick={startServer}>
                    ⟲ {t("editor.restartServer")}
                  </button>
                ) : (
                  <button type="button" className="primary" title={t("editor.switchServerTitle")} onClick={startServer}>
                    {t("editor.switchServer")}
                  </button>
                ))}
            </div>
          </div>
          <div className="tabs" role="tablist">
            <button type="button" role="tab" aria-selected={mode === "form"} className={mode === "form" ? "selected" : ""} onClick={() => switchMode("form")}>
              {t("editor.form")}
            </button>
            <button type="button" role="tab" aria-selected={mode === "yaml"} className={mode === "yaml" ? "selected" : ""} onClick={() => switchMode("yaml")}>
              {t("editor.yaml")}
            </button>
            {message && !message.error && <span className="message">{message.text}</span>}
          </div>
          {message?.error && (
            <div className="error-bar" role="alert">
              <span>{message.text}</span>
              <button type="button" className="icon" title={t("app.close")} aria-label={t("app.close")} onClick={() => setMessage(null)}>
                ✕
              </button>
            </div>
          )}
          <div className="editor-body">
            {mode === "form" && serverFile ? (
              <ServerFileForm value={serverFile} onChange={editServerFile} live={liveApply} />
            ) : mode === "form" ? (
              <ScenarioForm value={scenario} onChange={editForm} results={run?.steps} />
            ) : (
              <YamlEditor value={text} onChange={setText} errorLine={message?.error ? errorLine(message.text) : undefined} />
            )}
          </div>
        </main>

        {!folded.files && (
          <Splitter className="split-files" vertical label={t("layout.resize")} value={sizes.files} onMove={(d) => resize("files", d)} onReset={() => resetSize("files")} onDone={keepSizes} />
        )}
        <Splitter className="split-side" vertical label={t("layout.resize")} value={sizes.side} onMove={(d) => resize("side", -d)} onReset={() => resetSize("side")} onDone={keepSizes} />
        {!folded.log && (
          <Splitter className="split-bottom" vertical={false} label={t("layout.resize")} value={sizes.bottom} onMove={(d) => resize("bottom", -d)} onReset={() => resetSize("bottom")} onDone={keepSizes} />
        )}

        <section className="side">
          {!serverText && (
            <div className={"result-panel" + (folded.results ? " folded" : "")}>
              <div className="panel-head">
                <button
                  type="button"
                  className="fold-head"
                  title={t(folded.results ? "layout.showResults" : "layout.hideResults")}
                  aria-expanded={!folded.results}
                  onClick={() => fold("results", !folded.results)}
                >
                  <span className="chevron" aria-hidden="true">{folded.results ? "▸" : "▾"}</span>
                  <h2>{t("result.title")}</h2>
                </button>
                {folded.results && run && <span className={"badge " + (run.running ? "" : run.passed ? "on" : "err")}>{run.running ? t("result.running") : run.passed ? t("result.passed") : t("result.failed")}</span>}
              </div>
              {!folded.results && <ResultView run={run} />}
            </div>
          )}
          {!serverText && !folded.results && !serverFolded && (
            <Splitter className="split-server" vertical={false} label={t("layout.resize")} value={sizes.server} onMove={(d) => resize("server", -d)} onReset={() => resetSize("server")} onDone={keepSizes} />
          )}
          <ServerPanel state={server} onState={setServer} onMessage={say} foldable={!serverText} folded={!serverText && serverFolded} onFold={setServerFolded} />
        </section>

        <section className="bottom">
          <LogView
            entries={log}
            folded={folded.log}
            onFold={(v) => fold("log", v)}
            onClear={() => {
              setLog([]);
            }}
          />
        </section>
      </div>
      </ProtocolsContext.Provider>
    </LangContext.Provider>
  );
}
