import { memo, useEffect, useMemo, useRef, useState } from "react";
import {
  AlertCircle,
  AlertTriangle,
  ArrowDown,
  Copy,
  Search,
  ShieldCheck,
  Terminal,
  Trash2,
  X,
} from "lucide-react";
import { runtimeCopy, type RuntimeMode } from "../lib/runtimeCopy";
import { writeClipboard } from "../lib/format";
import type { OutputLine, Settings } from "../types";

type OutputPanelProps = {
  output: OutputLine[];
  trimmedCount: number;
  running: boolean;
  mode: RuntimeMode;
  settings: Settings;
  activeView: "console" | "problems";
  onViewChange: (view: "console" | "problems") => void;
  onClose: () => void;
  onClear: () => void;
  onRevealProblem: (line: OutputLine) => void;
  onOpenRuntime: () => void;
  onNotify: (message: string, severity?: "info" | "success" | "warning" | "error") => void;
};

type ProblemEntry = {
  line: OutputLine;
  severity: "error" | "warning";
};

export const OutputPanel = memo(function OutputPanel({
  output,
  trimmedCount,
  running,
  mode,
  settings,
  activeView,
  onViewChange,
  onClose,
  onClear,
  onRevealProblem,
  onOpenRuntime,
  onNotify,
}: OutputPanelProps) {
  const [query, setQuery] = useState("");
  const [filterOpen, setFilterOpen] = useState(false);
  const scrollRef = useRef<HTMLDivElement | null>(null);
  const stickToBottom = useRef(true);
  const [lockedToBottom, setLockedToBottom] = useState(false);
  const copy = runtimeCopy[mode];

  const problems = useMemo<ProblemEntry[]>(
    () =>
      output
        .filter(
          (line) =>
            line.kind.includes("error") || line.kind === "limit_exceeded" || line.kind === "warning",
        )
        .map((line) => ({
          line,
          severity: line.kind === "warning" ? "warning" : "error",
        })),
    [output],
  );

  const errorCount = problems.filter((problem) => problem.severity === "error").length;
  const warningCount = problems.length - errorCount;

  const normalizedQuery = query.trim().toLowerCase();
  const visibleLines = useMemo(
    () =>
      normalizedQuery
        ? output.filter((line) =>
            `${line.text} ${line.kind} ${line.tabName ?? ""}`.toLowerCase().includes(normalizedQuery),
          )
        : output,
    [normalizedQuery, output],
  );

  useEffect(() => {
    const element = scrollRef.current;
    if (!element) return;
    if (activeView !== "console") return;
    if (!settings.autoScroll || !stickToBottom.current) return;
    element.scrollTop = element.scrollHeight;
  }, [visibleLines, activeView, settings.autoScroll, settings.timestamps]);

  useEffect(() => {
    if (activeView === "console") {
      stickToBottom.current = true;
      setLockedToBottom(false);
      const element = scrollRef.current;
      if (element) element.scrollTop = element.scrollHeight;
    }
  }, [activeView]);

  const handleScroll = () => {
    const element = scrollRef.current;
    if (!element) return;
    const distance = element.scrollHeight - element.scrollTop - element.clientHeight;
    const atBottom = distance < 30;
    stickToBottom.current = atBottom;
    setLockedToBottom(!atBottom);
  };

  const jumpToLatest = () => {
    const element = scrollRef.current;
    if (!element) return;
    stickToBottom.current = true;
    setLockedToBottom(false);
    element.scrollTo({ top: element.scrollHeight, behavior: settings.reducedMotion === "reduce" ? "auto" : "smooth" });
  };

  const copyLine = async (line: OutputLine) => {
    const ok = await writeClipboard(line.text);
    onNotify(ok ? "Output line copied." : "Clipboard access is unavailable.", ok ? "success" : "warning");
  };

  const copyAll = async () => {
    const text = visibleLines
      .map((line) => `${settings.timestamps ? `[${line.time}] ` : ""}${line.text}`)
      .join("\n");
    const ok = await writeClipboard(text);
    onNotify(ok ? `Copied ${visibleLines.length} line${visibleLines.length === 1 ? "" : "s"}.` : "Clipboard access is unavailable.", ok ? "success" : "warning");
  };

  return (
    <section className="output-pane" aria-label="Output">
      <div className="output-heading">
        <div className="output-tabs" role="tablist" aria-label="Output views">
          <button
            type="button"
            role="tab"
            aria-selected={activeView === "console"}
            className={activeView === "console" ? "active" : ""}
            onClick={() => onViewChange("console")}
          >
            <Terminal size={14} aria-hidden="true" />
            Console
            {output.length > 0 ? <span className="count-badge">{output.length}</span> : null}
          </button>
          <button
            type="button"
            role="tab"
            aria-selected={activeView === "problems"}
            className={activeView === "problems" ? "active" : ""}
            onClick={() => onViewChange("problems")}
          >
            <AlertCircle size={14} aria-hidden="true" />
            Problems
            {problems.length > 0 ? (
              <span className={`count-badge ${errorCount ? "problem-count" : "warning-count"}`}>
                {problems.length}
              </span>
            ) : null}
          </button>
        </div>

        <div className="output-actions">
          {activeView === "console" ? (
            <>
              <button
                type="button"
                className={`icon-btn ${filterOpen ? "is-active" : ""}`}
                aria-label={filterOpen ? "Hide console filter" : "Filter console"}
                aria-pressed={filterOpen}
                title="Filter console"
                onClick={() => {
                  setFilterOpen((value) => !value);
                  if (filterOpen) setQuery("");
                }}
              >
                <Search size={14} aria-hidden="true" />
              </button>
              <button
                type="button"
                className="icon-btn"
                aria-label="Copy console output"
                title="Copy visible output"
                onClick={() => void copyAll()}
                disabled={!visibleLines.length}
              >
                <Copy size={14} aria-hidden="true" />
              </button>
              <button
                type="button"
                className="icon-btn"
                aria-label="Clear console"
                title="Clear console"
                onClick={onClear}
                disabled={!output.length}
              >
                <Trash2 size={14} aria-hidden="true" />
              </button>
            </>
          ) : (
            <span className="output-summary">
              {errorCount} error{errorCount === 1 ? "" : "s"} · {warningCount} warning{warningCount === 1 ? "" : "s"}
            </span>
          )}
          <button
            type="button"
            className="icon-btn"
            aria-label="Runtime session"
            title={`${copy.chip} — ${copy.limits}`}
            onClick={onOpenRuntime}
          >
            <ShieldCheck size={14} aria-hidden="true" />
          </button>
          <span className="output-actions-divider" aria-hidden="true" />
          <button type="button" className="icon-btn" aria-label="Hide output panel" title="Hide output (Ctrl+J)" onClick={onClose}>
            <X size={15} aria-hidden="true" />
          </button>
        </div>
      </div>

      {activeView === "console" && (filterOpen || trimmedCount > 0 || output.length > 0) ? (
        <div className="output-tools">
          {filterOpen ? (
            <label className="console-filter">
              <Search size={12} aria-hidden="true" />
              <input
                autoFocus
                type="search"
                value={query}
                placeholder="Filter output…"
                aria-label="Filter console output"
                onChange={(event) => setQuery(event.target.value)}
                onKeyDown={(event) => {
                  if (event.key === "Escape") {
                    setQuery("");
                    setFilterOpen(false);
                  }
                }}
              />
              {query ? (
                <button type="button" className="clear-filter" aria-label="Clear filter" onClick={() => setQuery("")}>
                  <X size={11} aria-hidden="true" />
                </button>
              ) : null}
            </label>
          ) : null}
          <span className="output-tools-spacer" />
          {trimmedCount > 0 ? (
            <span className="trim-notice" title="The console keeps the newest 400 lines.">
              {trimmedCount} older line{trimmedCount === 1 ? "" : "s"} trimmed
            </span>
          ) : null}
          {query ? (
            <span className="filter-count">
              {visibleLines.length} of {output.length}
            </span>
          ) : null}
        </div>
      ) : null}

      <div
        className="output-content"
        ref={scrollRef}
        onScroll={handleScroll}
        role={activeView === "console" ? "log" : undefined}
        aria-live="polite"
        aria-label={activeView === "console" ? "Console output" : "Problems"}
      >
        {activeView === "console" ? (
          output.length ? (
            visibleLines.length ? (
              <div className={`console-lines ${settings.timestamps ? "" : "hide-time"}`}>
                {visibleLines.map((line) => (
                  <div className={`console-line ${line.kind}`} key={line.id} title={line.tabName}>
                    <span className="console-time">{settings.timestamps ? line.time : ""}</span>
                    <span className="console-kind" aria-hidden="true">
                      {glyphFor(line.kind)}
                    </span>
                    <span className="console-text">{line.text}</span>
                    <span className="console-line-actions">
                      {typeof line.line === "number" ? (
                        <button
                          type="button"
                          className="console-line-button"
                          title={`Go to line ${line.line}`}
                          onClick={() => onRevealProblem(line)}
                        >
                          Ln {line.line}
                        </button>
                      ) : null}
                      <button
                        type="button"
                        className="console-line-button"
                        title="Copy line"
                        aria-label="Copy line"
                        onClick={() => void copyLine(line)}
                      >
                        <Copy size={11} aria-hidden="true" />
                      </button>
                    </span>
                  </div>
                ))}
              </div>
            ) : (
              <div className="console-empty">
                <span className="console-empty-icon">
                  <Search size={18} aria-hidden="true" />
                </span>
                <strong>No output matches “{query}”</strong>
                <button type="button" className="text-button" onClick={() => setQuery("")}>
                  Clear filter
                </button>
              </div>
            )
          ) : (
            <div className="console-empty">
              <span className="console-empty-icon">
                <Terminal size={18} aria-hidden="true" />
              </span>
              <strong>Output appears here</strong>
              <span>{copy.privacy}</span>
              <span className="console-hint">
                Press <kbd>Ctrl</kbd> + <kbd>Enter</kbd> to run the active file
              </span>
            </div>
          )
        ) : problems.length ? (
          <div className="problems-list">
            {problems.map(({ line, severity }) => (
              <button
                key={line.id}
                type="button"
                className={`problem-row problem-${severity}`}
                onClick={() => onRevealProblem(line)}
                disabled={!line.tabId || typeof line.line !== "number"}
                title={
                  typeof line.line === "number"
                    ? line.tabName
                      ? `${line.tabName} — line ${line.line}`
                      : `Line ${line.line}`
                    : line.tabName ?? "Runtime issue"
                }
              >
                {severity === "warning" ? (
                  <AlertTriangle size={14} aria-hidden="true" />
                ) : (
                  <AlertCircle size={14} aria-hidden="true" />
                )}
                <span className="problem-message">{line.text}</span>
                <span className="problem-source">
                  {line.tabName ?? "Script"}
                  {line.line ? <span className="problem-line">Ln {line.line}</span> : null}
                </span>
              </button>
            ))}
          </div>
        ) : (
          <div className="console-empty problem-empty">
            <span className="console-empty-icon">
              <ShieldCheck size={18} aria-hidden="true" />
            </span>
            <strong>No problems detected</strong>
            <span>Compile errors, runtime errors, and warnings from your runs will be listed here.</span>
          </div>
        )}
      </div>

      {lockedToBottom && activeView === "console" && visibleLines.length ? (
        <button type="button" className="jump-latest" onClick={jumpToLatest}>
          <ArrowDown size={13} aria-hidden="true" />
          Jump to latest
        </button>
      ) : null}

      <div className="output-status">
        <span className={`status-dot ${running ? "pulse" : ""}`} aria-hidden="true" />
        <span>{running ? `Running · ${copy.chip}` : copy.chip}</span>
        <span className="output-status-right" title={copy.description}>
          {copy.limits}
        </span>
      </div>
    </section>
  );
});

function glyphFor(kind: string): string {
  if (kind === "output") return "›";
  if (kind === "system") return "•";
  if (kind === "warning") return "!";
  if (kind === "completed") return "✓";
  if (kind === "stopped") return "■";
  if (kind === "limit_exceeded") return "!";
  if (kind.includes("error")) return "×";
  return "·";
}
