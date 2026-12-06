export type Shortcut = {
  keys: string[];
  label: string;
  group: "General" | "Editor" | "View" | "Runtime";
};

export const SHORTCUTS: Shortcut[] = [
  { keys: ["Ctrl", "K"], label: "Command palette", group: "General" },
  { keys: ["Ctrl", "P"], label: "Quick open file", group: "General" },
  { keys: ["Ctrl", "S"], label: "Save active file", group: "General" },
  { keys: ["Ctrl", "Shift", "S"], label: "Save active file as…", group: "General" },
  { keys: ["Ctrl", "O"], label: "Open a file", group: "General" },
  { keys: ["Ctrl", "Shift", "O"], label: "Open a workspace", group: "General" },
  { keys: ["Ctrl", ","], label: "Open settings", group: "General" },
  { keys: ["Ctrl", "W"], label: "Close active tab", group: "Editor" },
  { keys: ["Ctrl", "Shift", "T"], label: "Reopen closed tab", group: "Editor" },
  { keys: ["Ctrl", "Tab"], label: "Next tab", group: "Editor" },
  { keys: ["Ctrl", "Shift", "Tab"], label: "Previous tab", group: "Editor" },
  { keys: ["Ctrl", "1–9"], label: "Jump to tab by number", group: "Editor" },
  { keys: ["Ctrl", "B"], label: "Toggle explorer", group: "View" },
  { keys: ["Ctrl", "J"], label: "Toggle output panel", group: "View" },
  { keys: ["F1"], label: "About Exeki External", group: "View" },
  { keys: ["Ctrl", "Enter"], label: "Run active script", group: "Runtime" },
  { keys: ["Shift", "F5"], label: "Stop the active run", group: "Runtime" },
];

export function ShortcutList({ groups }: { groups?: Shortcut["group"][] }) {
  const visible = groups ? SHORTCUTS.filter((shortcut) => groups.includes(shortcut.group)) : SHORTCUTS;
  return (
    <div className="shortcut-list">
      {visible.map((shortcut) => (
        <div className="shortcut-row" key={`${shortcut.group}-${shortcut.label}`}>
          <span className="shortcut-label">{shortcut.label}</span>
          <span className="shortcut-keys">
            {shortcut.keys.map((key, index) => (
              <span key={key} className="shortcut-key-group">
                {index > 0 ? <span className="shortcut-plus">+</span> : null}
                <kbd>{key}</kbd>
              </span>
            ))}
          </span>
        </div>
      ))}
    </div>
  );
}
