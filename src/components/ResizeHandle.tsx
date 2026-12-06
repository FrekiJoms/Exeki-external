import type { PointerEvent as ReactPointerEvent } from "react";

type ResizeHandleProps = {
  orientation: "vertical" | "horizontal";
  label: string;
  className?: string;
  onPointerDown: (event: ReactPointerEvent<HTMLDivElement>) => void;
  onNudge: (delta: number) => void;
  onReset: () => void;
};

export function ResizeHandle({
  orientation,
  label,
  className,
  onPointerDown,
  onNudge,
  onReset,
}: ResizeHandleProps) {
  const isVertical = orientation === "vertical";
  return (
    <div
      role="separator"
      aria-orientation={orientation}
      aria-label={label}
      tabIndex={0}
      className={`resize-handle resize-${orientation} ${className ?? ""}`}
      onPointerDown={onPointerDown}
      onDoubleClick={onReset}
      onKeyDown={(event) => {
        const increase = isVertical
          ? event.key === "ArrowRight"
          : event.key === "ArrowUp";
        const decrease = isVertical
          ? event.key === "ArrowLeft"
          : event.key === "ArrowDown";
        if (!increase && !decrease) return;
        event.preventDefault();
        onNudge(increase ? 8 : -8);
      }}
    />
  );
}
