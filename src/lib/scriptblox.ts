import type { LibraryFilters, LibraryPage, LibraryScript } from "../types";

/**
 * ScriptBlox public API client (https://docs.scriptblox.com).
 *
 * Keyless, CORS `Access-Control-Allow-Origin: *` (verified live), so the
 * Tauri webview can call it directly — no Rust/network dependency needed.
 * Catalogue search matches game names too (`q=blox fruits` hits Blox
 * Fruits scripts), and `placeId` filters to one exact Roblox game.
 * Attribution is required: the library panel shows "Powered by
 * ScriptBlox.com" (see ScriptLibrary footer).
 */
const API_BASE = "https://scriptblox.com/api/script";
export const SCRIPTBLOX_HOME = "https://scriptblox.com";

const PAGE_SIZE = 20;

type RawGame = {
  name?: unknown;
  gameId?: unknown;
  imageUrl?: unknown;
};

type RawScript = {
  _id?: unknown;
  title?: unknown;
  slug?: unknown;
  game?: RawGame;
  image?: unknown;
  script?: unknown;
  verified?: unknown;
  key?: unknown;
  keyless?: unknown;
  isUniversal?: unknown;
  isPatched?: unknown;
  scriptType?: unknown;
  views?: unknown;
  executes?: unknown;
  likeCount?: unknown;
  createdAt?: unknown;
};

type RawResponse = {
  result?: {
    scripts?: unknown;
    totalPages?: unknown;
  };
  message?: unknown;
};

function asString(value: unknown): string {
  return typeof value === "string" ? value : "";
}

function asNumber(value: unknown): number {
  return typeof value === "number" && Number.isFinite(value) ? value : 0;
}

function asBool(value: unknown): boolean {
  return value === true;
}

/** ScriptBlox returns some image paths relative to its own origin. */
function absoluteUrl(value: unknown): string | null {
  const text = asString(value).trim();
  if (!text) return null;
  if (/^https?:\/\//i.test(text)) return text;
  return `${SCRIPTBLOX_HOME}${text.startsWith("/") ? "" : "/"}${text}`;
}

function normalizeScript(raw: RawScript): LibraryScript | null {
  const id = asString(raw._id).trim();
  const title = asString(raw.title).trim();
  if (!id || !title) return null;

  const slug = asString(raw.slug).trim();
  const inline = asString(raw.script).trim();
  const script =
    inline ||
    (slug
      ? `loadstring(game:HttpGet("${SCRIPTBLOX_HOME}/raw/${slug}"))()`
      : `-- ${title}\n-- Open this script on ScriptBlox to copy the full source.`);

  const placeId = asNumber(raw.game?.gameId);

  return {
    id,
    title,
    slug,
    gameName: asString(raw.game?.name).trim() || "Universal",
    gamePlaceId: placeId > 0 ? placeId : null,
    gameImageUrl: absoluteUrl(raw.game?.imageUrl),
    imageUrl: absoluteUrl(raw.image),
    script,
    verified: asBool(raw.verified),
    hasKey: asBool(raw.key),
    keyless: asBool(raw.keyless),
    isUniversal: asBool(raw.isUniversal),
    isPatched: asBool(raw.isPatched),
    scriptType: asString(raw.scriptType).trim().toLowerCase() || "free",
    views: asNumber(raw.views),
    executes: asNumber(raw.executes),
    likeCount: asNumber(raw.likeCount),
    createdAt: asString(raw.createdAt),
  };
}

export type LibraryQuery = {
  /** Free-text search over script titles, games and tags. Empty = home feed. */
  query: string;
  /** Exact Roblox PlaceId filter (numeric string). Empty = all games. */
  placeId: string;
  page: number;
  filters: LibraryFilters;
  signal?: AbortSignal;
};

export async function fetchLibraryScripts({
  query,
  placeId,
  page,
  filters,
  signal,
}: LibraryQuery): Promise<LibraryPage> {
  const trimmedQuery = query.trim();
  const trimmedPlaceId = placeId.trim();
  const useSearch = trimmedQuery.length > 0;
  const params = new URLSearchParams();
  params.set("page", String(Math.max(1, page)));
  params.set("max", String(PAGE_SIZE));
  params.set("sortBy", filters.sortBy);
  params.set("order", "desc");
  if (filters.freeOnly) params.set("mode", "free");
  if (filters.verifiedOnly) params.set("verified", "1");
  if (filters.universalOnly) params.set("universal", "1");
  if (filters.hidePatched) params.set("patched", "0");
  if (filters.hideKeySystem) params.set("key", "0");
  if (/^\d+$/.test(trimmedPlaceId) && trimmedPlaceId !== "0") {
    params.set("placeId", trimmedPlaceId);
  }
  if (useSearch) {
    params.set("q", trimmedQuery.slice(0, 100));
    params.set("strict", "false");
  }

  const endpoint = useSearch ? `${API_BASE}/search` : `${API_BASE}/fetch`;
  const response = await fetch(`${endpoint}?${params.toString()}`, {
    headers: { Accept: "application/json" },
    signal,
  });

  const payload = (await response.json().catch(() => null)) as RawResponse | null;
  if (!response.ok) {
    const message =
      payload && typeof payload.message === "string" && payload.message.trim()
        ? payload.message
        : `ScriptBlox request failed (HTTP ${response.status}).`;
    throw new Error(message);
  }
  if (!payload?.result || !Array.isArray(payload.result.scripts)) {
    throw new Error("Unexpected response from ScriptBlox.");
  }

  const scripts = (payload.result.scripts as RawScript[])
    .map(normalizeScript)
    .filter((script): script is LibraryScript => script !== null);
  const totalPages = Math.max(1, asNumber(payload.result.totalPages) || 1);

  return { scripts, page: Math.max(1, page), totalPages };
}

/** Compact count for meta rows: 950, 1.2k, 3.4M. */
export function formatCount(value: number): string {
  if (!Number.isFinite(value) || value <= 0) return "0";
  if (value < 1000) return String(Math.round(value));
  if (value < 1_000_000) {
    const scaled = value / 1000;
    return `${scaled >= 100 ? Math.round(scaled) : scaled.toFixed(1).replace(/\.0$/, "")}k`;
  }
  const scaled = value / 1_000_000;
  return `${scaled >= 100 ? Math.round(scaled) : scaled.toFixed(1).replace(/\.0$/, "")}M`;
}

/** Safe `.luau` file name for a library tab opened from a script title. */
export function libraryFileName(script: LibraryScript): string {
  const base =
    script.slug
      .replace(/-\d+$/, "")
      .replace(/[^a-zA-Z0-9-_]+/g, "-")
      .replace(/-+/g, "-")
      .replace(/^-|-$/g, "")
      .slice(0, 56) ||
    script.title
      .replace(/[^a-zA-Z0-9-_]+/g, "-")
      .replace(/-+/g, "-")
      .replace(/^-|-$/g, "")
      .slice(0, 56) ||
    "script";
  return `${base}.luau`;
}
