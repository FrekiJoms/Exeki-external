import { memo, useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  BadgeCheck,
  Copy,
  Eye,
  FileCode2,
  Gamepad2,
  Globe,
  KeyRound,
  Library as LibraryIcon,
  PanelLeftClose,
  Play,
  RefreshCw,
  Search,
  ShieldAlert,
  X,
} from "lucide-react";
import { fetchLibraryScripts, formatCount, SCRIPTBLOX_HOME } from "../lib/scriptblox";
import { errorMessage, writeClipboard } from "../lib/format";
import type { LibraryFilters, LibraryScript, LibrarySortBy, ToastSeverity } from "../types";

type ScriptLibraryProps = {
  /** Roblox bridge ready — Execute runs immediately instead of just opening. */
  canExecute: boolean;
  running: boolean;
  onClose: () => void;
  onOpenScript: (script: LibraryScript) => void;
  onExecuteScript: (script: LibraryScript) => void;
  onNotify: (message: string, severity?: ToastSeverity) => void;
};

const DEFAULT_FILTERS: LibraryFilters = {
  freeOnly: true,
  verifiedOnly: false,
  universalOnly: false,
  hidePatched: true,
  hideKeySystem: false,
  sortBy: "views",
};

const SEARCH_DEBOUNCE_MS = 400;

export const ScriptLibrary = memo(function ScriptLibrary({
  canExecute,
  running,
  onClose,
  onOpenScript,
  onExecuteScript,
  onNotify,
}: ScriptLibraryProps) {
  const [query, setQuery] = useState("");
  const [placeId, setPlaceId] = useState("");
  const [gameName, setGameName] = useState("");
  const [debouncedQuery, setDebouncedQuery] = useState("");
  const [debouncedPlaceId, setDebouncedPlaceId] = useState("");
  const [filters, setFilters] = useState<LibraryFilters>(DEFAULT_FILTERS);

  const [scripts, setScripts] = useState<LibraryScript[]>([]);
  const [page, setPage] = useState(1);
  const [totalPages, setTotalPages] = useState(1);
  const [loading, setLoading] = useState(true);
  const [loadingMore, setLoadingMore] = useState(false);
  const [error, setError] = useState("");
  const [reloadNonce, setReloadNonce] = useState(0);
  const requestRef = useRef(0);

  useEffect(() => {
    const timer = window.setTimeout(() => {
      setDebouncedQuery(query);
      setDebouncedPlaceId(placeId);
    }, SEARCH_DEBOUNCE_MS);
    return () => window.clearTimeout(timer);
  }, [query, placeId]);

  useEffect(() => {
    const controller = new AbortController();
    const requestId = ++requestRef.current;
    setLoading(true);
    setError("");
    fetchLibraryScripts({
      query: debouncedQuery,
      placeId: debouncedPlaceId,
      page: 1,
      filters,
      signal: controller.signal,
    })
      .then((result) => {
        if (requestRef.current !== requestId) return;
        setScripts(result.scripts);
        setPage(result.page);
        setTotalPages(result.totalPages);
      })
      .catch((fetchError) => {
        if (controller.signal.aborted || requestRef.current !== requestId) return;
        setScripts([]);
        setError(errorMessage(fetchError));
      })
      .finally(() => {
        if (requestRef.current === requestId) setLoading(false);
      });
    return () => controller.abort();
  }, [debouncedQuery, debouncedPlaceId, filters, reloadNonce]);

  const loadMore = useCallback(async () => {
    if (loading || loadingMore || page >= totalPages) return;
    const nextPage = page + 1;
    setLoadingMore(true);
    setError("");
    try {
      const result = await fetchLibraryScripts({
        query: debouncedQuery,
        placeId: debouncedPlaceId,
        page: nextPage,
        filters,
      });
      setScripts((current) => {
        const seen = new Set(current.map((item) => item.id));
        return [...current, ...result.scripts.filter((item) => !seen.has(item.id))];
      });
      setPage(result.page);
      setTotalPages(result.totalPages);
    } catch (fetchError) {
      setError(errorMessage(fetchError));
    } finally {
      setLoadingMore(false);
    }
  }, [debouncedPlaceId, debouncedQuery, filters, loading, loadingMore, page, totalPages]);

  const toggleFilter = useCallback((key: keyof LibraryFilters) => {
    setFilters((current) =>
      key === "sortBy" ? current : { ...current, [key]: !current[key] },
    );
  }, []);

  const clearFilters = useCallback(() => {
    setFilters(DEFAULT_FILTERS);
    setQuery("");
    setPlaceId("");
    setGameName("");
  }, []);

  const filterByGame = useCallback((script: LibraryScript) => {
    if (script.gamePlaceId) {
      setPlaceId(String(script.gamePlaceId));
      setGameName(script.gameName);
      setQuery("");
    } else {
      setQuery(script.gameName);
      setPlaceId("");
      setGameName("");
    }
  }, []);

  const clearGame = useCallback(() => {
    setPlaceId("");
    setGameName("");
  }, []);

  const copyScript = useCallback(
    async (script: LibraryScript) => {
      const copied = await writeClipboard(script.script);
      onNotify(
        copied ? `Copied "${script.title}".` : "Could not copy to the clipboard.",
        copied ? "success" : "error",
      );
    },
    [onNotify],
  );

  const filterChips = useMemo(
    () =>
      [
        { key: "freeOnly", label: "Free only" },
        { key: "verifiedOnly", label: "Verified" },
        { key: "universalOnly", label: "Universal" },
        { key: "hidePatched", label: "Hide patched" },
        { key: "hideKeySystem", label: "No key system" },
      ] as const,
    [],
  );

  const hasActiveFilters =
    filters.freeOnly !== DEFAULT_FILTERS.freeOnly ||
    filters.verifiedOnly !== DEFAULT_FILTERS.verifiedOnly ||
    filters.universalOnly !== DEFAULT_FILTERS.universalOnly ||
    filters.hidePatched !== DEFAULT_FILTERS.hidePatched ||
    filters.hideKeySystem !== DEFAULT_FILTERS.hideKeySystem ||
    Boolean(query.trim() || placeId.trim());

  const showGameChip = /^\d+$/.test(placeId.trim());

  return (
    <div className="library-shell">
      <div className="pane-heading">
        <span>Script Library</span>
        <div className="pane-actions">
          <button
            type="button"
            className="icon-btn"
            aria-label="Refresh script library"
            title="Refresh"
            onClick={() => setReloadNonce((value) => value + 1)}
            disabled={loading}
          >
            <RefreshCw size={14} />
          </button>
          <button
            type="button"
            className="icon-btn"
            aria-label="Collapse script library"
            title="Collapse library (Ctrl+Shift+L)"
            onClick={onClose}
          >
            <PanelLeftClose size={15} />
          </button>
        </div>
      </div>

      <div className="library-controls">
        <label className="library-search" htmlFor="library-search-input">
          <Search size={14} aria-hidden="true" />
          <input
            id="library-search-input"
            type="search"
            value={query}
            placeholder="Search a game or script… e.g. Blox Fruits"
            autoComplete="off"
            onChange={(event) => setQuery(event.target.value)}
          />
          {query ? (
            <button
              type="button"
              className="clear-filter"
              aria-label="Clear script search"
              title="Clear"
              onClick={() => setQuery("")}
            >
              <X size={12} />
            </button>
          ) : null}
        </label>

        <label className="library-search library-search-placeid" htmlFor="library-placeid-input">
          <Gamepad2 size={14} aria-hidden="true" />
          <input
            id="library-placeid-input"
            type="text"
            inputMode="numeric"
            value={placeId}
            placeholder="Game PlaceId (optional) — 2753915549"
            autoComplete="off"
            onChange={(event) => {
              setPlaceId(event.target.value.replace(/[^\d]/g, "").slice(0, 20));
              setGameName("");
            }}
          />
          {placeId ? (
            <button
              type="button"
              className="clear-filter"
              aria-label="Clear PlaceId filter"
              title="Clear"
              onClick={clearGame}
            >
              <X size={12} />
            </button>
          ) : null}
        </label>

        {showGameChip ? (
          <div className="game-chip-row">
            <span className="game-chip" title={placeId}>
              <Gamepad2 size={12} aria-hidden="true" />
              <span>{gameName || `PlaceId ${placeId}`}</span>
              <button type="button" aria-label="Clear game filter" title="Clear game filter" onClick={clearGame}>
                <X size={11} />
              </button>
            </span>
          </div>
        ) : null}

        <div className="filter-chips" role="group" aria-label="Script filters">
          {filterChips.map((chip) => (
            <button
              key={chip.key}
              type="button"
              className="filter-chip"
              aria-pressed={Boolean(filters[chip.key])}
              onClick={() => toggleFilter(chip.key)}
            >
              {chip.label}
            </button>
          ))}
        </div>

        <label className="library-sort-row" htmlFor="library-sort-select">
          <span>Sort</span>
          <select
            id="library-sort-select"
            className="library-sort"
            value={filters.sortBy}
            onChange={(event) =>
              setFilters((current) => ({ ...current, sortBy: event.target.value as LibrarySortBy }))
            }
          >
            <option value="views">Most viewed</option>
            <option value="likeCount">Most liked</option>
            <option value="createdAt">Newest</option>
            <option value="updatedAt">Recently updated</option>
          </select>
        </label>
      </div>

      <div className="library-results">
        {loading ? (
          <div className="tree-skeleton" aria-label="Loading scripts">
            {Array.from({ length: 6 }).map((_, index) => (
              <span key={index} style={{ width: `${52 + ((index * 13) % 34)}%` }} />
            ))}
          </div>
        ) : error && !scripts.length ? (
          <div className="library-empty library-error" role="alert">
            <span className="tree-empty-mark">
              <ShieldAlert size={18} />
            </span>
            <strong>Could not load scripts</strong>
            <span>{error}</span>
            <button
              type="button"
              className="btn btn-secondary btn-sm"
              onClick={() => setReloadNonce((value) => value + 1)}
            >
              <RefreshCw size={13} />
              Retry
            </button>
          </div>
        ) : !scripts.length ? (
          <div className="library-empty">
            <span className="tree-empty-mark">
              <LibraryIcon size={18} />
            </span>
            <strong>No scripts found</strong>
            <span>
              Try a game name like “Blox Fruits”, or clear filters and the PlaceId.
            </span>
            {hasActiveFilters ? (
              <button type="button" className="btn btn-secondary btn-sm" onClick={clearFilters}>
                Clear search &amp; filters
              </button>
            ) : null}
          </div>
        ) : (
          <>
            <p className="library-count">
              Page {page} of {totalPages.toLocaleString()} —{" "}
              {debouncedQuery.trim()
                ? `results for “${debouncedQuery.trim()}”`
                : showGameChip
                  ? `scripts for this game`
                  : "most viewed free scripts"}
            </p>
            {error ? (
              <div className="library-inline-error" role="alert">
                <span>{error}</span>
                <button type="button" className="text-button" onClick={() => void loadMore()}>
                  Retry
                </button>
              </div>
            ) : null}
            <div className="library-cards">
              {scripts.map((script) => (
                <LibraryCard
                  key={script.id}
                  script={script}
                  canExecute={canExecute}
                  running={running}
                  onOpen={() => onOpenScript(script)}
                  onExecute={() => onExecuteScript(script)}
                  onCopy={() => void copyScript(script)}
                  onFilterByGame={() => filterByGame(script)}
                />
              ))}
            </div>
            {page < totalPages ? (
              <button
                type="button"
                className="btn btn-secondary btn-sm library-more"
                onClick={() => void loadMore()}
                disabled={loadingMore}
              >
                {loadingMore ? "Loading…" : "Load more"}
              </button>
            ) : (
              <p className="library-end">End of results</p>
            )}
          </>
        )}
      </div>

      <a
        className="library-attribution"
        href={SCRIPTBLOX_HOME}
        target="_blank"
        rel="noreferrer"
        title="Open ScriptBlox.com"
      >
        Powered by ScriptBlox.com
      </a>
    </div>
  );
});

type LibraryCardProps = {
  script: LibraryScript;
  canExecute: boolean;
  running: boolean;
  onOpen: () => void;
  onExecute: () => void;
  onCopy: () => void;
  onFilterByGame: () => void;
};

const LibraryCard = memo(function LibraryCard({
  script,
  canExecute,
  running,
  onOpen,
  onExecute,
  onCopy,
  onFilterByGame,
}: LibraryCardProps) {
  const [imageFailed, setImageFailed] = useState(false);
  const thumb = (!imageFailed && (script.gameImageUrl || script.imageUrl)) || null;

  return (
    <article className="library-card">
      {thumb ? (
        <img
          className="library-thumb"
          src={thumb}
          alt=""
          loading="lazy"
          referrerPolicy="no-referrer"
          onError={() => setImageFailed(true)}
        />
      ) : (
        <span className="library-thumb library-thumb-fallback" aria-hidden="true">
          <FileCode2 size={17} />
        </span>
      )}

      <div className="library-card-main">
        <span className="library-title" title={script.title}>
          {script.title}
        </span>

        <button
          type="button"
          className="library-game"
          title={
            script.gamePlaceId
              ? `Show scripts for ${script.gameName} (${script.gamePlaceId})`
              : `Search scripts for ${script.gameName}`
          }
          onClick={onFilterByGame}
        >
          <Gamepad2 size={12} aria-hidden="true" />
          <span>{script.gameName}</span>
          {script.gamePlaceId ? <span className="library-placeid">· {script.gamePlaceId}</span> : null}
        </button>

        <span className="library-meta">
          <span title={`${script.views.toLocaleString()} views`}>
            <Eye size={11} aria-hidden="true" /> {formatCount(script.views)}
          </span>
          <span title={`${script.executes.toLocaleString()} executions`}>
            <Play size={11} aria-hidden="true" /> {formatCount(script.executes)}
          </span>
        </span>

        <span className="library-badges">
          {script.verified ? (
            <span className="badge badge-verified" title="Verified script">
              <BadgeCheck size={11} aria-hidden="true" /> Verified
            </span>
          ) : null}
          {script.scriptType === "paid" ? <span className="badge badge-paid">Paid</span> : null}
          {script.isUniversal ? (
            <span className="badge badge-universal" title="Works in any game">
              <Globe size={11} aria-hidden="true" /> Universal
            </span>
          ) : null}
          {script.hasKey && !script.keyless ? (
            <span className="badge badge-key" title="Has a key system">
              <KeyRound size={11} aria-hidden="true" /> Key
            </span>
          ) : null}
          {script.isPatched ? (
            <span className="badge badge-patched" title="Marked patched">
              <ShieldAlert size={11} aria-hidden="true" /> Patched
            </span>
          ) : null}
        </span>

        <span className="library-actions">
          <button type="button" className="btn btn-secondary btn-sm" onClick={onOpen}>
            <FileCode2 size={13} aria-hidden="true" />
            Open
          </button>
          <button
            type="button"
            className="btn btn-primary btn-sm"
            onClick={onExecute}
            disabled={running}
            title={canExecute ? "Open and execute now" : "Open in editor — attach Roblox to execute"}
          >
            <Play size={13} aria-hidden="true" />
            Execute
          </button>
          <button
            type="button"
            className="icon-btn icon-btn-xs library-copy"
            aria-label={`Copy script: ${script.title}`}
            title="Copy script"
            onClick={onCopy}
          >
            <Copy size={13} />
          </button>
        </span>
      </div>
    </article>
  );
});
