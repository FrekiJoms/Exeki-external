import {
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
  type CSSProperties,
  type PointerEvent as ReactPointerEvent,
} from "react";
import { invoke, isTauri } from "@tauri-apps/api/core";
import { listen, type UnlistenFn } from "@tauri-apps/api/event";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { Terminal } from "lucide-react";

import { AboutDialog } from "./components/AboutDialog";
import { ActivityRail } from "./components/ActivityRail";
import { AttachDialog } from "./components/AttachDialog";
import { CommandPalette } from "./components/CommandPalette";
import { ConfirmDialog } from "./components/ConfirmDialog";
import { EMPTY_CURSOR, EditorPane } from "./components/EditorPane";
import { Explorer } from "./components/Explorer";
import { OutputPanel } from "./components/OutputPanel";
import { ResizeHandle } from "./components/ResizeHandle";
import { ScriptLibrary } from "./components/ScriptLibrary";
import { SettingsDialog } from "./components/SettingsDialog";
import { StatusBar, type RunTone } from "./components/StatusBar";
import { TitleBar } from "./components/TitleBar";
import { ToastHost } from "./components/ToastHost";
import { WorkspaceBar } from "./components/WorkspaceBar";
import {
  baseName,
  clamp,
  errorMessage,
  formatDuration,
  readStoredNumber,
  relativeName,
  timestamp,
} from "./lib/format";
import { runtimeCopy, runtimeMode } from "./lib/runtimeCopy";
import { libraryFileName } from "./lib/scriptblox";
import { DEFAULT_SETTINGS, loadSettings, saveSettings } from "./lib/settings";
import type {
  AttachStatus,
  ClosedTab,
  ConfirmState,
  CursorInfo,
  FileTab,
  LibraryScript,
  OutputLine,
  PaletteItem,
  PaletteMode,
  RobloxProcess,
  RuntimeEventPayload,
  Settings,
  SidebarView,
  Toast,
  ToastAction,
  ToastSeverity,
  TreeEntry,
} from "./types";

const EXPLORER_WIDTH_KEY = "exeki.ui.explorerWidth.v1";
const OUTPUT_HEIGHT_KEY = "exeki.ui.outputHeight.v1";
const DEFAULT_EXPLORER_WIDTH = 244;
const DEFAULT_OUTPUT_HEIGHT = 216;
const MAX_OUTPUT_LINES = 400;

const STARTER_SCRIPT = `-- Exeki External — Luau workspace
-- Attach to a running Roblox client, then press Ctrl+Enter to run.

local function greet(name: string): string
    return "Hello, " .. name .. "!"
end

print(greet("Exeki"))

for step = 1, 3 do
    print("step", step)
end
`;

function createInitialTab(): FileTab {
  return {
    id: "untitled:starter",
    path: null,
    name: "starter.luau",
    content: STARTER_SCRIPT,
    saved: STARTER_SCRIPT,
    dirty: false,
  };
}

function extractLineNumber(text: string, explicit?: number): number | undefined {
  if (typeof explicit === "number" && Number.isFinite(explicit) && explicit > 0) return explicit;
  const match =
    text.match(/(?:\[string[^\]]*\]|exeki|\.[lL]uau?):(\d+):/) ??
    text.match(/\bline\s+(\d+)\b/i);
  if (!match) return undefined;
  const parsed = Number(match[1]);
  return Number.isFinite(parsed) && parsed > 0 ? parsed : undefined;
}

function writeStoredNumber(key: string, value: number): void {
  try {
    window.localStorage.setItem(key, String(Math.round(value)));
  } catch {
    // Storage failures should never break layout interactions.
  }
}

export default function App() {
  const desktop = isTauri();
  const appWindow = useMemo(() => (desktop ? getCurrentWindow() : null), [desktop]);

  const [settings, setSettings] = useState<Settings>(() => loadSettings());
  const [workspace, setWorkspace] = useState("");
  const [recentWorkspaces, setRecentWorkspaces] = useState<string[]>([]);
  const [files, setFiles] = useState<TreeEntry[]>([]);
  const [filesLoading, setFilesLoading] = useState(false);
  const [filesError, setFilesError] = useState("");

  const [tabs, setTabs] = useState<FileTab[]>(() => [createInitialTab()]);
  const [activeTabId, setActiveTabId] = useState<string>("untitled:starter");
  const [closedTabs, setClosedTabs] = useState<ClosedTab[]>([]);
  const [cursor, setCursor] = useState<CursorInfo>(EMPTY_CURSOR);
  const [reveal, setReveal] = useState<{ tabId: string; line: number; nonce: number } | null>(null);

  const [sidebarView, setSidebarView] = useState<SidebarView | null>(() =>
    typeof window !== "undefined" && window.innerWidth > 900 ? "explorer" : null,
  );
  const sidebarOpen = sidebarView !== null;
  const toggleExplorer = useCallback(() => {
    setSidebarView((view) => (view === "explorer" ? null : "explorer"));
  }, []);
  const toggleLibrary = useCallback(() => {
    setSidebarView((view) => (view === "library" ? null : "library"));
  }, []);
  const closeSidebar = useCallback(() => setSidebarView(null), []);
  const [outputOpen, setOutputOpen] = useState(() =>
    typeof window !== "undefined" ? window.innerHeight > 540 : true,
  );
  const [explorerWidth, setExplorerWidth] = useState(() =>
    readStoredNumber(EXPLORER_WIDTH_KEY, DEFAULT_EXPLORER_WIDTH, 176, 440),
  );
  const [outputHeight, setOutputHeight] = useState(() =>
    readStoredNumber(OUTPUT_HEIGHT_KEY, DEFAULT_OUTPUT_HEIGHT, 120, 520),
  );
  const [maximized, setMaximized] = useState(false);

  const [output, setOutput] = useState<OutputLine[]>([]);
  const [trimmedCount, setTrimmedCount] = useState(0);
  const [activeOutputView, setActiveOutputView] = useState<"console" | "problems">("console");
  const [running, setRunning] = useState(false);
  const [runId, setRunId] = useState<string | null>(null);
  const [runStatus, setRunStatus] = useState<{ label: string; tone: RunTone }>({
    label: "Ready",
    tone: "idle",
  });

  const [attachStatus, setAttachStatus] = useState<AttachStatus | null>(null);
  const [attaching, setAttaching] = useState(false);
  const [attachError, setAttachError] = useState("");
  const [robloxProcesses, setRobloxProcesses] = useState<RobloxProcess[]>([]);
  const [processesLoading, setProcessesLoading] = useState(false);
  const [processesError, setProcessesError] = useState("");
  const [selectedPid, setSelectedPid] = useState(0);

  const [attachOpen, setAttachOpen] = useState(false);
  const [settingsOpen, setSettingsOpen] = useState(false);
  const [aboutOpen, setAboutOpen] = useState(false);
  const [paletteOpen, setPaletteOpen] = useState(false);
  const [paletteMode, setPaletteMode] = useState<PaletteMode>("commands");
  const [confirmState, setConfirmState] = useState<ConfirmState | null>(null);
  const [toasts, setToasts] = useState<Toast[]>([]);

  const activeTab = useMemo(
    () => tabs.find((tab) => tab.id === activeTabId) ?? tabs[0] ?? null,
    [tabs, activeTabId],
  );
  const mode = runtimeMode(attachStatus, attaching, desktop);
  const copy = runtimeCopy[mode];

  const problems = useMemo(
    () =>
      output.filter(
        (line) =>
          line.kind.includes("error") || line.kind === "limit_exceeded" || line.kind === "warning",
      ),
    [output],
  );
  const errorCount = useMemo(
    () => problems.filter((line) => line.kind !== "warning").length,
    [problems],
  );

  const canRun = desktop && mode === "ready" && Boolean(activeTab);
  const runDisabledReason = !desktop
    ? "Available in the Windows desktop app"
    : !activeTab
      ? "Open a file to run"
      : mode === "attaching"
        ? "Waiting for the external bridge to finish attaching"
        : "Attach to a Roblox client first";

  const sequenceRef = useRef(0);
  const toastIdRef = useRef(0);
  const untitledCounterRef = useRef(1);
  const revealNonceRef = useRef(0);
  const preferencesLoadedRef = useRef(false);
  const allowCloseRef = useRef(false);
  const activeRunRef = useRef<string | null>(null);
  const activeRunMetaRef = useRef<{ tabId: string; tabName: string; startedAt: number; hadError: boolean } | null>(
    null,
  );
  const pendingEventsRef = useRef<RuntimeEventPayload[]>([]);
  const lastAttachErrorRef = useRef("");

  const tabsRef = useRef(tabs);
  tabsRef.current = tabs;
  const activeTabRef = useRef(activeTab);
  activeTabRef.current = activeTab;
  const workspaceRef = useRef(workspace);
  workspaceRef.current = workspace;
  const runningRef = useRef(running);
  runningRef.current = running;
  const runIdRef = useRef(runId);
  runIdRef.current = runId;
  const closedTabsRef = useRef(closedTabs);
  closedTabsRef.current = closedTabs;

  const dismissToast = useCallback((id: number) => {
    setToasts((current) => current.filter((item) => item.id !== id));
  }, []);

  const notify = useCallback(
    (message: string, severity: ToastSeverity = "info", action?: ToastAction) => {
      setToasts((current) => {
        const deduped = current.filter((item) => item.message !== message);
        const next: Toast = { id: ++toastIdRef.current, message, severity, action };
        return [...deduped, next].slice(-4);
      });
    },
    [],
  );

  const addOutputLine = useCallback(
    (
      kind: string,
      text: string,
      meta?: { line?: number; runId?: string; tabId?: string; tabName?: string },
    ) => {
      const parsedLine = extractLineNumber(text, meta?.line);
      const entry: OutputLine = {
        id: ++sequenceRef.current,
        kind,
        text,
        time: timestamp(),
        line: parsedLine,
        runId: meta?.runId,
        tabId: meta?.tabId,
        tabName: meta?.tabName,
      };
      setOutput((current) => {
        const next = [...current, entry];
        if (next.length > MAX_OUTPUT_LINES) {
          const overflow = next.length - MAX_OUTPUT_LINES;
          setTrimmedCount((count) => count + overflow);
          return next.slice(-MAX_OUTPUT_LINES);
        }
        return next;
      });
    },
    [],
  );

  const updateSettings = useCallback((patch: Partial<Settings>) => {
    setSettings((current) => {
      const next = { ...current, ...patch };
      saveSettings(next);
      return next;
    });
  }, []);

  const resetSettings = useCallback(() => {
    setSettings(DEFAULT_SETTINGS);
    saveSettings(DEFAULT_SETTINGS);
    notify("Preferences reset to defaults.", "info");
  }, [notify]);

  useEffect(() => {
    document.documentElement.dataset.density = settings.density;
    document.documentElement.dataset.motion = settings.reducedMotion;
  }, [settings.density, settings.reducedMotion]);

  useEffect(() => {
    if (!desktop) return;
    let cancelled = false;
    void invoke<{ fontSize: number; recentWorkspaces: string[] }>("get_preferences")
      .then(async (prefs) => {
        if (cancelled) return;
        preferencesLoadedRef.current = true;
        if (typeof prefs.fontSize === "number" && prefs.fontSize >= 11 && prefs.fontSize <= 22) {
          setSettings((current) => {
            if (current.fontSize === prefs.fontSize) return current;
            const next = { ...current, fontSize: prefs.fontSize };
            saveSettings(next);
            return next;
          });
        }
        const recent = prefs.recentWorkspaces ?? [];
        setRecentWorkspaces(recent);

        if (recent.length > 0 && !workspaceRef.current) {
          try {
            const selected = await invoke<string>("open_recent_workspace", { root: recent[0] });
            if (cancelled || workspaceRef.current) return;
            setWorkspace(selected);
            setRecentWorkspaces((current) =>
              [selected, ...current.filter((item) => item !== selected)].slice(0, 8),
            );
            setFilesLoading(true);
            setFilesError("");
            try {
              const entries = await invoke<TreeEntry[]>("list_workspace_files");
              if (!cancelled) {
                setFiles(entries);
              }
            } catch (error) {
              if (!cancelled) {
                setFilesError(errorMessage(error));
              }
            } finally {
              if (!cancelled) {
                setFilesLoading(false);
              }
            }
          } catch {
            // If the last workspace folder no longer exists, stay cleanly in the empty state.
          }
        }
      })
      .catch(() => {
        preferencesLoadedRef.current = true;
      });
    return () => {
      cancelled = true;
    };
  }, [desktop]);

  useEffect(() => {
    if (!desktop || !preferencesLoadedRef.current) return;
    const timer = window.setTimeout(() => {
      void invoke("save_preferences", { fontSize: settings.fontSize }).catch(() => undefined);
    }, 250);
    return () => window.clearTimeout(timer);
  }, [desktop, settings.fontSize]);

  useEffect(() => {
    if (!appWindow) return;
    const prefix = activeTab ? `${activeTab.dirty ? "● " : ""}${activeTab.name} — ` : "";
    void appWindow.setTitle(`${prefix}Exeki External`).catch(() => undefined);
  }, [appWindow, activeTab?.name, activeTab?.dirty]);

  useEffect(() => {
    if (!appWindow) return;
    let active = true;
    const syncMaximized = () => {
      void appWindow
        .isMaximized()
        .then((value) => {
          if (active) setMaximized(value);
        })
        .catch(() => undefined);
    };
    syncMaximized();
    let unlisten: UnlistenFn | undefined;
    void appWindow
      .onResized(() => {
        syncMaximized();
      })
      .then((stop) => {
        unlisten = stop;
      });
    return () => {
      active = false;
      unlisten?.();
    };
  }, [appWindow]);

  const forceCloseWindow = useCallback(() => {
    if (appWindow) {
      allowCloseRef.current = true;
      void appWindow.destroy().catch((error) => {
        allowCloseRef.current = false;
        notify(`Could not close window: ${errorMessage(error)}`, "error");
      });
    } else {
      window.close();
    }
  }, [appWindow, notify]);

  const requestWindowClose = useCallback(() => {
    const dirtyTabs = tabsRef.current.filter((tab) => tab.dirty);
    if (!dirtyTabs.length) {
      forceCloseWindow();
      return;
    }

    const previewNames = dirtyTabs
      .slice(0, 3)
      .map((tab) => tab.name)
      .join(", ");
    const suffix = dirtyTabs.length > 3 ? ` and ${dirtyTabs.length - 3} more` : "";
    setConfirmState({
      title: "Close with unsaved changes?",
      message: `You have unsaved edits in ${previewNames}${suffix}. Closing now will discard those changes.`,
      confirmLabel: "Discard and close",
      danger: true,
      action: forceCloseWindow,
    });
  }, [forceCloseWindow]);

  useEffect(() => {
    if (!appWindow) return;
    let disposed = false;
    let unlisten: UnlistenFn | undefined;
    void appWindow
      .onCloseRequested((event) => {
        if (allowCloseRef.current) return;
        const dirtyTabs = tabsRef.current.filter((tab) => tab.dirty);
        if (!dirtyTabs.length) return;
        event.preventDefault();
        requestWindowClose();
      })
      .then((stop) => {
        if (disposed) {
          stop();
        } else {
          unlisten = stop;
        }
      });
    return () => {
      disposed = true;
      unlisten?.();
    };
  }, [appWindow, requestWindowClose]);

  const receiveRuntimeEvent = useCallback(
    (payload: RuntimeEventPayload) => {
      if (payload.run_id !== activeRunRef.current) {
        if (!activeRunRef.current) {
          pendingEventsRef.current = [...pendingEventsRef.current.slice(-63), payload];
        }
        return;
      }

      const meta = activeRunMetaRef.current;
      const isError =
        payload.kind.includes("error") || payload.kind === "limit_exceeded";
      if (isError && meta) {
        meta.hadError = true;
      }

      if (payload.text) {
        addOutputLine(payload.kind, payload.text, {
          line: payload.line,
          runId: payload.run_id,
          tabId: meta?.tabId,
          tabName: meta?.tabName,
        });
      }

      if (
        payload.kind === "completed" ||
        payload.kind === "stopped" ||
        payload.kind === "limit_exceeded"
      ) {
        const elapsed = meta ? performance.now() - meta.startedAt : 0;
        const durationLabel = elapsed > 0 ? ` in ${formatDuration(elapsed)}` : "";
        if (payload.kind === "stopped") {
          setRunStatus({ label: "Stopped", tone: "warning" });
        } else if (payload.kind === "limit_exceeded") {
          setRunStatus({ label: "Timed out", tone: "error" });
        } else if (meta?.hadError) {
          setRunStatus({ label: `Finished with errors${durationLabel}`, tone: "error" });
        } else {
          setRunStatus({ label: `Finished${durationLabel}`, tone: "success" });
        }
        setRunning(false);
        setRunId(null);
        activeRunRef.current = null;
        activeRunMetaRef.current = null;
      }
    },
    [addOutputLine],
  );

  useEffect(() => {
    if (!desktop) return;
    let unlisten: UnlistenFn | undefined;
    void listen<RuntimeEventPayload>("run-event", ({ payload }) =>
      receiveRuntimeEvent(payload),
    ).then((stop) => {
      unlisten = stop;
    });
    return () => {
      unlisten?.();
    };
  }, [desktop, receiveRuntimeEvent]);

  useEffect(() => {
    if (!desktop) return;
    let unlisten: UnlistenFn | undefined;
    void listen<AttachStatus>("attach-status", ({ payload }) => {
      if (payload.state === "detached" || payload.state === "disconnected") {
        setAttachStatus(null);
        setAttaching(false);
        if (activeRunRef.current) {
          setRunning(false);
          setRunId(null);
          activeRunRef.current = null;
          activeRunMetaRef.current = null;
          setRunStatus({ label: "Bridge disconnected", tone: "warning" });
        }
        if (payload.detail && !lastAttachErrorRef.current) {
          addOutputLine("system", payload.detail);
        }
        return;
      }

      setAttachStatus(payload);
      if (payload.state === "ready") {
        setAttaching(false);
        setAttachError("");
        lastAttachErrorRef.current = "";
        addOutputLine("system", payload.detail || `Attached to Roblox PID ${payload.pid}.`);
        notify(`Attached to Roblox (PID ${payload.pid}).`, "success");
      } else if (payload.state === "error") {
        const message = payload.detail || "The external bridge failed to attach.";
        setAttaching(false);
        setAttachError(message);
        lastAttachErrorRef.current = message;
        addOutputLine("runtime_error", message);
        notify(message, "error");
      }
    }).then((stop) => {
      unlisten = stop;
    });

    void invoke<AttachStatus | null>("executor_status")
      .then((status) => {
        if (status && status.state !== "detached") {
          setAttachStatus(status);
        }
      })
      .catch(() => undefined);

    return () => {
      unlisten?.();
    };
  }, [desktop, addOutputLine, notify]);

  const refreshTree = useCallback(
    async (root?: string) => {
      const targetRoot = root ?? workspaceRef.current;
      if (!desktop || !targetRoot) return;
      setFilesLoading(true);
      setFilesError("");
      try {
        const entries = await invoke<TreeEntry[]>("list_workspace_files");
        setFiles(entries);
      } catch (error) {
        const msg = errorMessage(error);
        setFilesError(msg);
        notify(`Could not read workspace: ${msg}`, "error");
      } finally {
        setFilesLoading(false);
      }
    },
    [desktop, notify],
  );

  const openWorkspace = useCallback(async () => {
    if (!desktop) {
      notify("Workspace selection is available in the Windows desktop app.", "info");
      return;
    }
    try {
      const selected = await invoke<string | null>("pick_workspace");
      if (!selected) return;
      setWorkspace(selected);
      setRecentWorkspaces((current) =>
        [selected, ...current.filter((item) => item !== selected)].slice(0, 8),
      );
      setSidebarView("explorer");
      await refreshTree(selected);
      notify(`Opened workspace ${baseName(selected)}.`, "success");
    } catch (error) {
      notify(`Could not open workspace: ${errorMessage(error)}`, "error");
    }
  }, [desktop, notify, refreshTree]);

  const openRecentWorkspace = useCallback(
    async (path: string) => {
      if (!desktop) return;
      try {
        const selected = await invoke<string>("open_recent_workspace", { root: path });
        setWorkspace(selected);
        setRecentWorkspaces((current) =>
          [selected, ...current.filter((item) => item !== selected)].slice(0, 8),
        );
        setSidebarView("explorer");
        await refreshTree(selected);
        notify(`Opened workspace ${baseName(selected)}.`, "success");
      } catch (error) {
        notify(`Could not reopen workspace: ${errorMessage(error)}`, "error");
      }
    },
    [desktop, notify, refreshTree],
  );

  const openFile = useCallback(
    async (path?: string) => {
      let selected = path;
      if (!selected) {
        if (!desktop) {
          notify("File dialogs are available in the Windows desktop app.", "info");
          return;
        }
        if (!workspaceRef.current) {
          notify("Open a workspace before choosing a file.", "warning", {
            label: "Open workspace",
            run: () => void openWorkspace(),
          });
          return;
        }
        try {
          const picked = await invoke<string | null>("pick_text_file");
          if (!picked) return;
          selected = picked;
        } catch (error) {
          notify(`Could not pick file: ${errorMessage(error)}`, "error");
          return;
        }
      }

      const existing = tabsRef.current.find((tab) => tab.path === selected);
      if (existing) {
        setActiveTabId(existing.id);
        return;
      }

      try {
        const content = await invoke<string>("read_text_file", { path: selected });
        const tab: FileTab = {
          id: `file:${selected}`,
          path: selected,
          name: baseName(selected) || "script.luau",
          content,
          saved: content,
          dirty: false,
        };
        setTabs((current) => [...current, tab]);
        setActiveTabId(tab.id);
      } catch (error) {
        notify(`Could not open file: ${errorMessage(error)}`, "error");
      }
    },
    [desktop, notify, openWorkspace],
  );

  const saveTab = useCallback(
    async (tab: FileTab | null, forceSaveAs = false): Promise<boolean> => {
      if (!tab) return false;
      if (!desktop) {
        notify("Saving files is available in the Windows desktop app.", "info");
        return false;
      }
      let targetPath = tab.path;
      if (!targetPath || forceSaveAs) {
        if (!workspaceRef.current) {
          notify("Open a workspace before saving a file.", "warning", {
            label: "Open workspace",
            run: () => void openWorkspace(),
          });
          return false;
        }
        try {
          const chosen = await invoke<string | null>("pick_save_path");
          if (!chosen) return false;
          targetPath = chosen;
        } catch (error) {
          notify(`Could not choose save path: ${errorMessage(error)}`, "error");
          return false;
        }
      }

      try {
        await invoke("write_text_file", { path: targetPath, content: tab.content });
        const savedName = baseName(targetPath) || tab.name;
        setTabs((current) =>
          current.map((item) =>
            item.id === tab.id
              ? {
                  ...item,
                  path: targetPath,
                  name: savedName,
                  // Only the bytes actually written are "saved". If the user
                  // typed during the async write, item.content is newer than
                  // disk and the tab must stay dirty (AUD-H01).
                  saved: tab.content,
                  dirty: item.content !== tab.content,
                }
              : item,
          ),
        );
        notify(`Saved ${savedName}.`, "success");
        if (workspaceRef.current) void refreshTree(workspaceRef.current);
        return true;
      } catch (error) {
        notify(`Could not save file: ${errorMessage(error)}`, "error");
        return false;
      }
    },
    [desktop, notify, openWorkspace, refreshTree],
  );

  const saveActive = useCallback(() => saveTab(activeTabRef.current, false), [saveTab]);
  const saveActiveAs = useCallback(() => saveTab(activeTabRef.current, true), [saveTab]);

  const newTab = useCallback(() => {
    const num = untitledCounterRef.current++;
    const id = `untitled:${crypto.randomUUID()}`;
    const tab: FileTab = {
      id,
      path: null,
      name: `untitled-${num}.luau`,
      content: "",
      saved: "",
      dirty: false,
    };
    setTabs((current) => [...current, tab]);
    setActiveTabId(id);
  }, []);

  const performCloseTabs = useCallback((idsToClose: string[]) => {
    const idSet = new Set(idsToClose);
    const currentTabs = tabsRef.current;
    const removed = currentTabs.filter((tab) => idSet.has(tab.id));
    if (!removed.length) return;

    setClosedTabs((stack) =>
      [...stack, ...removed.map((tab) => ({ tab, content: tab.content }))].slice(-15),
    );
    const remaining = currentTabs.filter((tab) => !idSet.has(tab.id));
    setTabs(remaining);

    const currentActive = activeTabRef.current?.id;
    if (currentActive && idSet.has(currentActive)) {
      const closedIndex = currentTabs.findIndex((tab) => tab.id === currentActive);
      const fallback = remaining[Math.min(closedIndex, remaining.length - 1)] ?? null;
      setActiveTabId(fallback?.id ?? "");
      if (!fallback) setCursor(EMPTY_CURSOR);
    }
  }, []);

  const closeTab = useCallback(
    (id: string) => {
      const tab = tabsRef.current.find((item) => item.id === id);
      if (!tab) return;
      if (!tab.dirty) {
        performCloseTabs([id]);
        return;
      }
      setConfirmState({
        title: `Close ${tab.name}?`,
        message: "This file has unsaved changes. Save before closing, or discard your edits.",
        confirmLabel: "Discard changes",
        danger: true,
        altLabel: desktop ? "Save & close" : undefined,
        altAction: desktop
          ? () => {
              void saveTab(tab, false).then((saved) => {
                if (saved) performCloseTabs([id]);
              });
            }
          : undefined,
        action: () => performCloseTabs([id]),
      });
    },
    [desktop, performCloseTabs, saveTab],
  );

  const closeMultipleTabs = useCallback(
    (targets: FileTab[], heading: string) => {
      if (!targets.length) return;
      const dirty = targets.filter((tab) => tab.dirty);
      const ids = targets.map((tab) => tab.id);
      if (!dirty.length) {
        performCloseTabs(ids);
        return;
      }
      setConfirmState({
        title: heading,
        message: `${dirty.length} tab${dirty.length === 1 ? "" : "s"} ha${dirty.length === 1 ? "s" : "ve"} unsaved changes. Closing will discard those edits.`,
        confirmLabel: "Discard and close",
        danger: true,
        action: () => performCloseTabs(ids),
      });
    },
    [performCloseTabs],
  );

  const closeOthers = useCallback(
    (keepId: string) => {
      const targets = tabsRef.current.filter((tab) => tab.id !== keepId);
      closeMultipleTabs(targets, "Close other tabs?");
    },
    [closeMultipleTabs],
  );

  const closeRight = useCallback(
    (anchorId: string) => {
      const index = tabsRef.current.findIndex((tab) => tab.id === anchorId);
      if (index < 0) return;
      const targets = tabsRef.current.slice(index + 1);
      closeMultipleTabs(targets, "Close tabs to the right?");
    },
    [closeMultipleTabs],
  );

  const reopenClosedTab = useCallback(() => {
    const stack = closedTabsRef.current;
    const latest = stack.at(-1);
    if (!latest) return;
    setClosedTabs((current) => current.slice(0, -1));
    const existing = tabsRef.current.find(
      (tab) => tab.id === latest.tab.id || (latest.tab.path && tab.path === latest.tab.path),
    );
    if (existing) {
      setActiveTabId(existing.id);
      return;
    }
    const restored: FileTab = {
      ...latest.tab,
      content: latest.content,
      dirty: latest.content !== latest.tab.saved,
    };
    setTabs((current) => [...current, restored]);
    setActiveTabId(restored.id);
  }, []);

  const handleEditorChange = useCallback((id: string, value: string) => {
    setTabs((current) =>
      current.map((tab) =>
        tab.id === id ? { ...tab, content: value, dirty: value !== tab.saved } : tab,
      ),
    );
  }, []);

  const refreshProcesses = useCallback(async () => {
    if (!desktop) {
      setProcessesError("");
      setRobloxProcesses([]);
      return;
    }
    setProcessesLoading(true);
    setProcessesError("");
    try {
      const items = await invoke<RobloxProcess[]>("list_roblox_processes");
      setRobloxProcesses(items);
      setSelectedPid((current) => {
        if (current && items.some((item) => item.pid === current)) return current;
        return items[0]?.pid ?? 0;
      });
    } catch (error) {
      setProcessesError(errorMessage(error));
    } finally {
      setProcessesLoading(false);
    }
  }, [desktop]);

  const openAttachDialog = useCallback(() => {
    setAttachOpen(true);
    void refreshProcesses();
  }, [refreshProcesses]);

  const attachToRoblox = useCallback(async () => {
    if (!desktop) {
      notify("Roblox attachment is available in the Windows desktop app.", "info");
      return;
    }
    if (!selectedPid) {
      await refreshProcesses();
      notify("Select a running Roblox process first.", "warning");
      return;
    }
    setAttaching(true);
    setAttachError("");
    lastAttachErrorRef.current = "";
    try {
      if (attachStatus && attachStatus.state !== "ready") {
        await invoke("detach_process").catch(() => undefined);
      }
      const status = await invoke<AttachStatus>("attach_process", { pid: selectedPid });
      if (status.state === "detached") {
        // Cancelled via detach while injection was in flight; detach
        // already reset the local state.
        setAttaching(false);
        setAttachStatus(null);
        return;
      }
      setAttachStatus(status);
      addOutputLine(
        "system",
        `Attaching external bridge to Roblox PID ${status.pid} (${status.clientVersion})…`,
      );
    } catch (error) {
      const message = errorMessage(error);
      if (/cancel/i.test(message)) {
        setAttaching(false);
        setAttachStatus(null);
        return;
      }
      setAttaching(false);
      setAttachError(message);
      lastAttachErrorRef.current = message;
      addOutputLine("runtime_error", message);
      notify(message, "error");
    }
  }, [desktop, selectedPid, attachStatus, refreshProcesses, addOutputLine, notify]);

  const detachFromRoblox = useCallback(async () => {
    if (!desktop) return;
    // Clear local attach state first so the UI responds instantly even if
    // the payload is mid-warmup; the backend detach runs concurrently and
    // cancels any in-flight attach.
    lastAttachErrorRef.current = "";
    setAttachStatus(null);
    setAttaching(false);
    setAttachError("");
    if (activeRunRef.current) {
      setRunning(false);
      setRunId(null);
      activeRunRef.current = null;
      activeRunMetaRef.current = null;
      setRunStatus({ label: "Detached", tone: "idle" });
    }
    addOutputLine("system", "Detached from Roblox.");
    try {
      await invoke("detach_process");
    } catch {
      // Best effort: the payload may already be gone.
    }
    notify("Detached from Roblox.", "info");
  }, [desktop, addOutputLine, notify]);

  const runActive = useCallback(async () => {
    const tab = activeTabRef.current;
    if (!desktop) {
      notify("Run scripts in the Windows desktop app.", "info");
      return;
    }
    if (runningRef.current) return;
    if (!tab) {
      notify("Open or create a Luau file first.", "warning");
      return;
    }
    if (attachStatus?.state !== "ready") {
      notify("Roblox is not attached. Attach a client before running scripts.", "warning", {
        label: "Attach Roblox",
        run: openAttachDialog,
      });
      return;
    }

    if (settings.saveBeforeRun && tab.dirty && tab.path) {
      const saved = await saveTab(tab, false);
      if (!saved || runningRef.current) return;
    }

    if (settings.clearOnRun) {
      setOutput([]);
      setTrimmedCount(0);
    }
    setActiveOutputView("console");
    if (settings.openOutputOnRun) {
      setOutputOpen(true);
    }
    setRunning(true);
    setRunStatus({ label: `Running ${tab.name}…`, tone: "running" });
    activeRunRef.current = null;
    activeRunMetaRef.current = {
      tabId: tab.id,
      tabName: tab.name,
      startedAt: performance.now(),
      hadError: false,
    };
    pendingEventsRef.current = [];
    addOutputLine("system", `Running ${tab.name} in Roblox (PID ${attachStatus.pid})…`, {
      tabId: tab.id,
      tabName: tab.name,
    });

    try {
      const id = await invoke<string>("run_script", { source: tab.content });
      activeRunRef.current = id;
      setRunId(id);
      const early = pendingEventsRef.current;
      pendingEventsRef.current = [];
      early.filter((event) => event.run_id === id).forEach(receiveRuntimeEvent);
    } catch (error) {
      const message = errorMessage(error);
      setRunning(false);
      setRunId(null);
      activeRunRef.current = null;
      activeRunMetaRef.current = null;
      setRunStatus({ label: "Run failed", tone: "error" });
      addOutputLine("runtime_error", message, { tabId: tab.id, tabName: tab.name });
      notify(message, "error");
    }
  }, [
    desktop,
    attachStatus,
    settings.clearOnRun,
    settings.openOutputOnRun,
    settings.saveBeforeRun,
    saveTab,
    addOutputLine,
    receiveRuntimeEvent,
    notify,
    openAttachDialog,
  ]);

  const openLibraryScript = useCallback(
    (script: LibraryScript, executeNow: boolean) => {
      const id = `library:${script.id}`;
      let tab = tabsRef.current.find((item) => item.id === id);
      if (!tab) {
        tab = {
          id,
          path: null,
          name: libraryFileName(script),
          content: script.script,
          saved: script.script,
          dirty: false,
        };
        const nextTabs = [...tabsRef.current, tab];
        tabsRef.current = nextTabs;
        setTabs(nextTabs);
      }
      // Pre-sync refs so runActive (which reads activeTabRef) sees the new
      // tab in this same tick; the render-time ref sync keeps them equal after.
      activeTabRef.current = tab;
      setActiveTabId(tab.id);
      notify(`Opened "${script.title}" from ScriptBlox.`, "success");

      if (!executeNow) return;
      if (!desktop || attachStatus?.state !== "ready") {
        notify("Attach Roblox first, then press Ctrl+Enter to execute.", "warning", {
          label: "Attach Roblox",
          run: openAttachDialog,
        });
        return;
      }
      void runActive();
    },
    [attachStatus, desktop, notify, openAttachDialog, runActive],
  );

  const stopRun = useCallback(async () => {
    if (!desktop || !runIdRef.current) return;
    try {
      setRunStatus({ label: "Stopping…", tone: "warning" });
      await invoke("stop_run", { runId: runIdRef.current });
    } catch (error) {
      const message = `Could not stop run: ${errorMessage(error)}`;
      addOutputLine("runtime_error", message);
      notify(message, "error");
    }
  }, [desktop, addOutputLine, notify]);

  const clearConsole = useCallback(() => {
    const previousOutput = output;
    const previousTrimmed = trimmedCount;
    if (!previousOutput.length) return;
    setOutput([]);
    setTrimmedCount(0);
    notify("Console cleared.", "info", {
      label: "Undo",
      run: () => {
        setOutput(previousOutput);
        setTrimmedCount(previousTrimmed);
      },
    });
  }, [output, trimmedCount, notify]);

  const revealProblem = useCallback((line: OutputLine) => {
    if (!line.tabId || typeof line.line !== "number") return;
    const targetExists = tabsRef.current.some((tab) => tab.id === line.tabId);
    if (!targetExists) return;
    setActiveTabId(line.tabId);
    setReveal({ tabId: line.tabId, line: line.line, nonce: ++revealNonceRef.current });
  }, []);

  const revealProblemsTab = useCallback(() => {
    setOutputOpen(true);
    setActiveOutputView("problems");
  }, []);

  const startExplorerResize = useCallback(
    (event: ReactPointerEvent<HTMLDivElement>) => {
      event.preventDefault();
      const startX = event.clientX;
      const startWidth = explorerWidth;
      let latest = startWidth;
      document.body.classList.add("is-resizing");

      const onMove = (moveEvent: PointerEvent) => {
        latest = clamp(startWidth + (moveEvent.clientX - startX), 176, 440);
        setExplorerWidth(latest);
      };
      const onEnd = () => {
        document.body.classList.remove("is-resizing");
        writeStoredNumber(EXPLORER_WIDTH_KEY, latest);
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onEnd);
        window.removeEventListener("pointercancel", onEnd);
      };

      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onEnd);
      window.addEventListener("pointercancel", onEnd);
    },
    [explorerWidth],
  );

  const nudgeExplorerWidth = useCallback((delta: number) => {
    setExplorerWidth((current) => {
      const next = clamp(current + delta, 176, 440);
      writeStoredNumber(EXPLORER_WIDTH_KEY, next);
      return next;
    });
  }, []);

  const resetExplorerWidth = useCallback(() => {
    setExplorerWidth(DEFAULT_EXPLORER_WIDTH);
    writeStoredNumber(EXPLORER_WIDTH_KEY, DEFAULT_EXPLORER_WIDTH);
  }, []);

  const startOutputResize = useCallback(
    (event: ReactPointerEvent<HTMLDivElement>) => {
      event.preventDefault();
      const startY = event.clientY;
      const startHeight = outputHeight;
      const maxHeight = Math.min(520, Math.floor(window.innerHeight * 0.62));
      let latest = startHeight;
      document.body.classList.add("is-resizing-vertical");

      const onMove = (moveEvent: PointerEvent) => {
        latest = clamp(startHeight + (startY - moveEvent.clientY), 120, maxHeight);
        setOutputHeight(latest);
      };
      const onEnd = () => {
        document.body.classList.remove("is-resizing-vertical");
        writeStoredNumber(OUTPUT_HEIGHT_KEY, latest);
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onEnd);
        window.removeEventListener("pointercancel", onEnd);
      };

      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onEnd);
      window.addEventListener("pointercancel", onEnd);
    },
    [outputHeight],
  );

  const nudgeOutputHeight = useCallback((delta: number) => {
    setOutputHeight((current) => {
      const next = clamp(current + delta, 120, 520);
      writeStoredNumber(OUTPUT_HEIGHT_KEY, next);
      return next;
    });
  }, []);

  const resetOutputHeight = useCallback(() => {
    setOutputHeight(DEFAULT_OUTPUT_HEIGHT);
    writeStoredNumber(OUTPUT_HEIGHT_KEY, DEFAULT_OUTPUT_HEIGHT);
  }, []);

  const openQuickOpen = useCallback(() => {
    setPaletteMode("files");
    setPaletteOpen(true);
  }, []);

  const openCommandPalette = useCallback(() => {
    setPaletteMode("commands");
    setPaletteOpen(true);
  }, []);

  const shortcutHandlersRef = useRef({
    openCommandPalette,
    openQuickOpen,
    toggleLibrary,
    newTab,
    saveActive,
    saveActiveAs,
    openFile,
    openWorkspace,
    closeTab,
    reopenClosedTab,
    runActive,
    stopRun,
  });
  shortcutHandlersRef.current = {
    openCommandPalette,
    openQuickOpen,
    toggleLibrary,
    newTab,
    saveActive,
    saveActiveAs,
    openFile,
    openWorkspace,
    closeTab,
    reopenClosedTab,
    runActive,
    stopRun,
  };

  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      const ctrl = event.ctrlKey || event.metaKey;
      const key = event.key.toLowerCase();

      if (event.key === "F1") {
        event.preventDefault();
        setAboutOpen(true);
        return;
      }
      if (event.shiftKey && event.key === "F5") {
        event.preventDefault();
        void shortcutHandlersRef.current.stopRun();
        return;
      }
      if (!ctrl) return;

      if (key === "k") {
        event.preventDefault();
        shortcutHandlersRef.current.openCommandPalette();
      } else if (key === "p") {
        event.preventDefault();
        shortcutHandlersRef.current.openQuickOpen();
      } else if (key === "n" && !event.shiftKey) {
        event.preventDefault();
        shortcutHandlersRef.current.newTab();
      } else if (key === "s") {
        event.preventDefault();
        if (event.shiftKey) void shortcutHandlersRef.current.saveActiveAs();
        else void shortcutHandlersRef.current.saveActive();
      } else if (key === "o") {
        event.preventDefault();
        if (event.shiftKey) void shortcutHandlersRef.current.openWorkspace();
        else void shortcutHandlersRef.current.openFile();
      } else if (event.key === ",") {
        event.preventDefault();
        setSettingsOpen(true);
      } else if (key === "w") {
        event.preventDefault();
        const active = activeTabRef.current;
        if (active) shortcutHandlersRef.current.closeTab(active.id);
      } else if (key === "t" && event.shiftKey) {
        event.preventDefault();
        shortcutHandlersRef.current.reopenClosedTab();
      } else if (key === "b") {
        event.preventDefault();
        setSidebarView((view) => (view === "explorer" ? null : "explorer"));
      } else if (key === "l" && event.shiftKey) {
        event.preventDefault();
        shortcutHandlersRef.current.toggleLibrary();
      } else if (key === "j") {
        event.preventDefault();
        setOutputOpen((value) => !value);
      } else if (event.key === "Enter") {
        event.preventDefault();
        void shortcutHandlersRef.current.runActive();
      } else if (event.key === "Tab") {
        const list = tabsRef.current;
        if (list.length > 1) {
          event.preventDefault();
          const currentIndex = list.findIndex((tab) => tab.id === activeTabRef.current?.id);
          const step = event.shiftKey ? -1 : 1;
          const next = list[(currentIndex + step + list.length) % list.length];
          if (next) setActiveTabId(next.id);
        }
      } else if (key >= "1" && key <= "9" && !event.shiftKey && !event.altKey) {
        const index = Number(key) - 1;
        const target = tabsRef.current[index];
        if (target) {
          event.preventDefault();
          setActiveTabId(target.id);
        }
      }
    };

    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, []);

  const paletteItems = useMemo<PaletteItem[]>(() => {
    if (paletteMode === "files") {
      const items: PaletteItem[] = [];
      const seenPaths = new Set<string>();

      for (const tab of tabs) {
        if (tab.path) seenPaths.add(tab.path);
        items.push({
          id: `tab:${tab.id}`,
          label: tab.name,
          description: tab.path ? relativeName(tab.path, workspace) : "Open tab",
          action: () => setActiveTabId(tab.id),
        });
      }

      for (const entry of files) {
        if (entry.is_dir || seenPaths.has(entry.path)) continue;
        items.push({
          id: `file:${entry.path}`,
          label: baseName(entry.path),
          description: relativeName(entry.path, workspace),
          action: () => void openFile(entry.path),
        });
      }

      return items;
    }

    return [
      {
        id: "cmd:attach",
        label: mode === "ready" ? "Manage Roblox session" : "Attach to Roblox client",
        action: openAttachDialog,
      },
      {
        id: "cmd:run",
        label: running ? "Stop active run" : copy.runLabel,
        description: running ? "Stop active run" : canRun ? undefined : runDisabledReason,
        shortcut: running ? "Shift+F5" : "Ctrl+Enter",
        action: () => (running ? void stopRun() : void runActive()),
      },
      {
        id: "cmd:new",
        label: "New file",
        shortcut: "Ctrl+N",
        action: newTab,
      },
      {
        id: "cmd:open-workspace",
        label: "Open workspace…",
        shortcut: "Ctrl+Shift+O",
        action: () => void openWorkspace(),
      },
      {
        id: "cmd:open-file",
        label: "Open file…",
        shortcut: "Ctrl+O",
        action: () => void openFile(),
      },
      {
        id: "cmd:save",
        label: "Save active file",
        shortcut: "Ctrl+S",
        action: () => void saveActive(),
      },
      {
        id: "cmd:save-as",
        label: "Save active file as…",
        shortcut: "Ctrl+Shift+S",
        action: () => void saveActiveAs(),
      },
      {
        id: "cmd:toggle-explorer",
        label: sidebarView === "explorer" ? "Hide explorer" : "Show explorer",
        shortcut: "Ctrl+B",
        action: toggleExplorer,
      },
      {
        id: "cmd:toggle-library",
        label: sidebarView === "library" ? "Hide script library" : "Show script library (ScriptBlox)",
        description: "Search scripts by game or PlaceId",
        shortcut: "Ctrl+Shift+L",
        action: toggleLibrary,
      },
      {
        id: "cmd:toggle-output",
        label: outputOpen ? "Hide output panel" : "Show output panel",
        shortcut: "Ctrl+J",
        action: () => setOutputOpen((value) => !value),
      },
      {
        id: "cmd:clear-console",
        label: "Clear console output",
        action: clearConsole,
      },
      {
        id: "cmd:reopen-tab",
        label: "Reopen closed tab",
        shortcut: "Ctrl+Shift+T",
        action: reopenClosedTab,
      },
      {
        id: "cmd:settings",
        label: "Open settings",
        shortcut: "Ctrl+,",
        action: () => setSettingsOpen(true),
      },
      {
        id: "cmd:about",
        label: "About Exeki External",
        shortcut: "F1",
        action: () => setAboutOpen(true),
      },
    ];
  }, [
    paletteMode,
    tabs,
    files,
    workspace,
    mode,
    canRun,
    copy.runLabel,
    running,
    runDisabledReason,
    sidebarView,
    toggleExplorer,
    toggleLibrary,
    outputOpen,
    openAttachDialog,
    runActive,
    stopRun,
    newTab,
    openWorkspace,
    openFile,
    saveActive,
    saveActiveAs,
    clearConsole,
    reopenClosedTab,
  ]);

  const gridStyle = { "--explorer-width": `${explorerWidth}px` } as CSSProperties;
  const stackStyle = { "--output-height": `${outputHeight}px` } as CSSProperties;

  return (
    <main className="app-shell">
      <TitleBar
        desktop={desktop}
        mode={mode}
        pid={attachStatus?.pid ?? null}
        maximized={maximized}
        onOpenRuntime={openAttachDialog}
        onAbout={() => setAboutOpen(true)}
        onMinimize={() => {
          void appWindow?.minimize().catch(() => undefined);
        }}
        onToggleMaximize={() => {
          void appWindow?.toggleMaximize().catch(() => undefined);
        }}
        onClose={requestWindowClose}
      />

      <WorkspaceBar
        workspace={workspace}
        recentWorkspaces={recentWorkspaces}
        activeName={activeTab?.name ?? null}
        activeDirty={Boolean(activeTab?.dirty)}
        onOpenWorkspace={() => void openWorkspace()}
        onOpenRecentWorkspace={(path) => void openRecentWorkspace(path)}
        onOpenFile={() => void openFile()}
        onSave={() => void saveActive()}
        onQuickOpen={openQuickOpen}
        onOpenSettings={() => setSettingsOpen(true)}
      />

      <div className="workspace-body">
        <ActivityRail
          explorerOpen={sidebarView === "explorer"}
          libraryOpen={sidebarView === "library"}
          onToggleExplorer={toggleExplorer}
          onToggleLibrary={toggleLibrary}
          onQuickOpen={openQuickOpen}
          onOpenSettings={() => setSettingsOpen(true)}
          onOpenAbout={() => setAboutOpen(true)}
        />

        <div className="main-grid" data-explorer={sidebarOpen} style={gridStyle}>
          {sidebarOpen ? (
            <>
              <button
                type="button"
                className="explorer-scrim"
                aria-label="Close sidebar"
                onClick={closeSidebar}
              />
              <aside className="explorer-pane" aria-label={sidebarView === "library" ? "Script library" : "Explorer"}>
                {sidebarView === "library" ? (
                  <ScriptLibrary
                    canExecute={mode === "ready"}
                    running={running}
                    onClose={closeSidebar}
                    onOpenScript={(script) => openLibraryScript(script, false)}
                    onExecuteScript={(script) => openLibraryScript(script, true)}
                    onNotify={notify}
                  />
                ) : (
                  <Explorer
                    workspace={workspace}
                    files={files}
                    loading={filesLoading}
                    error={filesError}
                    activePath={activeTab?.path ?? null}
                    recentWorkspaces={recentWorkspaces}
                    onOpenWorkspace={() => void openWorkspace()}
                    onOpenRecentWorkspace={(path) => void openRecentWorkspace(path)}
                    onOpenFile={(path) => void openFile(path)}
                    onRefresh={() => void refreshTree()}
                    onCollapse={closeSidebar}
                  />
                )}
              </aside>
              <ResizeHandle
                orientation="vertical"
                label="Resize explorer"
                className="explorer-resize"
                onPointerDown={startExplorerResize}
                onNudge={nudgeExplorerWidth}
                onReset={resetExplorerWidth}
              />
            </>
          ) : null}

          <div className="editor-stack" style={stackStyle}>
            <EditorPane
              tabs={tabs}
              activeTab={activeTab}
              workspace={workspace}
              running={running}
              runLabel={copy.runLabel}
              canRun={canRun}
              runDisabledReason={runDisabledReason}
              settings={settings}
              problems={problems}
              reveal={reveal}
              onSelectTab={setActiveTabId}
              onCloseTab={closeTab}
              onCloseOthers={closeOthers}
              onCloseRight={closeRight}
              onNewTab={newTab}
              onOpenFile={() => void openFile()}
              onOpenWorkspace={() => void openWorkspace()}
              onChange={handleEditorChange}
              onRun={() => void runActive()}
              onStop={() => void stopRun()}
              onSave={() => void saveActive()}
              onCursor={setCursor}
              onRevealProblems={revealProblemsTab}
              onNotify={notify}
            />

            {outputOpen ? (
              <>
                <ResizeHandle
                  orientation="horizontal"
                  label="Resize output panel"
                  onPointerDown={startOutputResize}
                  onNudge={nudgeOutputHeight}
                  onReset={resetOutputHeight}
                />
                <OutputPanel
                  output={output}
                  trimmedCount={trimmedCount}
                  settings={settings}
                  activeView={activeOutputView}
                  onViewChange={setActiveOutputView}
                  onClose={() => setOutputOpen(false)}
                  onClear={clearConsole}
                  onRevealProblem={revealProblem}
                  onNotify={notify}
                />
              </>
            ) : null}
          </div>
        </div>
      </div>

      {!outputOpen ? (
        <button
          type="button"
          className="reopen-output"
          title="Show output panel (Ctrl+J)"
          onClick={() => setOutputOpen(true)}
        >
          <Terminal size={13} aria-hidden="true" />
          Output
          {errorCount > 0 ? <span className="reopen-output-count">{errorCount}</span> : null}
        </button>
      ) : null}

      <StatusBar
        runLabel={runStatus.label}
        runTone={runStatus.tone}
        workspace={workspace}
        activeName={activeTab?.name ?? null}
        activePath={activeTab?.path ?? null}
        activeDirty={Boolean(activeTab?.dirty)}
        cursor={cursor}
        settings={settings}
        outputOpen={outputOpen}
        onFontSize={(fontSize) => updateSettings({ fontSize })}
        onToggleOutput={() => setOutputOpen((value) => !value)}
      />

      <ToastHost toasts={toasts} onDismiss={dismissToast} />

      <AttachDialog
        open={attachOpen}
        desktop={desktop}
        status={attachStatus}
        processes={robloxProcesses}
        selectedPid={selectedPid}
        loading={processesLoading}
        error={processesError}
        attachError={attachError}
        attaching={attaching}
        onClose={() => setAttachOpen(false)}
        onRefresh={() => void refreshProcesses()}
        onSelectPid={setSelectedPid}
        onAttach={() => void attachToRoblox()}
        onDetach={() => void detachFromRoblox()}
      />

      <SettingsDialog
        open={settingsOpen}
        settings={settings}
        workspace={workspace}
        recentWorkspaces={recentWorkspaces}
        onChange={updateSettings}
        onReset={resetSettings}
        onClose={() => setSettingsOpen(false)}
        onOpenWorkspace={() => {
          setSettingsOpen(false);
          void openWorkspace();
        }}
        onOpenRecentWorkspace={(path) => {
          setSettingsOpen(false);
          void openRecentWorkspace(path);
        }}
      />

      <AboutDialog
        open={aboutOpen}
        onClose={() => setAboutOpen(false)}
        onOpenSettings={() => {
          setAboutOpen(false);
          setSettingsOpen(true);
        }}
      />

      <CommandPalette
        open={paletteOpen}
        mode={paletteMode}
        items={paletteItems}
        onModeChange={setPaletteMode}
        onClose={() => setPaletteOpen(false)}
      />

      <ConfirmDialog state={confirmState} onClose={() => setConfirmState(null)} />
    </main>
  );
}
