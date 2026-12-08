export type FileTab = {
  /** Stable React/Monaco identity. Renaming via Save As keeps this id. */
  id: string;
  /** Absolute path once the tab has been saved. */
  path: string | null;
  name: string;
  content: string;
  saved: string;
  dirty: boolean;
};

export type TreeEntry = {
  path: string;
  name: string;
  is_dir: boolean;
  depth: number;
};

export type RuntimeEventPayload = {
  run_id: string;
  kind: string;
  text?: string;
  line?: number;
};

export type OutputLine = {
  id: number;
  kind: string;
  text: string;
  time: string;
  line?: number;
  runId?: string;
  tabId?: string;
  tabName?: string;
};

export type RobloxProcess = {
  pid: number;
  name: string;
  path: string;
  clientVersion: string;
};

export type AttachStatus = {
  pid: number;
  clientVersion: string;
  pipeName: string;
  state: string;
  detail: string;
};

export type CursorInfo = {
  line: number;
  column: number;
  selection: number;
};

export type ToastSeverity = "info" | "success" | "warning" | "error";

export type ToastAction = {
  label: string;
  run: () => void;
};

export type Toast = {
  id: number;
  message: string;
  severity: ToastSeverity;
  action?: ToastAction;
};

export type Settings = {
  fontSize: number;
  wordWrap: "off" | "on";
  minimap: boolean;
  lineNumbers: boolean;
  tabSize: number;
  autoScroll: boolean;
  timestamps: boolean;
  clearOnRun: boolean;
  saveBeforeRun: boolean;
  openOutputOnRun: boolean;
  reducedMotion: "system" | "reduce" | "full";
  density: "comfortable" | "compact";
};

export type PaletteMode = "commands" | "files";

export type PaletteItem = {
  id: string;
  label: string;
  description?: string;
  shortcut?: string;
  action: () => void;
};

export type ConfirmState = {
  title: string;
  message: string;
  confirmLabel: string;
  danger?: boolean;
  action: () => void;
  /** Optional non-destructive alternative, such as "Save and close". */
  altLabel?: string;
  altAction?: () => void;
};

export type ClosedTab = {
  tab: FileTab;
  content: string;
};
