import { memo } from "react";
import { Minus, PanelBottom, Plus, ShieldCheck } from "lucide-react";
import type { CursorInfo, Settings } from "../types";

export type RunTone = "idle" | "running" | "success" | "warning" | "error";

type StatusBarProps = {
  runLabel: string;
  runTone: RunTone;
  workspace: string;
  activeName: string | null;
  activePath: string | null;
  activeDirty: boolean;
  cursor: CursorInfo;
  settings: Settings;
  outputOpen: boolean;
  privacy: string;
  onFontSize: (size: number) => void;
  onToggleOutput: () => void;
};

export const StatusBar = memo(function StatusBar({
  runLabel,
  runTone,
  workspace,
  activeName,
  activePath,
  activeDirty,
  cursor,
  settings,
  outputOpen,
  privacy,
  onFontSize,
  onToggleOutput,
}: StatusBarProps) {
  const workspaceName = workspace
    ? workspace.replaceAll("\\", "/").split("/").filter(Boolean).at(-1)
    : null;

  return (
    <footer className="status-bar">
      <div className="status-left">
        <span className={`run-status run-${runTone}`} title={runLabel}>
          <span className="status-dot" aria-hidden="true" />
          <span className="run-status-label">{runLabel}</span>
        </span>
        <span className="status-separator" />
        <span className="status-file" title={activePath ?? activeName ?? "No file open"}>
          {workspaceName ? <span className="status-workspace">{workspaceName}</span> : null}
          {workspaceName && activeName ? <span className="status-slash">/</span> : null}
          {activeName ? (
            <span className="status-filename">
              {activeName}
              {activeDirty ? <span className="unsaved-dot" aria-label="Unsaved changes" /> : null}
            </span>
          ) : (
            <span className="status-filename muted">No file open</span>
          )}
        </span>
      </div>

      <div className="status-right">
        <span className="status-privacy" title={privacy}>
          <ShieldCheck size={12} aria-hidden="true" />
          <span className="privacy-label">No cloud sync</span>
        </span>
        {activeName ? (
          <span className="status-cursor">
            {cursor.selection > 0 ? `${cursor.selection} selected · ` : ""}
            Ln {cursor.line}, Col {cursor.column}
          </span>
        ) : null}
        <span className="status-meta status-meta-optional">UTF-8</span>
        <span className="status-meta status-meta-optional">Luau</span>
        <div className="status-font" aria-label="Editor font size">
          <button
            type="button"
            className="status-button"
            aria-label="Decrease editor font size"
            title="Decrease editor font size"
            onClick={() => onFontSize(Math.max(11, settings.fontSize - 1))}
          >
            <Minus size={12} aria-hidden="true" />
          </button>
          <span className="status-font-value">{settings.fontSize}px</span>
          <button
            type="button"
            className="status-button"
            aria-label="Increase editor font size"
            title="Increase editor font size"
            onClick={() => onFontSize(Math.min(22, settings.fontSize + 1))}
          >
            <Plus size={12} aria-hidden="true" />
          </button>
        </div>
        <button
          type="button"
          className="status-button status-panel-toggle"
          aria-label={outputOpen ? "Hide output panel" : "Show output panel"}
          aria-pressed={outputOpen}
          title="Toggle output panel (Ctrl+J)"
          onClick={onToggleOutput}
        >
          <PanelBottom size={13} aria-hidden="true" />
        </button>
      </div>
    </footer>
  );
});
