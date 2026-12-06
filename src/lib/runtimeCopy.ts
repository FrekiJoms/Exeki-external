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
    limits: string;
    apis: string[];
    privacy: string;
    description: string;
  }
> = {
  detached: {
    chip: "Not attached",
    shortChip: "Detached",
    runLabel: "Attach to run",
    limits: "Attach to a Roblox client to run scripts",
    apis: ["print", "warn"],
    privacy: "No cloud sync. Attach to a local Roblox client to run scripts.",
    description:
      "Exeki External executes Luau through an external bridge attached to a running RobloxPlayerBeta.exe client (no DLL/PE injection). Attach a matching client to run scripts.",
  },
  attaching: {
    chip: "Attaching…",
    shortChip: "Attaching",
    runLabel: "Attaching…",
    limits: "Connecting via external bridge (no DLL/PE)",
    apis: ["print", "warn"],
    privacy: "Connecting the external bridge to the selected Roblox client.",
    description:
      "Exeki is waiting for the external bridge to resolve Roblox's ScriptContext and Luau state. Join a game if attachment has not completed.",
  },
  ready: {
    chip: "Roblox attached",
    shortChip: "Roblox",
    runLabel: "Run in Roblox",
    limits: "External · no DLL · cooperative stop · 30 s timeout",
    apis: ["print", "warn", "task", "game"],
    privacy: "No cloud sync. Scripts run inside the attached Roblox client.",
    description:
      "The external host (exeki-external-host.exe) compiles Luau locally and loads chunks through Roblox's own VM with no DLL/PE injection. Stop is cooperative, runs time out after 30 seconds, and anti-cheat may terminate unstable sessions.",
  },
  failed: {
    chip: "Attach failed",
    shortChip: "Failed",
    runLabel: "Attach to run",
    limits: "Open Roblox session to retry or detach",
    apis: ["print", "warn"],
    privacy: "No cloud sync. Review the attach error before retrying.",
    description:
      "The attach attempt did not complete. Open the Roblox session dialog to review the error, retry, or detach.",
  },
  preview: {
    chip: "Desktop preview",
    shortChip: "Preview",
    runLabel: "Desktop only",
    limits: "File access and Roblox attach require the desktop app",
    apis: ["print", "warn"],
    privacy: "Preview only. No files are read or written.",
    description:
      "This is the browser preview of the Exeki interface. Use the Windows desktop build to open workspaces, attach to Roblox, and run scripts.",
  },
};

export const attachRiskNote =
  "Attach launches exeki-external-host.exe, which interacts with the selected RobloxPlayerBeta.exe from outside the process (no DLL/PE injection). It uses a version-specific profile, stop is cooperative, and Hyperion may terminate unstable sessions. Use it only on clients you control.";
