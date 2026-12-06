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
              PID {status?.pid} · Client {status?.clientVersion || "unknown"}
            </span>
            <span className="attach-detail">
              External bridge (no DLL/PE) · 30 s timeout · cooperative stop
            </span>
          </div>
        </div>
      ) : failed ? (
        <div className="status-banner status-error" role="alert">
          <ShieldAlert size={15} aria-hidden="true" />
          <div>
            <strong>Attach failed</strong>
            <span>{status?.detail || attachError || "The external bridge did not complete the attach."}</span>
            <span className="banner-hint">Join a game, verify the client version matches the profile, then retry.</span>
          </div>
        </div>
      ) : inProgress ? (
        <div className="status-banner status-info" role="status">
          <Loader2 size={15} className="spin" aria-hidden="true" />
          <div>
            <strong>Connecting to the selected client</strong>
            <span>{status?.detail || "Resolving Roblox's ScriptContext and Luau state through the external bridge…"}</span>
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
        <summary>How the external bridge works</summary>
        <ul>
          <li>Exeki launches <code>exeki-external-host.exe</code>, which attaches to <code>RobloxPlayerBeta.exe</code> from outside the process with no DLL/PE injection.</li>
          <li>Luau source is compiled in the host using the bundled profile and loaded via Roblox's own <code>luau_load</code> / <code>lua_resume</code> VM calls.</li>
          <li>Print, warning, and error events are observed externally through the wrapped <code>__EXEKI_STATE</code> table. Runs time out after 30 seconds.</li>
          <li>Stop is cooperative at print/warn checkpoints. Tight silent loops may continue running inside Roblox; Detach terminates the bridge process.</li>
        </ul>
      </details>
    </Modal>
  );
}
