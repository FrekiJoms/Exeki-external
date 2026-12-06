import type { AttachStatus } from "../types";

export type RuntimeMode = "local" | "attaching" | "ready" | "failed" | "preview";

export function runtimeMode(status: AttachStatus | null, attaching: boolean, desktop: boolean): RuntimeMode {
  if (!desktop) return "preview";
  if (attaching || status?.state === "attaching" || status?.state === "attached") return "attaching";
  if (status?.state === "ready") return "ready";
  if (status?.state === "error") return "failed";
  return "local";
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
  local: {
    chip: "Local sandbox",
    shortChip: "Local",
    runLabel: "Run",
    limits: "5 s limit · 256 MB memory cap",
    apis: ["print", "warn", "loadstring"],
    privacy: "No cloud sync. Local runs stay on this device.",
    description:
      "Each run starts a fresh Luau VM in a separate worker. No host filesystem, process, network, or game-client APIs are exposed. HttpGet is a stub that returns an error.",
  },
  attaching: {
    chip: "Attaching…",
    shortChip: "Attaching",
    runLabel: "Waiting for Roblox",
    limits: "Connecting to the external bridge",
    apis: ["print", "warn", "loadstring", "HttpGet"],
    privacy: "The external bridge is connecting to the selected Roblox client.",
    description:
      "Exeki is waiting for the external bridge to resolve the client's Luau state. Join a game if attachment has not completed.",
  },
  ready: {
    chip: "Roblox attached",
    shortChip: "Roblox",
    runLabel: "Run in Roblox",
    limits: "No local timeout · cooperative stop",
    apis: ["print", "warn", "loadstring", "HttpGet"],
    privacy: "No cloud sync. Attached scripts can make network requests through HttpGet.",
    description:
      "The external injector manually maps a payload into the selected client (no LoadLibrary loader entry). The payload connects back over a local named pipe. Execution is version-specific, stop is cooperative, and anti-cheat may terminate unstable sessions.",
  },
  failed: {
    chip: "Attach failed",
    shortChip: "Failed",
    runLabel: "Run locally",
    limits: "Open the session dialog to retry or detach",
    apis: ["print", "warn", "loadstring"],
    privacy: "No cloud sync. Detach before running locally.",
    description:
      "The attach attempt did not complete. Running now uses the isolated local sandbox; open the Roblox session dialog to review the error, retry, or detach.",
  },
  preview: {
    chip: "Desktop preview",
    shortChip: "Preview",
    runLabel: "Desktop only",
    limits: "File access and runtimes are available in the desktop app",
    apis: ["print", "warn"],
    privacy: "Preview only. No files are read or written.",
    description:
      "This is the browser preview of the Exeki interface. Use the Windows desktop build to open workspaces, run scripts, and attach to Roblox.",
  },
};

export const attachRiskNote =
  "Attach launches an injector that manually maps a payload DLL into the selected client. It is version-specific, stop is cooperative, and anti-cheat may terminate unstable sessions. Use it only on clients you control.";
