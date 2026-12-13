import { BookOpen } from "lucide-react";
import { BrandMark } from "./BrandMark";
import { Modal } from "./Modal";
import { SHORTCUTS } from "./KeyboardShortcuts";
import { APP_AUTHOR, APP_VERSION, TARGET_PROFILE } from "../version";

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
      width={500}
      footer={
        <>
          <button type="button" className="btn btn-quiet" onClick={onOpenSettings}>
            Settings
          </button>
          <span className="modal-foot-spacer" />
          <button type="button" className="btn btn-primary" onClick={onClose}>
            Done
          </button>
        </>
      }
    >
      <div className="about-hero">
        <span className="about-mark">
          <BrandMark size={48} />
        </span>
        <div>
          <h3>
            exeki <span className="brand-badge">EXTERNAL</span>
          </h3>
          <p>Version {APP_VERSION} · Windows x64</p>
        </div>
      </div>

      <div className="about-meta">
        <span>
          <BookOpen size={13} aria-hidden="true" />
          {TARGET_PROFILE}
        </span>
        <span>Author · {APP_AUTHOR}</span>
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
    </Modal>
  );
}
