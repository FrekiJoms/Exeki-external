import { useRef } from "react";
import { Modal } from "./Modal";
import type { ConfirmState } from "../types";

type ConfirmDialogProps = {
  state: ConfirmState | null;
  onClose: () => void;
};

export function ConfirmDialog({ state, onClose }: ConfirmDialogProps) {
  const lastStateRef = useRef<ConfirmState | null>(null);
  if (state) lastStateRef.current = state;
  const active = state ?? lastStateRef.current;

  return (
    <Modal
      open={Boolean(state)}
      onClose={onClose}
      title={active?.title ?? "Confirm"}
      eyebrow="Unsaved changes"
      width={440}
      className="confirm-modal"
      footer={
        <>
          <button type="button" className="btn btn-quiet" onClick={onClose}>
            Cancel
          </button>
          <span className="modal-foot-spacer" />
          {active?.altLabel && active.altAction ? (
            <button
              type="button"
              className="btn btn-secondary"
              onClick={() => {
                if (!state) return;
                state.altAction?.();
                onClose();
              }}
            >
              {active.altLabel}
            </button>
          ) : null}
          <button
            type="button"
            className={`btn ${active?.danger ? "btn-danger" : "btn-primary"}`}
            onClick={() => {
              if (!state) return;
              state.action();
              onClose();
            }}
          >
            {active?.confirmLabel ?? "Confirm"}
          </button>
        </>
      }
    >
      <p className="confirm-message">{active?.message}</p>
    </Modal>
  );
}
