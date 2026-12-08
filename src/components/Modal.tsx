import { useEffect, useRef, useState, type ReactNode } from "react";
import { X } from "lucide-react";
import { readMotionMs } from "../lib/format";

type ModalProps = {
  open: boolean;
  onClose: () => void;
  title: string;
  eyebrow?: string;
  width?: number;
  className?: string;
  footer?: ReactNode;
  children: ReactNode;
};

/**
 * Native <dialog> gives us focus trapping, Escape handling, inert background
 * content, and focus restoration without a dependency.
 */
export function Modal({ open, onClose, title, eyebrow, width, className, footer, children }: ModalProps) {
  const dialogRef = useRef<HTMLDialogElement>(null);
  const closeTimerRef = useRef<number | null>(null);
  const [closing, setClosing] = useState(false);

  useEffect(() => {
    const dialog = dialogRef.current;
    if (!dialog) return;

    if (closeTimerRef.current !== null) {
      window.clearTimeout(closeTimerRef.current);
      closeTimerRef.current = null;
    }

    if (open) {
      setClosing(false);
      if (!dialog.open) dialog.showModal();
      return;
    }

    if (!dialog.open) {
      setClosing(false);
      return;
    }

    const delay = readMotionMs("--modal-close-dur", 150);
    if (delay <= 0) {
      setClosing(false);
      dialog.close();
      return;
    }

    setClosing(true);
    closeTimerRef.current = window.setTimeout(() => {
      closeTimerRef.current = null;
      setClosing(false);
      if (dialog.open) dialog.close();
    }, delay);

    return () => {
      if (closeTimerRef.current !== null) {
        window.clearTimeout(closeTimerRef.current);
        closeTimerRef.current = null;
      }
    };
  }, [open]);

  useEffect(() => {
    const dialog = dialogRef.current;
    if (!dialog) return;
    const handleCancel = (event: Event) => {
      event.preventDefault();
      onClose();
    };
    const handleKeyDown = (event: KeyboardEvent) => {
      if (event.key !== "Escape" || event.defaultPrevented) return;
      event.preventDefault();
      onClose();
    };
    dialog.addEventListener("cancel", handleCancel);
    dialog.addEventListener("keydown", handleKeyDown);
    return () => {
      dialog.removeEventListener("cancel", handleCancel);
      dialog.removeEventListener("keydown", handleKeyDown);
    };
  }, [onClose]);

  return (
    <dialog
      ref={dialogRef}
      className={`modal ${closing ? "is-closing" : ""} ${className ?? ""}`}
      style={width ? { width: `min(${width}px, calc(100vw - 40px))` } : undefined}
      aria-labelledby={`modal-title-${title.replace(/\W+/g, "-").toLowerCase()}`}
      onClose={() => {
        if (open) onClose();
      }}
      onClick={(event) => {
        if (event.target === dialogRef.current) onClose();
      }}
    >
      <div className="modal-surface">
        <header className="modal-head">
          <div className="modal-heading">
            {eyebrow ? <span className="modal-eyebrow">{eyebrow}</span> : null}
            <h2 id={`modal-title-${title.replace(/\W+/g, "-").toLowerCase()}`}>{title}</h2>
          </div>
          <button type="button" className="icon-btn" aria-label="Close dialog" onClick={onClose}>
            <X size={16} />
          </button>
        </header>
        <div className="modal-body">{children}</div>
        {footer ? <footer className="modal-foot">{footer}</footer> : null}
      </div>
    </dialog>
  );
}
