import { BookOpen, Cpu, ShieldCheck } from "lucide-react";
import { BrandMark } from "./BrandMark";
import { Modal } from "./Modal";
import { SHORTCUTS } from "./KeyboardShortcuts";
import { APP_NAME, APP_VERSION, TARGET_PROFILE } from "../version";
import { attachRiskNote } from "../lib/runtimeCopy";

type AboutDialogProps = {
  open: boolean;
  onClose: () => void;
  onOpenSettings: () => void;
};

export function AboutDialog({ open, onClose, onOpenSettings }: AboutDialogProps) {
  return (
    <Modal
      open={open}
      onClose={onClose}
      title="About Exeki External"
      eyebrow="Luau workspace"
      width={560}
      footer={
        <>
          <button type="button" className="btn btn-quiet" onClick={onOpenSettings}>
            Settings
          </button>
          <button type="button" className="btn btn-primary" onClick={onClose}>
            Done
          </button>
        </>
      }
    >
      <div className="about-hero">
        <span className="about-mark">
          <BrandMark size={52} />
        </span>
        <div>
          <h3>
            exeki <span className="brand-badge">EXTERNAL</span>
          </h3>
          <p>Version {APP_VERSION} · Windows x64</p>
        </div>
      </div>

      <p className="about-copy">
        A dense Windows workspace for writing Luau, running it in an isolated local sandbox, and
        optionally executing through an externally attached Roblox client.
      </p>

      <div className="about-cards">
        <article className="info-card">
          <ShieldCheck size={16} aria-hidden="true" />
          <h4>Local sandbox</h4>
          <p>
            A fresh Luau VM in a separate worker. 5 second wall-clock limit, 256 MB job memory cap,
            and no host filesystem, process, network, or game-client APIs.
          </p>
        </article>
        <article className="info-card">
          <Cpu size={16} aria-hidden="true" />
          <h4>Roblox attach</h4>
          <p>
            An external injector manually maps a payload into the selected client without a
            LoadLibrary loader entry. Stop is cooperative and execution is version-specific.
          </p>
        </article>
      </div>

      <div className="about-meta">
        <span>
          <BookOpen size={13} aria-hidden="true" />
          {TARGET_PROFILE}
        </span>
        <span title={attachRiskNote}>Attach only to clients you control.</span>
      </div>

      <details className="settings-accordion">
        <summary>Keyboard shortcuts ({SHORTCUTS.length})</summary>
        <div className="shortcut-list">
          {SHORTCUTS.map((shortcut) => (
            <div className="shortcut-row" key={`${shortcut.group}-${shortcut.label}`}>
              <span className="shortcut-label">
                <span className="shortcut-group">{shortcut.group}</span>
                {shortcut.label}
              </span>
              <span className="shortcut-keys">
                {shortcut.keys.map((key, index) => (
                  <span key={key} className="shortcut-key-group">
                    {index > 0 ? <span className="shortcut-plus">+</span> : null}
                    <kbd>{key}</kbd>
                  </span>
                ))}
              </span>
            </div>
          ))}
        </div>
      </details>

      <p className="about-fineprint">
        {APP_NAME} stores preferences locally. No account, telemetry, or cloud sync is used.
      </p>
    </Modal>
  );
}
