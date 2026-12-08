import { memo, useCallback, useEffect, useRef, useState, type KeyboardEvent as ReactKeyboardEvent } from "react";
import Editor, { type BeforeMount, type OnMount } from "@monaco-editor/react";
import { MarkerSeverity, type editor as MonacoEditor } from "monaco-editor";
import {
  AlertTriangle,
  ChevronRight,
  Copy,
  FileCode2,
  FolderOpen,
  PanelLeft,
  Play,
  Plus,
  RotateCcw,
  Square,
  X,
} from "lucide-react";
import { baseName, relativeName, writeClipboard } from "../lib/format";
import type { FileTab, CursorInfo, OutputLine, Settings } from "../types";

type Monaco = Parameters<OnMount>[1];
type EditorInstance = MonacoEditor.IStandaloneCodeEditor;

type EditorPaneProps = {
  tabs: FileTab[];
  activeTab: FileTab | null;
  workspace: string;
  running: boolean;
  runLabel: string;
  canRun: boolean;
  runDisabledReason?: string;
  settings: Settings;
  problems: OutputLine[];
  reveal: { tabId: string; line: number; nonce: number } | null;
  onSelectTab: (id: string) => void;
  onCloseTab: (id: string) => void;
  onCloseOthers: (id: string) => void;
  onCloseRight: (id: string) => void;
  onNewTab: () => void;
  onOpenFile: () => void;
  onOpenWorkspace: () => void;
  onChange: (id: string, value: string) => void;
  onRun: () => void;
  onStop: () => void;
  onSave: () => void;
  onCursor: (cursor: CursorInfo) => void;
  onRevealProblems: () => void;
  onNotify: (message: string, severity?: "info" | "success" | "warning" | "error") => void;
};

type TabMenuState = {
  id: string;
  x: number;
  y: number;
};

const EMPTY_CURSOR: CursorInfo = { line: 1, column: 1, selection: 0 };

export const EditorPane = memo(function EditorPane({
  tabs,
  activeTab,
  workspace,
  running,
  runLabel,
  canRun,
  runDisabledReason,
  settings,
  problems,
  reveal,
  onSelectTab,
  onCloseTab,
  onCloseOthers,
  onCloseRight,
  onNewTab,
  onOpenFile,
  onOpenWorkspace,
  onChange,
  onRun,
  onStop,
  onSave,
  onCursor,
  onRevealProblems,
  onNotify,
}: EditorPaneProps) {
  const editorRef = useRef<EditorInstance | null>(null);
  const monacoRef = useRef<Monaco | null>(null);
  const tabsScrollRef = useRef<HTMLDivElement | null>(null);
  const [tabMenu, setTabMenu] = useState<TabMenuState | null>(null);

  const onCursorRef = useRef(onCursor);
  onCursorRef.current = onCursor;
  const runRef = useRef(onRun);
  runRef.current = onRun;
  const saveRef = useRef(onSave);
  saveRef.current = onSave;

  const reportCursor = useCallback(() => {
    const editor = editorRef.current;
    const model = editor?.getModel();
    const position = editor?.getPosition();
    if (!editor || !model || !position) return;
    const selection = editor.getSelection();
    const selectionLength = selection && !selection.isEmpty() ? model.getValueInRange(selection).length : 0;
    onCursorRef.current({
      line: position.lineNumber,
      column: position.column,
      selection: selectionLength,
    });
  }, []);

  const onMount: OnMount = (editor, monaco) => {
    editorRef.current = editor;
    monacoRef.current = monaco;
    monaco.editor.setTheme("exeki-night");

    editor.onDidChangeCursorSelection(reportCursor);
    editor.onDidChangeModel(reportCursor);

    editor.addAction({
      id: "exeki-run",
      label: "Run script",
      keybindings: [monaco.KeyMod.CtrlCmd | monaco.KeyCode.Enter],
      run: () => void runRef.current(),
    });
    editor.addAction({
      id: "exeki-save",
      label: "Save file",
      keybindings: [monaco.KeyMod.CtrlCmd | monaco.KeyCode.KeyS],
      run: () => void saveRef.current(),
    });
    reportCursor();
  };

  useEffect(() => {
    const handle = window.setTimeout(reportCursor, 0);
    return () => window.clearTimeout(handle);
  }, [activeTab?.id, reportCursor]);

  useEffect(() => {
    if (!reveal || reveal.tabId !== activeTab?.id) return;
    const editor = editorRef.current;
    if (!editor) return;
    const handle = window.setTimeout(() => {
      const line = Math.max(1, reveal.line);
      editor.revealLineInCenter(line);
      editor.setPosition({ lineNumber: line, column: 1 });
      editor.focus();
    }, 35);
    return () => window.clearTimeout(handle);
  }, [reveal, activeTab?.id]);

  useEffect(() => {
    const monaco = monacoRef.current;
    const model = editorRef.current?.getModel();
    if (!monaco || !model) return;
    const markers = activeTab
      ? problems
          .filter((problem) => problem.tabId === activeTab.id && typeof problem.line === "number")
          .map((problem) => ({
            severity:
              problem.kind === "warning" ? MarkerSeverity.Warning : MarkerSeverity.Error,
            message: problem.text,
            startLineNumber: Math.max(1, problem.line ?? 1),
            startColumn: 1,
            endLineNumber: Math.max(1, problem.line ?? 1),
            endColumn: 160,
          }))
      : [];
    monaco.editor.setModelMarkers(model, "exeki", markers);
  }, [activeTab?.id, problems]);

  useEffect(() => {
    if (!activeTab) return;
    const activeElement = tabsScrollRef.current?.querySelector<HTMLElement>('[data-tab-active="true"]');
    activeElement?.scrollIntoView({ block: "nearest", inline: "nearest" });
  }, [activeTab?.id]);

  useEffect(() => {
    if (!tabMenu) return;
    const close = () => setTabMenu(null);
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") close();
    };
    window.addEventListener("pointerdown", close);
    window.addEventListener("keydown", onKeyDown);
    window.addEventListener("resize", close);
    window.addEventListener("blur", close);
    return () => {
      window.removeEventListener("pointerdown", close);
      window.removeEventListener("keydown", onKeyDown);
      window.removeEventListener("resize", close);
      window.removeEventListener("blur", close);
    };
  }, [tabMenu]);

  const copyPath = async (tab: FileTab) => {
    const ok = await writeClipboard(tab.path ?? tab.name);
    onNotify(ok ? "Path copied to clipboard." : "Clipboard access is unavailable.", ok ? "success" : "warning");
  };

  const onTabKeyDown = (event: ReactKeyboardEvent<HTMLButtonElement>, index: number) => {
    if (event.key !== "ArrowLeft" && event.key !== "ArrowRight") return;
    event.preventDefault();
    const target = tabs[(index + (event.key === "ArrowRight" ? 1 : -1) + tabs.length) % tabs.length];
    if (target) onSelectTab(target.id);
  };

  const activeProblemCount = activeTab
    ? problems.filter((problem) => problem.tabId === activeTab.id).length
    : 0;
  const breadcrumb = activeTab
    ? activeTab.path
      ? relativeName(activeTab.path, workspace)
      : activeTab.name
    : "No file open";

  return (
    <section className="editor-column" aria-label="Editor">
      <div className="tabbar">
        {tabs.length ? (
          <div className="tabs-scroll" role="tablist" aria-label="Open files" ref={tabsScrollRef}>
            {tabs.map((tab, index) => (
              <div
                key={tab.id}
                className={`file-tab ${tab.id === activeTab?.id ? "active" : ""}`}
                data-tab-active={tab.id === activeTab?.id}
                onContextMenu={(event) => {
                  event.preventDefault();
                  setTabMenu({
                    id: tab.id,
                    x: Math.min(event.clientX, window.innerWidth - 218),
                    y: Math.min(event.clientY, window.innerHeight - 214),
                  });
                }}
                onAuxClick={(event) => {
                  if (event.button === 1) {
                    event.preventDefault();
                    onCloseTab(tab.id);
                  }
                }}
                title={tab.path ?? tab.name}
              >
                <button
                  type="button"
                  role="tab"
                  aria-selected={tab.id === activeTab?.id}
                  tabIndex={tab.id === activeTab?.id ? 0 : -1}
                  className="tab-main"
                  onClick={() => onSelectTab(tab.id)}
                  onKeyDown={(event) => onTabKeyDown(event, index)}
                >
                  <FileCode2 size={13} aria-hidden="true" />
                  <span className="tab-name">{tab.name}</span>
                  {tab.dirty ? <span className="unsaved-dot" aria-label="Unsaved changes" /> : null}
                </button>
                <button
                  type="button"
                  className="tab-close"
                  aria-label={`Close ${tab.name}${tab.dirty ? " with unsaved changes" : ""}`}
                  title={`Close ${tab.name}`}
                  onClick={() => onCloseTab(tab.id)}
                >
                  <X size={12} aria-hidden="true" />
                </button>
              </div>
            ))}
          </div>
        ) : (
          <div className="tabs-empty">
            <span>No editors open</span>
            <button type="button" className="text-button" onClick={onNewTab}>
              New file
            </button>
          </div>
        )}

        <button type="button" className="icon-btn add-tab" aria-label="New tab" title="New file (Ctrl+N)" onClick={onNewTab}>
          <Plus size={15} aria-hidden="true" />
        </button>

        <div className="tab-run">
          <button
            type="button"
            className={`run-button ${running ? "is-running" : ""}`}
            onClick={() => (running ? onStop() : onRun())}
            disabled={!running && !canRun}
            title={
              running
                ? "Stop script (Shift+F5)"
                : canRun
                  ? `${runLabel} (Ctrl+Enter)`
                  : (runDisabledReason ?? "Open a file to run")
            }
          >
            {running ? (
              <Square size={12} fill="currentColor" aria-hidden="true" />
            ) : (
              <Play size={13} fill="currentColor" aria-hidden="true" />
            )}
            <span>{running ? "Stop" : runLabel}</span>
            <kbd>{running ? "Shift+F5" : "Ctrl+Enter"}</kbd>
          </button>
        </div>
      </div>

      <div className="editor-meta">
        <div className="breadcrumbs" title={activeTab?.path ?? breadcrumb}>
          <span className="breadcrumb-root">{workspace ? baseName(workspace) : "scratch"}</span>
          <ChevronRight size={12} className="breadcrumb-chevron" aria-hidden="true" />
          <span className="breadcrumb-file">{breadcrumb}</span>
        </div>
        <div className="editor-meta-actions">
          {activeProblemCount > 0 ? (
            <button type="button" className="meta-problem-button" onClick={onRevealProblems}>
              <AlertTriangle size={12} aria-hidden="true" />
              {activeProblemCount} issue{activeProblemCount === 1 ? "" : "s"}
            </button>
          ) : null}
          <span className="file-type">
            <span className="luau-glyph" aria-hidden="true">
              λ
            </span>
            Luau
          </span>
        </div>
      </div>

      <div className="editor-wrap">
        {activeTab ? (
          <Editor
            height="100%"
            path={activeTab.id}
            language="luau"
            theme="exeki-night"
            value={activeTab.content}
            beforeMount={beforeMount}
            onMount={onMount}
            onChange={(value) => onChange(activeTab.id, value ?? "")}
            options={editorOptions(settings)}
            loading={
              <div className="editor-loading" role="status">
                <span className="loading-mark">
                  <FileCode2 size={20} aria-hidden="true" />
                </span>
                Preparing editor…
              </div>
            }
          />
        ) : (
          <div className="no-file">
            <span className="no-file-mark">
              <FileCode2 size={24} aria-hidden="true" />
            </span>
            <strong>No file open</strong>
            <span>Open a Luau file or start a new script.</span>
            <div className="no-file-actions">
              <button type="button" className="btn btn-primary btn-sm" onClick={onNewTab}>
                <Plus size={14} aria-hidden="true" />
                New file
              </button>
              <button type="button" className="btn btn-quiet btn-sm" onClick={onOpenFile} disabled={!workspace}>
                <FolderOpen size={14} aria-hidden="true" />
                Open file
              </button>
              {!workspace ? (
                <button type="button" className="btn btn-quiet btn-sm" onClick={onOpenWorkspace}>
                  <PanelLeft size={14} aria-hidden="true" />
                  Open workspace
                </button>
              ) : null}
            </div>
          </div>
        )}
      </div>

      {tabMenu ? (
        <div
          className="context-menu"
          role="menu"
          aria-label="Tab actions"
          style={{ left: tabMenu.x, top: tabMenu.y }}
          onPointerDown={(event) => event.stopPropagation()}
        >
          <button type="button" role="menuitem" className="menu-item" onClick={() => { setTabMenu(null); onCloseTab(tabMenu.id); }}>
            <X size={13} />
            <span>Close</span>
            <kbd>Ctrl+W</kbd>
          </button>
          <button type="button" role="menuitem" className="menu-item" onClick={() => { setTabMenu(null); onCloseOthers(tabMenu.id); }}>
            <Square size={11} />
            <span>Close others</span>
          </button>
          <button type="button" role="menuitem" className="menu-item" onClick={() => { setTabMenu(null); onCloseRight(tabMenu.id); }}>
            <ChevronRight size={13} />
            <span>Close to the right</span>
          </button>
          <div className="menu-separator" />
          <button
            type="button"
            role="menuitem"
            className="menu-item"
            onClick={() => {
              const tab = tabs.find((item) => item.id === tabMenu.id);
              setTabMenu(null);
              if (tab) void copyPath(tab);
            }}
          >
            <Copy size={13} />
            <span>Copy path</span>
          </button>
          <button
            type="button"
            role="menuitem"
            className="menu-item"
            onClick={() => {
              setTabMenu(null);
              const tab = tabs.find((item) => item.id === tabMenu.id);
              if (tab) onSelectTab(tab.id);
              onRevealProblems();
            }}
          >
            <RotateCcw size={13} />
            <span>Show problems</span>
          </button>
        </div>
      ) : null}
    </section>
  );
});

const beforeMount: BeforeMount = (monaco) => {
  if (!monaco.languages.getLanguages().some((language: { id: string }) => language.id === "luau")) {
    monaco.languages.register({ id: "luau", extensions: [".luau", ".lua"], aliases: ["Luau", "Luau (Exeki)"] });
    monaco.languages.setLanguageConfiguration("luau", {
      comments: { lineComment: "--", blockComment: ["--[[", "]]"] },
      brackets: [
        ["{", "}"],
        ["[", "]"],
        ["(", ")"],
      ],
      autoClosingPairs: [
        { open: "{", close: "}" },
        { open: "[", close: "]" },
        { open: "(", close: ")" },
        { open: '"', close: '"' },
        { open: "'", close: "'" },
      ],
    });
    monaco.languages.setMonarchTokensProvider("luau", {
      defaultToken: "",
      tokenPostfix: ".luau",
      keywords: [
        "and", "break", "continue", "do", "else", "elseif", "end", "export", "false", "for",
        "function", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then",
        "true", "type", "typeof", "until", "while",
      ],
      tokenizer: {
        root: [
          [/--.*$/, "comment"],
          [/"[^"]*"/, "string"],
          [/'[^']*'/, "string"],
          [/[0-9]+(\.[0-9]+)?/, "number"],
          [/[A-Za-z_][A-Za-z0-9_]*/, { cases: { "@keywords": "keyword", "@default": "identifier" } }],
          [/[{}()[\]]/, "@brackets"],
          [/[=><!~?:&|+*/%^-]+/, "operator"],
        ],
      },
    });
    monaco.languages.registerCompletionItemProvider("luau", {
      provideCompletionItems: (
        model: MonacoEditor.ITextModel,
        position: { lineNumber: number; column: number },
      ) => {
        const word = model.getWordUntilPosition(position);
        const range = {
          startLineNumber: position.lineNumber,
          endLineNumber: position.lineNumber,
          startColumn: word.startColumn,
          endColumn: word.endColumn,
        };
        return {
          suggestions: [
            ["print", "print(value)", "Write a value to the output panel."],
            ["warn", "warn(message)", "Write a warning to the output panel."],
            ["task", "task", "Roblox task scheduling library (wait, defer, spawn, delay)."],
            ["game", "game", "Roblox DataModel root instance."],
            ["workspace", "workspace", "Roblox Workspace service."],
            ["table", "table", "Standard table library."],
            ["string", "string", "Standard string library."],
            ["math", "math", "Standard math library."],
            ["utf8", "utf8", "Standard UTF-8 library."],
            ["bit32", "bit32", "Standard bit32 library."],
          ].map(([label, insertText, documentation]) => ({
            label,
            insertText,
            documentation,
            range,
            kind: monaco.languages.CompletionItemKind.Function,
          })),
        };
      },
    });
  }

  monaco.editor.defineTheme("exeki-night", {
    base: "vs-dark",
    inherit: true,
    rules: [
      { token: "keyword", foreground: "aebcff", fontStyle: "bold" },
      { token: "string", foreground: "c9d89b" },
      { token: "number", foreground: "e5b77e" },
      { token: "comment", foreground: "7e8998", fontStyle: "italic" },
      { token: "type.identifier", foreground: "80c6cf" },
    ],
    colors: {
      "editor.background": "#11161d",
      "editor.foreground": "#dce2eb",
      "editorLineNumber.foreground": "#586371",
      "editorLineNumber.activeForeground": "#a6b3c2",
      "editorCursor.foreground": "#8bd3d2",
      "editor.selectionBackground": "#29404a",
      "editor.lineHighlightBackground": "#171e27",
      "editorIndentGuide.background1": "#202833",
      "editorIndentGuide.activeBackground1": "#38464f",
      "editorBracketHighlight.foreground1": "#8bd3d2",
      "editorBracketHighlight.foreground2": "#b8a7e5",
      "editorBracketHighlight.foreground3": "#d5bb86",
      "editorError.foreground": "#f19a90",
      "editorWarning.foreground": "#e2c08a",
    },
  });
};

function editorOptions(settings: Settings): MonacoEditor.IStandaloneEditorConstructionOptions {
  return {
    fontSize: settings.fontSize,
    fontFamily: '"Cascadia Code", "JetBrains Mono", Consolas, monospace',
    lineHeight: Math.round(settings.fontSize * 1.62),
    minimap: { enabled: settings.minimap },
    lineNumbers: settings.lineNumbers ? "on" : "off",
    scrollBeyondLastLine: false,
    padding: { top: 16, bottom: 20 },
    roundedSelection: false,
    smoothScrolling: true,
    cursorBlinking: "smooth",
    cursorSmoothCaretAnimation: "on",
    renderLineHighlight: "gutter",
    bracketPairColorization: { enabled: true },
    guides: { indentation: true, bracketPairs: true },
    automaticLayout: true,
    fixedOverflowWidgets: true,
    wordWrap: settings.wordWrap,
    tabSize: settings.tabSize,
    insertSpaces: true,
    suggest: { showWords: false },
    quickSuggestions: true,
    overviewRulerBorder: false,
    scrollbar: {
      verticalScrollbarSize: 10,
      horizontalScrollbarSize: 10,
      useShadows: false,
    },
  };
}

export { EMPTY_CURSOR };
