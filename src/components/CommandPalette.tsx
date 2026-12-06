import { useEffect, useMemo, useRef, useState } from "react";
import { Command, FileCode2, Search } from "lucide-react";
import { Modal } from "./Modal";
import type { PaletteItem, PaletteMode } from "../types";

type CommandPaletteProps = {
  open: boolean;
  mode: PaletteMode;
  items: PaletteItem[];
  onModeChange: (mode: PaletteMode) => void;
  onClose: () => void;
};

export function CommandPalette({ open, mode, items, onModeChange, onClose }: CommandPaletteProps) {
  const [query, setQuery] = useState("");
  const [activeIndex, setActiveIndex] = useState(0);
  const inputRef = useRef<HTMLInputElement | null>(null);
  const listRef = useRef<HTMLDivElement | null>(null);

  const filtered = useMemo(() => {
    const needle = query.trim().toLowerCase();
    if (!needle) return items;
    const scored = items
      .map((item) => ({ item, score: fuzzyScore(item.label, needle) }))
      .filter((entry) => entry.score >= 0)
      .sort((a, b) => a.score - b.score || a.item.label.localeCompare(b.item.label));
    return scored.map((entry) => entry.item);
  }, [items, query]);

  useEffect(() => {
    if (!open) return;
    setQuery("");
    setActiveIndex(0);
    const handle = window.setTimeout(() => {
      inputRef.current?.focus();
      inputRef.current?.select();
    }, 30);
    return () => window.clearTimeout(handle);
  }, [open, mode]);

  useEffect(() => {
    setActiveIndex((current) => Math.min(current, Math.max(0, filtered.length - 1)));
  }, [filtered.length]);

  useEffect(() => {
    const list = listRef.current;
    if (!list) return;
    list.querySelector<HTMLElement>(`[data-palette-index="${activeIndex}"]`)?.scrollIntoView({ block: "nearest" });
  }, [activeIndex]);

  const run = (item: PaletteItem) => {
    onClose();
    item.action();
  };

  const handleKeyDown = (event: React.KeyboardEvent<HTMLInputElement>) => {
    if (event.key === "ArrowDown") {
      event.preventDefault();
      setActiveIndex((current) => (filtered.length ? (current + 1) % filtered.length : 0));
      return;
    }
    if (event.key === "ArrowUp") {
      event.preventDefault();
      setActiveIndex((current) => (filtered.length ? (current - 1 + filtered.length) % filtered.length : 0));
      return;
    }
    if (event.key === "Enter") {
      event.preventDefault();
      const item = filtered[activeIndex];
      if (item) run(item);
    }
  };

  return (
    <Modal
      open={open}
      onClose={onClose}
      title={mode === "commands" ? "Command palette" : "Quick open"}
      eyebrow="Navigate"
      width={620}
      className="palette-modal"
    >
      <div className="palette">
        <div className="palette-mode-switch" role="tablist" aria-label="Palette mode">
          <button
            type="button"
            role="tab"
            aria-selected={mode === "commands"}
            className={mode === "commands" ? "is-active" : ""}
            onClick={() => onModeChange("commands")}
          >
            <Command size={13} aria-hidden="true" />
            Commands
            <kbd>Ctrl+K</kbd>
          </button>
          <button
            type="button"
            role="tab"
            aria-selected={mode === "files"}
            className={mode === "files" ? "is-active" : ""}
            onClick={() => onModeChange("files")}
          >
            <FileCode2 size={13} aria-hidden="true" />
            Files
            <kbd>Ctrl+P</kbd>
          </button>
        </div>

        <label className="palette-search">
          <Search size={15} aria-hidden="true" />
          <input
            ref={inputRef}
            type="text"
            value={query}
            spellCheck={false}
            autoComplete="off"
            placeholder={mode === "commands" ? "Type a command…" : "Type a file name…"}
            aria-label={mode === "commands" ? "Search commands" : "Search workspace files"}
            onChange={(event) => {
              setQuery(event.target.value);
              setActiveIndex(0);
            }}
            onKeyDown={handleKeyDown}
          />
          <kbd>Esc</kbd>
        </label>

        <div
          className="palette-list"
          ref={listRef}
          role="listbox"
          aria-label={mode === "commands" ? "Commands" : "Workspace files"}
        >
          {filtered.length ? (
            filtered.map((item, index) => (
              <button
                key={item.id}
                type="button"
                role="option"
                aria-selected={index === activeIndex}
                data-palette-index={index}
                className={`palette-item ${index === activeIndex ? "is-active" : ""}`}
                onPointerMove={() => setActiveIndex(index)}
                onClick={() => run(item)}
              >
                {mode === "files" ? (
                  <FileCode2 size={14} aria-hidden="true" />
                ) : (
                  <Command size={14} aria-hidden="true" />
                )}
                <span className="palette-item-copy">
                  <span className="palette-item-label">{item.label}</span>
                  {item.description ? <span className="palette-item-description">{item.description}</span> : null}
                </span>
                {item.shortcut ? <kbd>{item.shortcut}</kbd> : null}
              </button>
            ))
          ) : (
            <div className="palette-empty">
              <Search size={18} aria-hidden="true" />
              <strong>No matches</strong>
              <span>{mode === "files" ? "Open a workspace with Luau files, or try a shorter query." : "Try a different command name."}</span>
            </div>
          )}
        </div>

        <div className="palette-hint">
          <span>
            <kbd>↑</kbd> <kbd>↓</kbd> to navigate
          </span>
          <span>
            <kbd>Enter</kbd> to open
          </span>
          <span>
            <kbd>Esc</kbd> to close
          </span>
        </div>
      </div>
    </Modal>
  );
}

function fuzzyScore(label: string, needle: string): number {
  const normalized = label.toLowerCase();
  const direct = normalized.indexOf(needle);
  if (direct >= 0) return direct;
  let index = 0;
  let score = 100;
  for (const character of needle) {
    const found = normalized.indexOf(character, index);
    if (found < 0) return -1;
    score += found - index;
    index = found + 1;
  }
  return score;
}
