import type { AttachStatus } from "../types";

export type RuntimeMode = "detached" | "attaching" | "ready" | "failed" | "preview";

export function runtimeMode(status: AttachStatus | null, attaching: boolean, desktop: boolean): RuntimeMode {
  if (!desktop) return "preview";
  if (
    attaching ||
    status?.state === "attaching" ||
    status?.state === "attached" ||
    status?.state === "initializing"
  ) {
    return "attaching";
  }
  if (status?.state === "ready") return "ready";
  if (status?.state === "error") return "failed";
  return "detached";
}

export const runtimeCopy: Record<
  RuntimeMode,
  {
    chip: string;
    shortChip: string;
    runLabel: string;
  }
> = {
  detached: {
    chip: "Not attached",
    shortChip: "Detached",
    runLabel: "Attach to run",
  },
  attaching: {
    chip: "Attaching…",
    shortChip: "Attaching",
    runLabel: "Attaching…",
  },
  ready: {
    chip: "Roblox attached",
    shortChip: "Roblox",
    runLabel: "Run in Roblox",
  },
  failed: {
    chip: "Attach failed",
    shortChip: "Failed",
    runLabel: "Attach to run",
  },
  preview: {
    chip: "Desktop preview",
    shortChip: "Preview",
    runLabel: "Desktop only",
  },
};
