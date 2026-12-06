import { Modal } from "./Modal";
import type { ConfirmState } from "../types";

type ConfirmDialogProps = {
  state: ConfirmState | null;
  onClose: () => void;
};

export function ConfirmDialog({ state, onClose }: ConfirmDialogProps) {
  return (
    <Modal
      open={Boolean(state)}
      onClose={onClose}
      title={state?.title ?? "Confirm"}
      eyebrow="Unsaved changes"
      width={440}
      className="confirm-modal"
      footer={
        <>
          <button type="button" className="btn btn-quiet" onClick={onClose}>
            Cancel
          </button>
          <span className="modal-foot-spacer" />
          {state?.altLabel && state.altAction ? (
            <button
              type="button"
              className="btn btn-secondary"
              onClick={() => {
                state.altAction?.();
                onClose();
              }}
            >
              {state.altLabel}
            </button>
          ) : null}
          <button
            type="button"
            className={`btn ${state?.danger ? "btn-danger" : "btn-primary"}`}
            onClick={() => {
              state?.action();
              onClose();
            }}
          >
            {state?.confirmLabel ?? "Confirm"}
          </button>
        </>
      }
    >
      <p className="confirm-message">{state?.message}</p>
    </Modal>
  );
}
