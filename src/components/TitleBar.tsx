import { CircleHelp, Copy, Minus, Square, X } from "lucide-react";
import { BrandMark } from "./BrandMark";
import { runtimeCopy, type RuntimeMode } from "../lib/runtimeCopy";

type TitleBarProps = {
  desktop: boolean;
  mode: RuntimeMode;
  pid: number | null;
  maximized: boolean;
  onOpenRuntime: () => void;
  onAbout: () => void;
  onMinimize: () => void;
  onToggleMaximize: () => void;
  onClose: () => void;
};

export function TitleBar({
  desktop,
  mode,
  pid,
  maximized,
  onOpenRuntime,
  onAbout,
  onMinimize,
  onToggleMaximize,
  onClose,
}: TitleBarProps) {
  const copy = runtimeCopy[mode];

  return (
    <header
      className="titlebar"
      data-tauri-drag-region
      onDoubleClick={(event) => {
        if (!desktop) return;
        if ((event.target as HTMLElement).closest("button")) return;
        onToggleMaximize();
      }}
    >
      <div className="titlebar-left" data-tauri-drag-region>
        <button
          type="button"
          className="brand-lockup"
          aria-label="About Exeki External"
          title="About Exeki External"
          onClick={onAbout}
        >
          <BrandMark size={20} />
          <span className="brand-word">exeki</span>
          <span className="brand-badge">EXTERNAL</span>
        </button>
      </div>

      <div className="titlebar-center" data-tauri-drag-region>
        <button
          type="button"
          className="runtime-chip"
          data-mode={mode}
          aria-haspopup="dialog"
          title={`${copy.chip} — ${copy.limits}`}
          onClick={onOpenRuntime}
        >
          <span className="runtime-dot" aria-hidden="true" />
          <span className="runtime-chip-label">{copy.chip}</span>
          <span className="runtime-chip-short">{copy.shortChip}</span>
          {pid ? <span className="runtime-pid">PID {pid}</span> : null}
        </button>
      </div>

      <div className="titlebar-right">
        <button
          type="button"
          className="icon-btn titlebar-help"
          aria-label="About Exeki External"
          title="About Exeki External"
          onClick={onAbout}
        >
          <CircleHelp size={16} />
        </button>

        {desktop ? (
          <div className="window-controls">
            <button type="button" className="window-btn" aria-label="Minimize" title="Minimize" onClick={onMinimize}>
              <Minus size={14} />
            </button>
            <button
              type="button"
              className="window-btn"
              aria-label={maximized ? "Restore" : "Maximize"}
              title={maximized ? "Restore" : "Maximize"}
              onClick={onToggleMaximize}
            >
              {maximized ? <Copy size={12} /> : <Square size={11} />}
            </button>
            <button type="button" className="window-btn window-close" aria-label="Close" title="Close" onClick={onClose}>
              <X size={14} />
            </button>
          </div>
        ) : null}
      </div>
    </header>
  );
}
