import type { Settings } from "../types";

export const SETTINGS_KEY = "exeki.ui.settings.v1";

export const DEFAULT_SETTINGS: Settings = {
  fontSize: 14,
  wordWrap: "off",
  minimap: false,
  lineNumbers: true,
  tabSize: 4,
  autoScroll: true,
  timestamps: true,
  clearOnRun: false,
  saveBeforeRun: false,
  openOutputOnRun: true,
  reducedMotion: "system",
  density: "comfortable",
};

function normalize(candidate: Partial<Settings>): Settings {
  const merged = { ...DEFAULT_SETTINGS, ...candidate };
  return {
    fontSize:
      typeof merged.fontSize === "number" && merged.fontSize >= 11 && merged.fontSize <= 22
        ? Math.round(merged.fontSize)
        : DEFAULT_SETTINGS.fontSize,
    wordWrap: merged.wordWrap === "on" ? "on" : "off",
    minimap: Boolean(merged.minimap),
    lineNumbers: Boolean(merged.lineNumbers),
    tabSize: [2, 4, 8].includes(merged.tabSize) ? merged.tabSize : DEFAULT_SETTINGS.tabSize,
    autoScroll: Boolean(merged.autoScroll),
    timestamps: Boolean(merged.timestamps),
    clearOnRun: Boolean(merged.clearOnRun),
    saveBeforeRun: Boolean(merged.saveBeforeRun),
    openOutputOnRun: Boolean(merged.openOutputOnRun),
    reducedMotion: ["system", "reduce", "full"].includes(merged.reducedMotion)
      ? merged.reducedMotion
      : DEFAULT_SETTINGS.reducedMotion,
    density: merged.density === "compact" ? "compact" : "comfortable",
  };
}

export function loadSettings(): Settings {
  try {
    const raw = window.localStorage.getItem(SETTINGS_KEY);
    if (!raw) return DEFAULT_SETTINGS;
    return normalize(JSON.parse(raw) as Partial<Settings>);
  } catch {
    return DEFAULT_SETTINGS;
  }
}

export function saveSettings(settings: Settings): void {
  try {
    window.localStorage.setItem(SETTINGS_KEY, JSON.stringify(settings));
  } catch {
    // A full or blocked storage area should never break the editor.
  }
}
