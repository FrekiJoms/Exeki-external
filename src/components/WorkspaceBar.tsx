import { memo, useEffect, useState } from "react";
import { ChevronDown, Clock3, Cpu, Folder, FolderOpen, Search, Save, Settings2 } from "lucide-react";
import { baseName, prettyPath } from "../lib/format";
import type { RuntimeMode } from "../lib/runtimeCopy";

type WorkspaceBarProps = {
  workspace: string;
  recentWorkspaces: string[];
  activeName: string | null;
  activeDirty: boolean;
  mode: RuntimeMode;
  onOpenWorkspace: () => void;
  onOpenRecentWorkspace: (path: string) => void;
  onOpenFile: () => void;
  onSave: () => void;
  onOpenRuntime: () => void;
  onQuickOpen: () => void;
  onOpenSettings: () => void;
};

export const WorkspaceBar = memo(function WorkspaceBar({
  workspace,
  recentWorkspaces,
  activeName,
  activeDirty,
  mode,
  onOpenWorkspace,
  onOpenRecentWorkspace,
  onOpenFile,
  onSave,
  onOpenRuntime,
  onQuickOpen,
  onOpenSettings,
}: WorkspaceBarProps) {
  const [menuOpen, setMenuOpen] = useState(false);
  const name = workspace ? baseName(workspace) : "Open workspace";

  useEffect(() => {
    if (!menuOpen) return;
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") setMenuOpen(false);
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [menuOpen]);

  const pickWorkspace = () => {
    setMenuOpen(false);
    onOpenWorkspace();
  };

  return (
    <div className="workspace-bar">
      <div className="workspace-switcher">
        <button
          type="button"
          className="workspace-crumb"
          aria-haspopup="menu"
          aria-expanded={menuOpen}
          title={workspace || "Open a workspace"}
          onClick={() => setMenuOpen((value) => !value)}
        >
          <Folder size={15} />
          <span>{name}</span>
          <ChevronDown size={13} className="crumb-chevron" />
        </button>

        {menuOpen ? (
          <>
            <div className="popover-backdrop" onPointerDown={() => setMenuOpen(false)} />
            <div className="popover workspace-menu" role="menu" aria-label="Workspace">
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
                        setMenuOpen(false);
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
                <span className="menu-empty">No recent workspaces yet.</span>
              )}
              <div className="menu-separator" />
              <button type="button" role="menuitem" className="menu-item" onClick={() => { setMenuOpen(false); onOpenSettings(); }}>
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
        <button
          type="button"
          className={`bar-action ${mode === "ready" ? "bar-action-ready" : ""}`}
          title={mode === "ready" ? "Manage Roblox session" : "Attach to a running Roblox client"}
          onClick={onOpenRuntime}
        >
          <Cpu size={14} />
          <span className="bar-action-label">
            {mode === "ready" ? "Roblox session" : mode === "attaching" ? "Attaching…" : "Attach Roblox"}
          </span>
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
