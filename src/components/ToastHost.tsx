import { useCallback, useEffect, useRef, useState } from "react";
import { AlertTriangle, CheckCircle2, Info, X, XCircle } from "lucide-react";
import { readMotionMs } from "../lib/format";
import type { Toast } from "../types";

const icons = {
  info: Info,
  success: CheckCircle2,
  warning: AlertTriangle,
  error: XCircle,
};

type ToastHostProps = {
  toasts: Toast[];
  onDismiss: (id: number) => void;
};

export function ToastHost({ toasts, onDismiss }: ToastHostProps) {
  return (
    <div className="toast-host">
      {toasts.map((toast) => (
        <ToastItem key={toast.id} toast={toast} onDismiss={onDismiss} />
      ))}
    </div>
  );
}

function ToastItem({ toast, onDismiss }: { toast: Toast; onDismiss: (id: number) => void }) {
  const [paused, setPaused] = useState(false);
  const [leaving, setLeaving] = useState(false);
  const dismissedRef = useRef(false);
  const leaveTimerRef = useRef<number | null>(null);
  const Icon = icons[toast.severity];

  const dismiss = useCallback(() => {
    if (dismissedRef.current) return;
    dismissedRef.current = true;
    const delay = readMotionMs("--toast-close-dur", 220);
    if (delay <= 0) {
      onDismiss(toast.id);
      return;
    }
    setLeaving(true);
    leaveTimerRef.current = window.setTimeout(() => {
      leaveTimerRef.current = null;
      onDismiss(toast.id);
    }, delay);
  }, [onDismiss, toast.id]);

  useEffect(() => () => {
    if (leaveTimerRef.current !== null) window.clearTimeout(leaveTimerRef.current);
  }, []);

  useEffect(() => {
    if (toast.severity === "error" || paused || leaving) return;
    const lifetime = toast.severity === "warning" ? 7000 : 4200;
    const timer = window.setTimeout(dismiss, lifetime);
    return () => window.clearTimeout(timer);
  }, [dismiss, leaving, paused, toast.severity]);

  return (
    <div
      className={`toast toast-${toast.severity} ${leaving ? "is-leaving" : ""}`}
      role={toast.severity === "error" ? "alert" : "status"}
      onMouseEnter={() => setPaused(true)}
      onMouseLeave={() => setPaused(false)}
      onFocus={() => setPaused(true)}
      onBlur={() => setPaused(false)}
    >
      <Icon size={15} className="toast-icon" aria-hidden="true" />
      <span className="toast-message">{toast.message}</span>
      {toast.action ? (
        <button
          type="button"
          className="toast-action"
          onClick={() => {
            toast.action?.run();
            dismiss();
          }}
        >
          {toast.action.label}
        </button>
      ) : null}
      <button
        type="button"
        className="toast-close"
        aria-label="Dismiss notification"
        onClick={dismiss}
      >
        <X size={13} />
      </button>
    </div>
  );
}
