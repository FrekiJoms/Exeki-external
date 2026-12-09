import { useEffect, useState } from "react";
import { AlertCircle, CheckCircle2, Cpu, Loader2, RefreshCw, ShieldAlert, Unplug } from "lucide-react";
import { Modal } from "./Modal";
import { prettyPath } from "../lib/format";
import type { AttachStatus, RobloxProcess } from "../types";

type AttachDialogProps = {
  open: boolean;
  desktop: boolean;
  status: AttachStatus | null;
  processes: RobloxProcess[];
  selectedPid: number;
  loading: boolean;
  error: string;
  attachError?: string;
  attaching: boolean;
  onClose: () => void;
  onRefresh: () => void;
  onSelectPid: (pid: number) => void;
  onAttach: () => void;
  onDetach: () => void;
};

export function AttachDialog({
  open,
  desktop,
  status,
  processes,
  selectedPid,
  loading,
  error,
  attachError = "",
  attaching,
  onClose,
  onRefresh,
  onSelectPid,
  onAttach,
  onDetach,
}: AttachDialogProps) {
  const ready = status?.state === "ready";
  const inProgress =
    attaching ||
    status?.state === "attaching" ||
    status?.state === "attached" ||
    status?.state === "initializing";
  // Ticking elapsed counter while attaching: payload heartbeats may be
  // sparse (long scans), and without a locally ticking indicator a stall
  // is indistinguishable from progress in this dialog.
  const [attachSeconds, setAttachSeconds] = useState(0);
  useEffect(() => {
    if (!inProgress) {
      setAttachSeconds(0);
      return;
    }
    const id = window.setInterval(() => setAttachSeconds((s) => s + 1), 1000);
    return () => window.clearInterval(id);
  }, [inProgress]);
  const failed = !ready && !inProgress && (status?.state === "error" || Boolean(attachError));
  const hasSession = Boolean(status) || inProgress;
  const canAttach = desktop && Boolean(selectedPid) && !inProgress && !ready;

  return (
    <Modal
      open={open}
      onClose={onClose}
      title="Roblox session"
      eyebrow="External bridge"
      width={640}
      footer={
        <>
          <button type="button" className="btn btn-quiet" onClick={onClose}>
            Close
          </button>
          <span className="modal-foot-spacer" />
          {hasSession ? (
            <button type="button" className="btn btn-danger-quiet" onClick={onDetach}>
              <Unplug size={14} aria-hidden="true" />
              {inProgress ? "Cancel & detach" : "Detach"}
            </button>
          ) : null}
          {!ready ? (
            <button
              type="button"
              className="btn btn-primary"
              onClick={onAttach}
              disabled={!canAttach}
              title={!selectedPid ? "Select a Roblox client first" : undefined}
            >
              {inProgress ? (
                <Loader2 size={14} className="spin" aria-hidden="true" />
              ) : (
                <Cpu size={14} aria-hidden="true" />
              )}
              {inProgress ? "Attaching…" : failed ? "Retry attach" : "Attach External"}
            </button>
          ) : null}
        </>
      }
    >
      {!desktop ? (
        <div className="status-banner status-info">
          <AlertCircle size={15} aria-hidden="true" />
          <div>
            <strong>Desktop only</strong>
            <span>The Roblox session tools are available in the Windows desktop build.</span>
          </div>
        </div>
      ) : null}

      {ready ? (
        <div className="attach-connected">
          <span className="attach-connected-icon">
            <CheckCircle2 size={17} aria-hidden="true" />
          </span>
          <div className="attach-connected-copy">
            <strong>Attached to Roblox</strong>
            <span>
              PID {status?.pid} · {status?.clientVersion || "unknown"}
            </span>
          </div>
        </div>
      ) : failed ? (
        <div className="status-banner status-error" role="alert">
          <ShieldAlert size={15} aria-hidden="true" />
          <div>
            <strong>Attach failed</strong>
            <span>{status?.detail || attachError || "Attach did not complete."}</span>
          </div>
        </div>
      ) : inProgress ? (
        <div className="status-banner status-info" role="status">
          <Loader2 size={15} className="spin" aria-hidden="true" />
          <div>
            <strong>Attaching… ({attachSeconds}s)</strong>
            <span>{status?.detail || "Connecting to selected client…"}</span>
          </div>
        </div>
      ) : null}

      {error ? (
        <div className="status-banner status-error" role="alert">
          <AlertCircle size={15} aria-hidden="true" />
          <div>
            <strong>Process discovery failed</strong>
            <span>{error}</span>
          </div>
        </div>
      ) : null}

      <div className="dialog-section-heading">
        <div>
          <h3>Roblox clients</h3>
        </div>
        <button type="button" className="btn btn-quiet btn-sm" onClick={onRefresh} disabled={loading || inProgress}>
          <RefreshCw size={13} className={loading ? "spin" : undefined} aria-hidden="true" />
          Refresh
        </button>
      </div>

      <div className="process-list" role="radiogroup" aria-label="Roblox processes">
        {loading ? (
          <div className="process-loading" role="status">
            <Loader2 size={15} className="spin" aria-hidden="true" />
            Scanning processes…
          </div>
        ) : processes.length ? (
          processes.map((process) => (
            <label
              key={process.pid}
              className={`process-row ${selectedPid === process.pid ? "is-selected" : ""} ${ready || inProgress ? "is-disabled" : ""}`}
            >
              <input
                type="radio"
                name="roblox-process"
                value={process.pid}
                checked={selectedPid === process.pid}
                disabled={ready || inProgress}
                onChange={() => onSelectPid(process.pid)}
              />
              <span className="process-radio" aria-hidden="true" />
              <span className="process-copy">
                <span className="process-title">
                  {process.name}
                  <span className="process-pid">PID {process.pid}</span>
                </span>
                <span className="process-path" title={process.path}>
                  {prettyPath(process.path) || process.path}
                </span>
              </span>
              <span className="process-version">{process.clientVersion || "unknown"}</span>
            </label>
          ))
        ) : (
          <div className="process-empty">
            <Cpu size={18} aria-hidden="true" />
            <strong>No Roblox client found</strong>
            <span>Start Roblox, join a game, and refresh.</span>
            <button type="button" className="btn btn-secondary btn-sm" onClick={onRefresh}>
              <RefreshCw size={13} aria-hidden="true" />
              Refresh
            </button>
          </div>
        )}
      </div>
    </Modal>
  );
}
