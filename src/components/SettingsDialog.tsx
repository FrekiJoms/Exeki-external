import { useState } from "react";
import { RotateCcw } from "lucide-react";
import { Modal } from "./Modal";
import { ShortcutList } from "./KeyboardShortcuts";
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
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Font size</span>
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
          </div>
          <Switch checked={settings.minimap} onChange={(checked) => onChange({ minimap: checked })} label="Minimap" />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Line numbers</span>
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
          <h3 id="settings-output">Run & Output</h3>
        </div>

        <div className="settings-row" title="Auto-save existing workspace files before running">
          <div className="settings-label">
            <span>Save before run</span>
          </div>
          <Switch
            checked={settings.saveBeforeRun}
            onChange={(checked) => onChange({ saveBeforeRun: checked })}
            label="Save before run"
          />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Open output on run</span>
          </div>
          <Switch
            checked={settings.openOutputOnRun}
            onChange={(checked) => onChange({ openOutputOnRun: checked })}
            label="Open output on run"
          />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Clear output on run</span>
          </div>
          <Switch
            checked={settings.clearOnRun}
            onChange={(checked) => onChange({ clearOnRun: checked })}
            label="Clear output on run"
          />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Auto-scroll</span>
          </div>
          <Switch checked={settings.autoScroll} onChange={(checked) => onChange({ autoScroll: checked })} label="Auto-scroll" />
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Timestamps</span>
          </div>
          <Switch
            checked={settings.timestamps}
            onChange={(checked) => onChange({ timestamps: checked })}
            label="Timestamps"
          />
        </div>
      </section>

      <section className="settings-section" aria-labelledby="settings-appearance">
        <div className="settings-heading">
          <h3 id="settings-appearance">Appearance</h3>
        </div>

        <div className="settings-row">
          <div className="settings-label">
            <span>Density</span>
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
          <span title={workspace || undefined}>{workspace ? prettyPath(workspace) : "None"}</span>
        </div>
        <div className="settings-row">
          <div className="settings-label">
            <span>Current folder</span>
          </div>
          <button type="button" className="btn btn-secondary btn-sm" onClick={onOpenWorkspace}>
            Open folder
          </button>
        </div>
        {recentWorkspaces.length ? (
          <div className="settings-recent">
            <span className="menu-label">Recent</span>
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
  const [interacted, setInteracted] = useState(false);

  return (
    <button
      type="button"
      role="switch"
      aria-checked={checked}
      aria-label={label}
      data-on={checked ? "true" : "false"}
      className={`switch t-toggle ${checked ? "is-on" : ""} ${interacted ? "is-init" : ""}`}
      onClick={() => {
        setInteracted(true);
        onChange(!checked);
      }}
    >
      <span className="switch-thumb t-toggle-thumb" />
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
