import { AlertCircle, CheckCircle2, Cpu, Loader2, RefreshCw, ShieldAlert, Unplug } from "lucide-react";
import { Modal } from "./Modal";
import { attachRiskNote } from "../lib/runtimeCopy";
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
  attaching,
  onClose,
  onRefresh,
  onSelectPid,
  onAttach,
  onDetach,
}: AttachDialogProps) {
  const ready = status?.state === "ready";
  const failed = status?.state === "error";
  const inProgress = attaching || status?.state === "attaching" || status?.state === "initializing";
  const canAttach = desktop && Boolean(selectedPid) && !inProgress;

  return (
    <Modal
      open={open}
      onClose={onClose}
      title="Roblox session"
      eyebrow="External attach"
      width={640}
      footer={
        <>
          <button type="button" className="btn btn-quiet" onClick={onClose}>
            Close
          </button>
          <span className="modal-foot-spacer" />
          {ready ? (
            <button type="button" className="btn btn-danger-quiet" onClick={onDetach}>
              <Unplug size={14} aria-hidden="true" />
              Detach
            </button>
          ) : (
            <button
              type="button"
              className="btn btn-primary"
              onClick={onAttach}
              disabled={!canAttach}
              title={!selectedPid ? "Select a Roblox client first" : undefined}
            >
              {inProgress ? <Loader2 size={14} className="spin" aria-hidden="true" /> : <Cpu size={14} aria-hidden="true" />}
              {inProgress ? "Attaching…" : failed ? "Retry attach" : "Attach"}
            </button>
          )}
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
              PID {status?.pid} · Client {status?.clientVersion || "unknown"}
            </span>
            <span className="attach-detail">
              {status?.pipeName ? `Bridge ${status.pipeName}` : "External bridge connected"} · stop is cooperative
            </span>
          </div>
        </div>
      ) : failed ? (
        <div className="status-banner status-error" role="alert">
          <ShieldAlert size={15} aria-hidden="true" />
          <div>
            <strong>Attach failed</strong>
            <span>{status?.detail || error || "The external bridge did not complete the attach."}</span>
            <span className="banner-hint">Join a game, then retry. If the client changed, detach and try a new session.</span>
          </div>
        </div>
      ) : inProgress ? (
        <div className="status-banner status-info" role="status">
          <Loader2 size={15} className="spin" aria-hidden="true" />
          <div>
            <strong>Connecting to the selected client</strong>
            <span>{status?.detail || "Resolving the client's Luau state through the external bridge…"}</span>
          </div>
        </div>
      ) : null}

      {error && !failed ? (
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
          <h3>Choose a client</h3>
          <span>RobloxPlayerBeta.exe processes currently running on this machine.</span>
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
            Looking for Roblox clients…
          </div>
        ) : processes.length ? (
          processes.map((process) => (
            <label
              key={process.pid}
              className={`process-row ${selectedPid === process.pid ? "is-selected" : ""} ${ready ? "is-disabled" : ""}`}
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
            <span>Start RobloxPlayerBeta.exe, join a game, then refresh this list.</span>
            <button type="button" className="btn btn-secondary btn-sm" onClick={onRefresh}>
              <RefreshCw size={13} aria-hidden="true" />
              Refresh list
            </button>
          </div>
        )}
      </div>

      <div className="attach-risk">
        <ShieldAlert size={14} aria-hidden="true" />
        <p>{attachRiskNote}</p>
      </div>

      <details className="settings-accordion attach-how">
        <summary>How external attach works</summary>
        <ul>
          <li>Exeki launches <code>exeki-injector.exe</code>, which manually maps <code>exeki-payload.dll</code> into the selected client without a LoadLibrary loader entry.</li>
          <li>The payload connects back over a local named pipe (<code>\\.\pipe\exeki-&lt;pid&gt;</code>), locates the client's Luau state, and schedules execution on its task scheduler.</li>
          <li>The local 5 second limit does not apply in attach mode. Stop is cooperative and scripts may continue briefly.</li>
          <li>HttpGet is available only while attached. Detach stops new commands and leaves the mapped module idle.</li>
        </ul>
      </details>
    </Modal>
  );
}
