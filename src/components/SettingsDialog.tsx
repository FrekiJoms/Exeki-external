import { RotateCcw } from "lucide-react";
import { Modal } from "./Modal";
import { ShortcutList } from "./KeyboardShortcuts";
import { DEFAULT_SETTINGS } from "../lib/settings";
import { prettyPath } from "../lib/format";
import type { Settings } from "../types";

type SettingsDialogProps = {
  open: boolean;
  settings: Settings;
  workspace: string;
  recentWorkspaces: string[];
  onChange: (patch: Partial<Settings>) => void;
  onReset: () => void;
  onClose: () => void;
  onOpenWorkspace: () => void;
  onOpenRecentWorkspace: (path: string) => void;
};

export function SettingsDialog({
  open,
  settings,
  workspace,
  recentWorkspaces,
  onChange,
  onReset,
  onClose,
  onOpenWorkspace,
  onOpenRecentWorkspace,
}: SettingsDialogProps) {
  return (
    <Modal
      open={open}
      onClose={onClose}
      title="Settings"
      eyebrow="Preferences"
      width={620}
      footer={
        <>
          <button type="button" className="btn btn-quiet" onClick={onReset}>
            <RotateCcw size={13} aria-hidden="true" />
            Reset defaults
          </button>
          <span className="modal-foot-spacer" />
          <button type="button" className="btn btn-primary" onClick={onClose}>
            Done
          </button>
        </>
      }
    >
      <section className="settings-section" aria-labelledby="settings-editor">
        <div className="settings-heading">
          <h3 id="settings-editor">Editor</h3>
          <span>Monaco · Luau</span>
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Font size</span>
            <span className="field-help">11–22 px. Synced with the desktop preference store.</span>
          </div>
          <div className="range-control">
            <input
              type="range"
              min={11}
              max={22}
              step={1}
              value={settings.fontSize}
              aria-label="Editor font size"
              onChange={(event) => onChange({ fontSize: Number(event.target.value) })}
            />
            <output>{settings.fontSize}px</output>
          </div>
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Tab size</span>
            <span className="field-help">Indentation width in spaces.</span>
          </div>
          <Segmented
            value={String(settings.tabSize)}
            options={["2", "4", "8"]}
            onChange={(value) => onChange({ tabSize: Number(value) })}
            ariaLabel="Tab size"
          />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Word wrap</span>
            <span className="field-help">Wrap long lines at the editor viewport.</span>
          </div>
          <Segmented
            value={settings.wordWrap}
            options={["off", "on"]}
            labels={{ off: "Off", on: "On" }}
            onChange={(value) => onChange({ wordWrap: value as Settings["wordWrap"] })}
            ariaLabel="Word wrap"
          />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Minimap</span>
            <span className="field-help">Show the compact file overview.</span>
          </div>
          <Switch checked={settings.minimap} onChange={(checked) => onChange({ minimap: checked })} label="Minimap" />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Line numbers</span>
            <span className="field-help">Show the gutter line numbers.</span>
          </div>
          <Switch
            checked={settings.lineNumbers}
            onChange={(checked) => onChange({ lineNumbers: checked })}
            label="Line numbers"
          />
        </div>
      </section>

      <section className="settings-section" aria-labelledby="settings-output">
        <div className="settings-heading">
          <h3 id="settings-output">Output</h3>
          <span>Console behavior</span>
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Auto-scroll</span>
            <span className="field-help">Follow new output unless you scroll up.</span>
          </div>
          <Switch checked={settings.autoScroll} onChange={(checked) => onChange({ autoScroll: checked })} label="Auto-scroll" />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Timestamps</span>
            <span className="field-help">Show the local time beside each line.</span>
          </div>
          <Switch
            checked={settings.timestamps}
            onChange={(checked) => onChange({ timestamps: checked })}
            label="Timestamps"
          />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Clear output before each run</span>
            <span className="field-help">Keep the console focused on the current run.</span>
          </div>
          <Switch
            checked={settings.clearOnRun}
            onChange={(checked) => onChange({ clearOnRun: checked })}
            label="Clear output before each run"
          />
        </div>
      </section>

      <section className="settings-section" aria-labelledby="settings-appearance">
        <div className="settings-heading">
          <h3 id="settings-appearance">Appearance</h3>
          <span>Layout and motion</span>
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Density</span>
            <span className="field-help">Adjusts row height and spacing across the shell.</span>
          </div>
          <Segmented
            value={settings.density}
            options={["comfortable", "compact"]}
            labels={{ comfortable: "Comfortable", compact: "Compact" }}
            onChange={(value) => onChange({ density: value as Settings["density"] })}
            ariaLabel="Interface density"
          />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Motion</span>
            <span className="field-help">System follows the Windows reduced-motion setting.</span>
          </div>
          <select
            className="select"
            value={settings.reducedMotion}
            aria-label="Motion"
            onChange={(event) => onChange({ reducedMotion: event.target.value as Settings["reducedMotion"] })}
          >
            <option value="system">Follow system</option>
            <option value="reduce">Reduce motion</option>
            <option value="full">Full motion</option>
          </select>
        </div>
      </section>

      <section className="settings-section" aria-labelledby="settings-workspace">
        <div className="settings-heading">
          <h3 id="settings-workspace">Workspace</h3>
          <span title={workspace || undefined}>{workspace ? prettyPath(workspace) : "No workspace open"}</span>
        </div>
        <div className="settings-row">
          <div className="settings-label">
            <span>Current folder</span>
            <span className="field-help" title={workspace || undefined}>
              {workspace || "Open a folder to browse .luau and .lua files."}
            </span>
          </div>
          <button type="button" className="btn btn-secondary btn-sm" onClick={onOpenWorkspace}>
            Open workspace
          </button>
        </div>
        {recentWorkspaces.length ? (
          <div className="settings-recent">
            <span className="menu-label">Recent workspaces</span>
            {recentWorkspaces.slice(0, 5).map((path) => (
              <button
                key={path}
                type="button"
                className="settings-recent-row"
                title={path}
                onClick={() => onOpenRecentWorkspace(path)}
              >
                <span>{prettyPath(path)}</span>
              </button>
            ))}
          </div>
        ) : null}
      </section>

      <details className="settings-accordion">
        <summary>Keyboard shortcuts</summary>
        <ShortcutList />
      </details>

      <p className="settings-note">
        Defaults: {DEFAULT_SETTINGS.fontSize}px editor text, no minimap, word wrap off. UI preferences
        are stored locally in this app.
      </p>
    </Modal>
  );
}

function Switch({
  checked,
  onChange,
  label,
}: {
  checked: boolean;
  onChange: (checked: boolean) => void;
  label: string;
}) {
  return (
    <button
      type="button"
      role="switch"
      aria-checked={checked}
      aria-label={label}
      className={`switch ${checked ? "is-on" : ""}`}
      onClick={() => onChange(!checked)}
    >
      <span className="switch-thumb" />
      <span className="switch-label">{checked ? "On" : "Off"}</span>
    </button>
  );
}

function Segmented({
  value,
  options,
  labels,
  onChange,
  ariaLabel,
}: {
  value: string;
  options: string[];
  labels?: Record<string, string>;
  onChange: (value: string) => void;
  ariaLabel: string;
}) {
  return (
    <div className="segmented" role="group" aria-label={ariaLabel}>
      {options.map((option) => (
        <button
          key={option}
          type="button"
          className={`segment ${value === option ? "is-active" : ""}`}
          aria-pressed={value === option}
          onClick={() => onChange(option)}
        >
          {labels?.[option] ?? option}
        </button>
      ))}
    </div>
  );
}
