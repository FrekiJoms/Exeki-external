import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import Editor, { type OnMount } from "@monaco-editor/react";
import { invoke, isTauri } from "@tauri-apps/api/core";
import { listen, type UnlistenFn } from "@tauri-apps/api/event";
import { getCurrentWindow } from "@tauri-apps/api/window";
import {
  Activity, AlertCircle, Braces, ChevronDown, ChevronRight, CircleHelp,
  Clock3, Code2, FileCode2, FilePlus2, Folder, FolderOpen, PanelBottomClose,
  PanelLeftClose, Play, Plus, Search, Settings2, ShieldCheck, Square, Terminal,
  X,
} from "lucide-react";

type FileTab = { path: string; name: string; content: string; saved: string; dirty: boolean };
type TreeEntry = { path: string; name: string; is_dir: boolean; depth: number };
type RuntimeEvent = {
  run_id: string;
  kind: "output" | "warning" | "compile_error" | "runtime_error" | "completed" | "stopped" | "limit_exceeded";
  text?: string;
  line?: number;
};
type OutputLine = { id: number; kind: string; text: string; time: string };

type RobloxProcess = { pid: number; name: string; path: string; clientVersion: string };
type AttachStatus = { pid: number; clientVersion: string; pipeName: string; state: string; detail: string };

const starter = `-- Welcome to Exeki External. Your code runs in a local Luau sandbox.\n\nlocal function greet(name: string): string\n    return "Hello, " .. name .. "!"\nend\n\nprint(greet("world"))\n\n-- Try a small loop\nfor step = 1, 3 do\n    print("step", step)\nend\n`;
const prettyPath = (path?: string) => path ? path.replaceAll("\\", "/").split("/").slice(-2).join("/") : "No workspace";
const timestamp = () => new Date().toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit" });

export default function App() {
  const desktop = isTauri();
  const [workspace, setWorkspace] = useState("");
  const [recentWorkspaces, setRecentWorkspaces] = useState<string[]>([]);
  const [files, setFiles] = useState<TreeEntry[]>([]);
  const [tabs, setTabs] = useState<FileTab[]>([{ path: "untitled://starter.luau", name: "starter.luau", content: starter, saved: starter, dirty: false }]);
  const [activePath, setActivePath] = useState("untitled://starter.luau");
  const [output, setOutput] = useState<OutputLine[]>([]);
  const [running, setRunning] = useState(false);
  const [runId, setRunId] = useState<string | null>(null);
  const [activePanel, setActivePanel] = useState<"console" | "problems">("console");
  const [explorerOpen, setExplorerOpen] = useState(true);
  const [outputOpen, setOutputOpen] = useState(true);
  const [fontSize, setFontSize] = useState(14);
  const [notice, setNotice] = useState("");
  const [expanded, setExpanded] = useState(true);

  const [attachStatus, setAttachStatus] = useState<AttachStatus | null>(null);
  const [robloxProcesses, setRobloxProcesses] = useState<RobloxProcess[]>([]);
  const [selectedPid, setSelectedPid] = useState<number>(0);
  const [showAttach, setShowAttach] = useState(false);
  const [attaching, setAttaching] = useState(false);
  const sequence = useRef(0);
  const activeRunRef = useRef<string | null>(null);
  const pendingEvents = useRef<RuntimeEvent[]>([]);
  const preferencesLoaded = useRef(false);
  const appWindow = useMemo(() => desktop ? getCurrentWindow() : null, [desktop]);
  const activeTab = tabs.find((tab) => tab.path === activePath) ?? tabs[0];
  const outputCount = output.length;
  const problemCount = output.filter((line) => line.kind.includes("error") || line.kind === "limit_exceeded").length;

  const tabsRef = useRef(tabs);
  tabsRef.current = tabs;
  const activePathRef = useRef(activePath);
  activePathRef.current = activePath;
  const activeTabRef = useRef(activeTab);
  activeTabRef.current = activeTab;
  const workspaceRef = useRef(workspace);
  workspaceRef.current = workspace;
  const saveActiveRef = useRef<() => Promise<void>>(async () => {});
  const runActiveRef = useRef<() => Promise<void>>(async () => {});

  const addLine = useCallback((kind: string, text: string) => {
    setOutput((current) => {
      const next = [...current, { id: ++sequence.current, kind, text, time: timestamp() }];
      return next.length > 400 ? next.slice(-400) : next;
    });
  }, []);

  const receiveRuntimeEvent = useCallback((payload: RuntimeEvent) => {
    if (payload.run_id !== activeRunRef.current) {
      if (!activeRunRef.current) pendingEvents.current = [...pendingEvents.current.slice(-63), payload];
      return;
    }
    if (payload.kind === "completed" || payload.kind === "stopped" || payload.kind === "limit_exceeded") {
      setRunning(false);
      setRunId(null);
      activeRunRef.current = null;
    }
    if (payload.text) addLine(payload.kind, payload.text);
  }, [addLine]);

  const refreshTree = useCallback(async (root: string) => {
    if (!desktop || !root) return;
    try { setFiles(await invoke<TreeEntry[]>("list_workspace_files")); }
    catch (error) { setNotice(`Could not read workspace: ${String(error)}`); }
  }, [desktop]);

  useEffect(() => {
    if (!desktop) return;
    let unlisten: UnlistenFn | undefined;
    listen<RuntimeEvent>("run-event", ({ payload }) => receiveRuntimeEvent(payload)).then((stop) => { unlisten = stop; });
    return () => { unlisten?.(); };
  }, [desktop, receiveRuntimeEvent]);

  useEffect(() => {
    if (!desktop) return;
    let unlisten: UnlistenFn | undefined;
    listen<AttachStatus>("attach-status", ({ payload }) => {
      if (payload.state === "detached" || payload.state === "disconnected") {
        setAttachStatus(null);
        setAttaching(false);
        if (payload.detail) {
          addLine("warning", payload.detail);
          setNotice(payload.detail);
        }
        return;
      }
      setAttachStatus(payload);
      if (payload.state === "ready" || payload.state === "error") {
        setAttaching(false);
        if (payload.state === "error" && payload.detail) {
          addLine("runtime_error", payload.detail);
          setNotice(payload.detail);
        }
      }
    }).then((stop) => { unlisten = stop; });
    void invoke<AttachStatus | null>("executor_status").then((status) => { if (status) setAttachStatus(status); }).catch(() => undefined);
    return () => { unlisten?.(); };
  }, [desktop, addLine]);

  useEffect(() => {
    if (!desktop) return;
    void invoke<{ fontSize: number; recentWorkspaces: string[] }>("get_preferences").then((preferences) => {
      preferencesLoaded.current = true;
      setFontSize(preferences.fontSize);
      setRecentWorkspaces(preferences.recentWorkspaces);
    }).catch(() => { preferencesLoaded.current = true; });
  }, [desktop]);

  useEffect(() => {
    if (!desktop || !preferencesLoaded.current) return;
    const timer = window.setTimeout(() => { void invoke("save_preferences", { fontSize }).catch(() => undefined); }, 250);
    return () => window.clearTimeout(timer);
  }, [desktop, fontSize]);

  useEffect(() => {
    if (!appWindow) return;
    let unlisten: UnlistenFn | undefined;
    void appWindow.onCloseRequested((event) => {
      if (tabs.some((tab) => tab.dirty) && !window.confirm("You have unsaved changes. Close Exeki External and discard them?")) event.preventDefault();
    }).then((stop) => { unlisten = stop; });
    return () => { unlisten?.(); };
  }, [appWindow, tabs]);

  useEffect(() => {
    const onKey = (event: KeyboardEvent) => {
      if (event.ctrlKey && event.key.toLowerCase() === "s") { event.preventDefault(); void saveActiveRef.current(); }
      if (event.ctrlKey && event.key === "Enter") { event.preventDefault(); void runActiveRef.current(); }
      if (event.shiftKey && event.key === "F5") { event.preventDefault(); void stopRun(); }
    };
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  });

  const updateActive = (content: string) => setTabs((current) => current.map((tab) => tab.path === activePath ? { ...tab, content, dirty: content !== tab.saved } : tab));
  const confirmClose = (tab: FileTab) => !tab.dirty || window.confirm(`Discard unsaved changes in ${tab.name}?`);

  async function openWorkspace() {
    if (!desktop) { setNotice("Workspace selection is available in the Windows desktop app."); return; }
    const selected = await invoke<string | null>("pick_workspace");
    if (!selected) return;
    setWorkspace(selected);
    setRecentWorkspaces((current) => [selected, ...current.filter((path) => path !== selected)].slice(0, 8));
    setNotice("");
    await refreshTree(selected);
  }

  async function openRecentWorkspace(path: string) {
    if (!desktop) return;
    try {
      const selected = await invoke<string>("open_recent_workspace", { root: path });
      setWorkspace(selected);
      await refreshTree(selected);
      setNotice("");
    } catch (error) { setNotice(`Could not reopen workspace: ${String(error)}`); }
  }

  async function openFile(path?: string) {
    let selected = path;
    if (!selected) {
      if (!desktop) { setNotice("File dialogs are available in the Windows desktop app."); return; }
      if (!workspace) { setNotice("Open a workspace before choosing a file."); return; }
      const result = await invoke<string | null>("pick_text_file");
      if (!result) return;
      selected = result;
    }
    if (tabs.some((tab) => tab.path === selected)) { setActivePath(selected); return; }
    try {
      const content = await invoke<string>("read_text_file", { path: selected });
      const name = selected.replaceAll("\\", "/").split("/").pop() ?? "script.luau";
      setTabs((current) => [...current, { path: selected!, name, content, saved: content, dirty: false }]);
      setActivePath(selected);
      setNotice("");
    } catch (error) { setNotice(`Could not open file: ${String(error)}`); }
  }

  async function saveActive() {
    if (!activeTab) return;
    let path = activeTab.path;
    if (path.startsWith("untitled://")) {
      if (!desktop) { setNotice("Save is available in the Windows desktop app."); return; }
      if (!workspace) { setNotice("Open a workspace before saving a file."); return; }
      const chosen = await invoke<string | null>("pick_save_path");
      if (!chosen) return;
      path = chosen;
    }
    if (!desktop) { setNotice("Save is available in the Windows desktop app."); return; }
    try {
      await invoke("write_text_file", { path, content: activeTab.content });
      const nextPath = path;
      setTabs((current) => current.map((tab) => tab.path === activeTab.path ? { ...tab, path: nextPath, name: nextPath.replaceAll("\\", "/").split("/").pop() ?? tab.name, saved: tab.content, dirty: false } : tab));
      setActivePath(nextPath);
      addLine("system", `Saved ${nextPath}`);
      if (workspace) await refreshTree(workspace);
      setNotice("");
    } catch (error) { setNotice(`Could not save file: ${String(error)}`); }
  }

  async function refreshProcesses() {
    if (!desktop) { setNotice("Roblox attachment is available in the Windows desktop app."); return; }
    try {
      const items = await invoke<RobloxProcess[]>("list_roblox_processes");
      setRobloxProcesses(items);
      if (!selectedPid && items[0]) setSelectedPid(items[0].pid);
      if (selectedPid && !items.some((item) => item.pid === selectedPid)) setSelectedPid(items[0]?.pid ?? 0);
      if (!items.length) setNotice("No RobloxPlayerBeta.exe process was found. Start Roblox first.");
    } catch (error) {
      setNotice(String(error));
    }
  }

  async function attachToRoblox() {
    if (!desktop) { setNotice("Roblox attachment is available in the Windows desktop app."); return; }
    if (!selectedPid) { await refreshProcesses(); setNotice("Select a Roblox process first."); return; }
    setAttaching(true);
    try {
      const status = await invoke<AttachStatus>("attach_process", { pid: selectedPid });
      setAttachStatus(status);
      addLine("system", `Attaching to Roblox PID ${status.pid} (${status.clientVersion})...`);
      setShowAttach(false);
    } catch (error) {
      setAttaching(false);
      addLine("runtime_error", String(error));
      setNotice(String(error));
    }
  }

  async function detachFromRoblox() {
    if (!desktop) return;
    try {
      await invoke("detach_process");
      setAttachStatus(null);
      setAttaching(false);
      addLine("system", "Detached from Roblox.");
    } catch (error) {
      setNotice(String(error));
    }
  }

  async function runActive() {
    if (!desktop) { setNotice("Run scripts in the Windows desktop app."); return; }
    if (running || !activeTab) return;
    setOutput([]);
    setActivePanel("console");
    setOutputOpen(true);
    const source = activeTab.content;
    setRunning(true);
    activeRunRef.current = null;
    pendingEvents.current = [];
    addLine("system", attachStatus?.state === "ready" ? "Sending script to the attached Roblox client..." : "Starting a fresh Luau sandbox...");
    try {
      const id = await invoke<string>("run_script", { source });
      activeRunRef.current = id;
      setRunId(id);
      const earlyEvents = pendingEvents.current;
      pendingEvents.current = [];
      earlyEvents.filter((event) => event.run_id === id).forEach(receiveRuntimeEvent);
    } catch (error) {
      setRunning(false);
      setRunId(null);
      activeRunRef.current = null;
      addLine("runtime_error", String(error));
    }
  }

  async function stopRun() {
    if (!desktop || !runId) return;
    try { await invoke("stop_run", { runId }); }
    catch (error) { addLine("runtime_error", `Could not stop run: ${String(error)}`); }
  }

  saveActiveRef.current = saveActive;
  runActiveRef.current = runActive;

  function newTab() {
    const path = `untitled://${crypto.randomUUID()}.luau`;
    const tab = { path, name: "untitled.luau", content: "", saved: "", dirty: false };
    setTabs((current) => [...current, tab]); setActivePath(path);
  }

  function closeTab(path: string) {
    const tab = tabs.find((item) => item.path === path);
    if (!tab || !confirmClose(tab)) return;
    const remaining = tabs.filter((item) => item.path !== path);
    setTabs(remaining);
    if (activePath === path) setActivePath(remaining.at(-1)?.path ?? "");
  }

  const monacoOptions = useMemo(() => ({
    fontSize, fontFamily: '"Cascadia Code", "JetBrains Mono", Consolas, monospace',
    lineHeight: 23, minimap: { enabled: false }, scrollBeyondLastLine: false,
    padding: { top: 23, bottom: 22 }, roundedSelection: false, smoothScrolling: true,
    cursorBlinking: "smooth" as const, cursorSmoothCaretAnimation: "on" as const,
    renderLineHighlight: "gutter" as const, bracketPairColorization: { enabled: true },
    guides: { indentation: true, bracketPairs: true }, automaticLayout: true,
    wordWrap: "off" as const, tabSize: 4, insertSpaces: true,
    suggest: { showWords: false }, quickSuggestions: true,
  }), [fontSize]);

  const onEditorMount: OnMount = (editor, monaco) => {
    if (!monaco.languages.getLanguages().some((language: { id: string }) => language.id === "luau")) {
      monaco.languages.register({ id: "luau", extensions: [".luau"], aliases: ["Luau"] });
      monaco.languages.setLanguageConfiguration("luau", {
        comments: { lineComment: "--", blockComment: ["--[[", "]]" ] },
        brackets: [["{", "}"], ["[", "]"], ["(", ")"]],
        autoClosingPairs: [{ open: "{", close: "}" }, { open: "[", close: "]" }, { open: "(", close: ")" }, { open: "\"", close: "\"" }, { open: "'", close: "'" }],
      });
      monaco.languages.setMonarchTokensProvider("luau", {
        defaultToken: "", tokenPostfix: ".luau",
        keywords: ["and", "break", "continue", "do", "else", "elseif", "end", "export", "false", "for", "function", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "type", "typeof", "until", "while"],
        tokenizer: { root: [
          [/--.*$/, "comment"],
          [/"[^"]*"/, "string"],
          [/[0-9]+(\\.[0-9]+)?/, "number"],
          [/[A-Za-z_][A-Za-z0-9_]*/, { cases: { "@keywords": "keyword", "@default": "identifier" } }],
          [/[{}()[\\]]/, "@brackets"], [/[=><!~?:&|+*/%^-]+/, "operator"],
        ] },
      });
      monaco.languages.registerCompletionItemProvider("luau", {
        provideCompletionItems: () => ({ suggestions: [
          ["print", "print(value)", "Write a value to the local output panel."],
          ["warn", "warn(message)", "Write a warning to the local output panel."],
          ["table", "table", "Standard table library."], ["string", "string", "Standard string library."],
          ["math", "math", "Standard math library."], ["utf8", "utf8", "Standard UTF-8 library."],
          ["bit32", "bit32", "Standard bit32 library."],
        ].map(([label, insertText, documentation]) => ({ label, insertText, documentation, kind: monaco.languages.CompletionItemKind.Function })) }),
      });
    }
    monaco.editor.defineTheme("exeki-night", {
      base: "vs-dark", inherit: true, rules: [
        { token: "keyword", foreground: "aebcff", fontStyle: "bold" },
        { token: "string", foreground: "c9d89b" },
        { token: "number", foreground: "e5b77e" },
        { token: "comment", foreground: "737d8d", fontStyle: "italic" },
        { token: "type.identifier", foreground: "80c6cf" },
      ],
      colors: { "editor.background": "#10141b", "editor.foreground": "#dce2eb", "editorLineNumber.foreground": "#48515f", "editorLineNumber.activeForeground": "#94a1b3", "editorCursor.foreground": "#8bd3d2", "editor.selectionBackground": "#29404a", "editor.lineHighlightBackground": "#171e27", "editorIndentGuide.background1": "#202833", "editorIndentGuide.activeBackground1": "#34424c", "editorBracketHighlight.foreground1": "#8bd3d2", "editorBracketHighlight.foreground2": "#b8a7e5", "editorBracketHighlight.foreground3": "#d5bb86" },
    });
    monaco.editor.setTheme("exeki-night");
    editor.addAction({ id: "exeki-run", label: "Run script", keybindings: [monaco.KeyMod.CtrlCmd | monaco.KeyCode.Enter], run: () => void runActiveRef.current() });
    editor.addAction({ id: "exeki-save", label: "Save file", keybindings: [monaco.KeyMod.CtrlCmd | monaco.KeyCode.KeyS], run: () => void saveActiveRef.current() });
  };

  return <main className="window-shell">
    <header className="titlebar" data-tauri-drag-region onDoubleClick={() => { void appWindow?.toggleMaximize(); }}>
      <div className="brand"><span className="brand-mark"><Braces size={17} strokeWidth={2.4} /></span><span className="brand-name">exeki</span><span className="brand-divider" /><span className="brand-product">Luau studio</span></div>
      <div className="title-center"><span className={attachStatus?.state === "ready" ? "environment-dot ready" : "environment-dot"} />{attachStatus?.state === "ready" ? "ROBLOX ATTACHED" : desktop ? "NOT ATTACHED" : "DESKTOP PREVIEW"}</div>
      <div className="title-actions"><button className="icon-button title-help" aria-label="About Exeki External" onClick={() => setNotice("Exeki External attaches to a running Roblox client from outside (no DLL/PE injection). Attach a RobloxPlayerBeta.exe process to run scripts.")}><CircleHelp size={16} /></button><div className="window-controls"><button className="window-control" aria-label="Minimize" onClick={() => { void appWindow?.minimize(); }} /><button className="window-control maximize" aria-label="Maximize or restore" onClick={() => { void appWindow?.toggleMaximize(); }} /><button className="window-control close" aria-label="Close" onClick={() => { if (appWindow) { void appWindow.destroy().catch(() => appWindow.close().catch(() => undefined)); } else { window.close(); } }} /></div></div>
    </header>

    <div className="workspace-head"><div className="workspace-crumb"><Folder size={15} /><span>{workspace ? prettyPath(workspace) : "Untitled workspace"}</span><ChevronDown size={13} /></div><div className="head-actions"><span className={attachStatus?.state === "ready" ? "safe-pill attached" : "safe-pill"}><ShieldCheck size={13} /> {attachStatus?.state === "ready" ? `Roblox attached (${attachStatus.pid})` : attachStatus?.state === "attached" || attachStatus?.state === "initializing" || attaching ? "Attaching to Roblox..." : "Not attached"}</span><button className="subtle-button" onClick={() => { setShowAttach((value) => !value); void refreshProcesses(); }}>{attachStatus ? "Roblox session" : "Attach Roblox"}</button><span className="head-divider" /><button className="subtle-button" onClick={() => void openWorkspace()}><FolderOpen size={14} /> Open workspace</button><button className="head-icon" aria-label="New file" onClick={newTab}><FilePlus2 size={16} /></button></div></div>
    {showAttach && <div className="attach-bar"><div className="attach-copy"><strong>Roblox client</strong><span>{attachStatus ? `${attachStatus.state}${attachStatus.detail ? " - " + attachStatus.detail : ""}` : "Select a running RobloxPlayerBeta.exe process. Exeki External attaches from outside (no DLL/PE injection), uses a version-specific profile, and may be unstable under Hyperion."}</span></div><div className="attach-controls"><select className="attach-select" value={selectedPid} onChange={(event) => setSelectedPid(Number(event.target.value))}><option value={0}>Select process...</option>{robloxProcesses.map((process) => <option key={process.pid} value={process.pid}>{process.pid} - {process.clientVersion || process.name}</option>)}</select><button className="subtle-button" onClick={() => void refreshProcesses()}>Refresh</button>{attachStatus ? <button className="subtle-button" onClick={() => void detachFromRoblox()}>Detach</button> : <button className="run-button attach-action" disabled={attaching} onClick={() => void attachToRoblox()}><span>{attaching ? "Attaching..." : "Attach External"}</span></button>}</div></div>}

    <div className="main-grid" data-explorer={explorerOpen} data-panel={outputOpen}>
      <nav className="activity-rail" aria-label="Main navigation">
        <button className="rail-item selected" aria-label="Explorer"><PanelLeftClose size={18} /><span className="rail-indicator" /></button>
        <button className="rail-item" aria-label="Search" onClick={() => setNotice("Search across workspace is coming soon.")}><Search size={18} /></button>
        <div className="rail-spacer" />
        <button className="rail-item" aria-label="Settings" onClick={() => setNotice(`Editor text size: ${fontSize}px. Use the Aâˆ’ and A+ controls in the status bar.`)}><Settings2 size={18} /></button>
      </nav>

      {explorerOpen && <aside className="explorer-pane">
        <div className="pane-heading"><span>Explorer</span><button className="icon-button" aria-label="Collapse explorer" onClick={() => setExplorerOpen(false)}><PanelLeftClose size={15} /></button></div>
        <button className="tree-root" onClick={() => setExpanded(!expanded)}>{expanded ? <ChevronDown size={14} /> : <ChevronRight size={14} />}<Folder size={14} /><span>{workspace ? prettyPath(workspace).split("/").at(-1) : "OPEN A WORKSPACE"}</span><button className="tree-tool" aria-label="Open workspace" onClick={(event) => { event.stopPropagation(); void openWorkspace(); }}><FolderOpen size={14} /></button></button>
        {expanded && <div className="file-list">
          {files.map((file) => file.is_dir
            ? <div key={file.path} className="file-row folder-row" style={{ paddingLeft: `${12 + file.depth * 12}px` }}><Folder size={14} /><span>{file.name.split("/").at(-1)}</span></div>
            : <button key={file.path} className={`file-row ${activePath === file.path ? "active" : ""}`} style={{ paddingLeft: `${12 + file.depth * 12}px` }} onClick={() => void openFile(file.path)}><FileCode2 size={14} /><span>{file.name.split("/").at(-1)}</span></button>)}
          {!files.some((file) => !file.is_dir) && <div className="tree-empty"><span className="tree-empty-mark"><Code2 size={18} /></span><strong>{workspace ? "No Luau files yet" : "Your workspace starts here"}</strong><span>{workspace ? "Save a new .luau file into this folder to begin." : "Open a folder to see your Luau files, or begin with the starter tab."}</span>{recentWorkspaces[0] && !workspace && <button className="recent-workspace" onClick={() => void openRecentWorkspace(recentWorkspaces[0])}><Clock3 size={12} /> Continue {prettyPath(recentWorkspaces[0])}</button>}<button onClick={() => void openWorkspace()}>{workspace ? "Choose another folder" : "Choose folder"}</button></div>}
        </div>}
        <div className="explorer-footer"><span className="footer-label">RUNTIME APIS</span><span className="api-chip">print</span><span className="api-chip">warn</span><span className="api-note">No filesystem or network access</span></div>
      </aside>}

      <section className="editor-column">
        <div className="tabbar">
          <div className="tabs-scroll">{tabs.map((tab) => <button key={tab.path} className={`file-tab ${tab.path === activePath ? "active" : ""}`} onClick={() => setActivePath(tab.path)}><FileCode2 size={14} /><span>{tab.name}</span>{tab.dirty && <i className="dirty-dot" />}<span className="tab-close" onClick={(event) => { event.stopPropagation(); closeTab(tab.path); }}><X size={12} /></span></button>)}</div>
          <button className="icon-button add-tab" aria-label="New tab" onClick={newTab}><Plus size={15} /></button>
          <div className="tab-run"><button className={`run-button ${running ? "is-running" : ""}`} onClick={() => running ? void stopRun() : void runActive()} title={running ? "Stop script (Shift+F5)" : "Run script (Ctrl+Enter)"}>{running ? <Square size={13} fill="currentColor" /> : <Play size={14} fill="currentColor" />}<span>{running ? "Stop" : (attachStatus?.state === "ready" || attachStatus?.state === "attached" ? "Run in Roblox" : "Run")}</span><kbd>{running ? "Shift+F5" : "âŒƒ â†µ"}</kbd></button></div>
        </div>
        <div className="editor-meta"><div className="breadcrumbs"><span>{workspace ? prettyPath(workspace) : "scratch"}</span><ChevronRight size={12} /><span>{activeTab?.name ?? "No file"}</span></div><div className="file-type"><span className="luau-glyph">Î»</span>Luau</div></div>
        <div className="editor-wrap">{activeTab ? <Editor height="100%" language="luau" theme="exeki-night" value={activeTab.content} onChange={(value) => updateActive(value ?? "")} onMount={onEditorMount} options={monacoOptions} loading={<div className="editor-loading"><span className="loading-mark"><Braces size={20} /></span>Preparing your editor...</div>} /> : <div className="no-file"><FileCode2 size={24} /><span>Open a file or create a new tab</span></div>}</div>
        <div className="editor-foot"><span><span className="status-dot" />{running ? ((attachStatus?.state === "ready" || attachStatus?.state === "attached") ? "Executing in Roblox" : "Executing locally") : (attachStatus?.state === "ready" || attachStatus?.state === "attached" ? "Ready (External)" : attachStatus?.state === "initializing" ? "Waiting for Roblox..." : "Ready")}</span><span>UTF-8</span><span>LF</span><span>{activeTab?.content.split("\n").length ?? 0} lines</span><div className="font-controls"><button onClick={() => setFontSize((size) => Math.max(11, size - 1))} aria-label="Decrease editor font size">Aâˆ’</button><span>{fontSize}px</span><button onClick={() => setFontSize((size) => Math.min(22, size + 1))} aria-label="Increase editor font size">A+</button></div><span>Luau</span></div>
      </section>

      {outputOpen && <section className="output-pane">
        <div className="output-heading"><div className="output-tabs"><button className={activePanel === "console" ? "active" : ""} onClick={() => setActivePanel("console")}><Terminal size={14} />Console{outputCount > 0 && <span className="count-badge">{outputCount}</span>}</button><button className={activePanel === "problems" ? "active" : ""} onClick={() => setActivePanel("problems")}><AlertCircle size={14} />Problems{problemCount > 0 && <span className="count-badge problem-count">{problemCount}</span>}</button></div><div className="output-actions"><button className="icon-button" aria-label="Clear output" onClick={() => setOutput([])}><Activity size={14} /></button><button className="icon-button" aria-label="Hide panel" onClick={() => setOutputOpen(false)}><PanelBottomClose size={15} /></button></div></div>
        <div className="output-content">
          {activePanel === "console" ? output.length ? <div className="console-lines">{output.map((line) => <div className={`console-line ${line.kind}`} key={line.id}><span className="console-time">{line.time}</span><span className="console-kind">{line.kind === "output" ? ">" : line.kind === "system" ? "*" : line.kind === "warning" ? "!" : line.kind.includes("error") ? "x" : "+"}</span><span className="console-text">{line.text}</span></div>)}</div> : <div className="console-empty"><div className="console-empty-icon"><Terminal size={18} /></div><span>Output from your runs will appear here.</span><span className="console-hint">Press <kbd>Ctrl</kbd> <b>+</b> <kbd>Enter</kbd> to run</span></div> : <div className="console-empty"><div className="console-empty-icon"><ShieldCheck size={18} /></div><span>{problemCount ? `${problemCount} runtime issue${problemCount === 1 ? "" : "s"} recorded.` : "No problems detected."}</span></div>}
        </div>
        <div className="output-status"><span className="status-dot" />{attachStatus?.state === "ready" ? "Roblox external" : attachStatus ? "Attaching..." : "Not attached"}<span className="output-status-right">{attachStatus?.state === "ready" || attachStatus?.state === "attached" || attachStatus?.state === "attaching" ? "External · no DLL · stop cooperative · 30s timeout" : "Attach Roblox to run scripts"}</span></div>
      </section>}
    </div>
    {!explorerOpen && <button className="reopen-explorer" aria-label="Show explorer" onClick={() => setExplorerOpen(true)}><Folder size={15} /></button>}
    {!outputOpen && <button className="reopen-output" onClick={() => setOutputOpen(true)}><Terminal size={14} /> Output</button>}
    {notice && <div className="toast" role="status"><span>{notice}</span><button aria-label="Dismiss" onClick={() => setNotice("")}><X size={14} /></button></div>}
    <footer className="bottom-bar"><div><span className="bottom-brand"><span className="brand-mark small"><Braces size={11} /></span>Exeki External</span><span className="bottom-separator" />{desktop ? "Local session" : "UI preview"}<span className="session-privacy"><ShieldCheck size={12} /> Your code stays on this device</span></div><div><Clock3 size={13} />{attachStatus?.state === "ready" ? "Attached to Roblox" : "No run history saved"}</div></footer>
  </main>;
}

