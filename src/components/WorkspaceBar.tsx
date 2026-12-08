import { memo, useCallback, useEffect, useRef, useState } from "react";
import { ChevronDown, Clock3, Folder, FolderOpen, Search, Save, Settings2 } from "lucide-react";
import { baseName, prettyPath, readMotionMs } from "../lib/format";

type WorkspaceBarProps = {
  workspace: string;
  recentWorkspaces: string[];
  activeName: string | null;
  activeDirty: boolean;
  onOpenWorkspace: () => void;
  onOpenRecentWorkspace: (path: string) => void;
  onOpenFile: () => void;
  onSave: () => void;
  onQuickOpen: () => void;
  onOpenSettings: () => void;
};

export const WorkspaceBar = memo(function WorkspaceBar({
  workspace,
  recentWorkspaces,
  activeName,
  activeDirty,
  onOpenWorkspace,
  onOpenRecentWorkspace,
  onOpenFile,
  onSave,
  onQuickOpen,
  onOpenSettings,
}: WorkspaceBarProps) {
  const [menuState, setMenuState] = useState<"closed" | "open" | "closing">("closed");
  const closeTimerRef = useRef<number | null>(null);
  const name = workspace ? baseName(workspace) : "Open workspace";

  const clearCloseTimer = useCallback(() => {
    if (closeTimerRef.current !== null) {
      window.clearTimeout(closeTimerRef.current);
      closeTimerRef.current = null;
    }
  }, []);

  const openMenu = useCallback(() => {
    clearCloseTimer();
    setMenuState("open");
  }, [clearCloseTimer]);

  const closeMenu = useCallback(() => {
    clearCloseTimer();
    setMenuState((current) => {
      if (current === "closed") return current;
      const delay = readMotionMs("--dropdown-close-dur", 150);
      if (delay <= 0) return "closed";
      closeTimerRef.current = window.setTimeout(() => {
        closeTimerRef.current = null;
        setMenuState("closed");
      }, delay);
      return "closing";
    });
  }, [clearCloseTimer]);

  useEffect(() => () => clearCloseTimer(), [clearCloseTimer]);

  useEffect(() => {
    if (menuState !== "open") return;
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") closeMenu();
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [menuState, closeMenu]);

  const pickWorkspace = () => {
    closeMenu();
    onOpenWorkspace();
  };

  return (
    <div className="workspace-bar">
      <div className="workspace-switcher">
        <button
          type="button"
          className="workspace-crumb"
          aria-haspopup="menu"
          aria-expanded={menuState === "open"}
          title={workspace || "Open a workspace"}
          onClick={() => (menuState === "open" ? closeMenu() : openMenu())}
        >
          <Folder size={15} />
          <span>{name}</span>
          <ChevronDown size={13} className={`crumb-chevron ${menuState === "open" ? "is-open" : ""}`} />
        </button>

        {menuState !== "closed" ? (
          <>
            {menuState === "open" ? (
              <div className="popover-backdrop" onPointerDown={closeMenu} />
            ) : null}
            <div
              className={`popover workspace-menu t-dropdown ${menuState === "open" ? "is-open" : "is-closing"}`}
              data-origin="top-left"
              role="menu"
              aria-label="Workspace"
            >
              <span className="menu-label">Workspace</span>
              <button type="button" role="menuitem" className="menu-item" onClick={pickWorkspace}>
                <FolderOpen size={14} />
                <span>Open workspace…</span>
                <kbd>Ctrl+Shift+O</kbd>
              </button>
              {recentWorkspaces.length ? (
                <>
                  <span className="menu-label menu-label-spaced">Recent</span>
                  {recentWorkspaces.map((path) => (
                    <button
                      key={path}
                      type="button"
                      role="menuitem"
                      className="menu-item menu-item-path"
                      title={path}
                      onClick={() => {
                        closeMenu();
                        onOpenRecentWorkspace(path);
                      }}
                    >
                      <Clock3 size={13} />
                      <span className="menu-path-name">{baseName(path)}</span>
                      <span className="menu-path-detail">{prettyPath(path)}</span>
                    </button>
                  ))}
                </>
              ) : (
                <span className="menu-empty">No recent folders</span>
              )}
              <div className="menu-separator" />
              <button type="button" role="menuitem" className="menu-item" onClick={() => { closeMenu(); onOpenSettings(); }}>
                <Settings2 size={14} />
                <span>Preferences</span>
                <kbd>Ctrl+,</kbd>
              </button>
            </div>
          </>
        ) : null}
      </div>

      <div className="workspace-actions">
        <button
          type="button"
          className="bar-action"
          title={workspace ? "Open file (Ctrl+O)" : "Open a workspace first"}
          onClick={onOpenFile}
          disabled={!workspace}
        >
          <FolderOpen size={14} />
          <span className="bar-action-label">Open file</span>
        </button>
        <button
          type="button"
          className="bar-action"
          title={activeName ? `Save ${activeName} (Ctrl+S)` : "Save (Ctrl+S)"}
          onClick={onSave}
          disabled={!activeName}
        >
          <Save size={14} />
          <span className="bar-action-label">Save</span>
          {activeDirty ? <span className="unsaved-dot" aria-label="Unsaved changes" /> : null}
        </button>
      </div>

      <button type="button" className="quick-open-trigger" onClick={onQuickOpen} title="Quick open (Ctrl+P)">
        <Search size={14} />
        <span>Search files</span>
        <kbd>Ctrl+P</kbd>
      </button>
    </div>
  );
});
