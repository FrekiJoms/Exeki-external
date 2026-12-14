import { CircleHelp, Library, PanelLeft, Search, Settings2 } from "lucide-react";

type ActivityRailProps = {
  explorerOpen: boolean;
  libraryOpen: boolean;
  onToggleExplorer: () => void;
  onToggleLibrary: () => void;
  onQuickOpen: () => void;
  onOpenSettings: () => void;
  onOpenAbout: () => void;
};

export function ActivityRail({
  explorerOpen,
  libraryOpen,
  onToggleExplorer,
  onToggleLibrary,
  onQuickOpen,
  onOpenSettings,
  onOpenAbout,
}: ActivityRailProps) {
  return (
    <nav className="activity-rail" aria-label="Primary">
      <button
        type="button"
        className="rail-item"
        aria-label="Toggle explorer"
        title="Explorer (Ctrl+B)"
        aria-pressed={explorerOpen}
        onClick={onToggleExplorer}
      >
        <PanelLeft size={18} />
        {explorerOpen ? <span className="rail-indicator" aria-hidden="true" /> : null}
      </button>
      <button
        type="button"
        className="rail-item"
        aria-label="Toggle script library"
        title="Script library (Ctrl+Shift+L)"
        aria-pressed={libraryOpen}
        onClick={onToggleLibrary}
      >
        <Library size={18} />
        {libraryOpen ? <span className="rail-indicator" aria-hidden="true" /> : null}
      </button>
      <button
        type="button"
        className="rail-item"
        aria-label="Quick open"
        title="Quick open (Ctrl+P)"
        onClick={onQuickOpen}
      >
        <Search size={18} />
      </button>
      <div className="rail-spacer" />
      <button
        type="button"
        className="rail-item"
        aria-label="Settings"
        title="Settings (Ctrl+,)"
        onClick={onOpenSettings}
      >
        <Settings2 size={18} />
      </button>
      <button
        type="button"
        className="rail-item"
        aria-label="About Exeki External"
        title="About Exeki External"
        onClick={onOpenAbout}
      >
        <CircleHelp size={18} />
      </button>
    </nav>
  );
}
