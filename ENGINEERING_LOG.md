# Engineering Log

Decision record. Detailed evidence lives in `docs/Attach-Debugging-Log.md`.
Read this + `RECURRING_ISSUES.md` + `PROJECT_HEALTH.md` + `NEXT_ACTIONS.md`
before every development session. Update after every meaningful change.

## How to use

One row per meaningful change: issue → decision → modification →
validation → side effects → status. Never repeat a failed approach
without new evidence or a documented strategy change.

## Accepted protocol (2026-12-10)

Adopted the Autonomous Engineering Reasoning & Continuous Reassessment
Protocol (observe → investigate → hypothesis → validate → plan →
implement → post-edit reassessment). Persistent memory files created:
this log, `RECURRING_ISSUES.md`, `PROJECT_HEALTH.md`, `NEXT_ACTIONS.md`.

## Decisions

### D-001 — Async Tauri commands + cancellable attach session
- Issue: UI froze on attach/detach (sync commands on main thread).
- Decision: `spawn_blocking` workers; session registered before injection
  with cancel flag; optimistic frontend detach.
- Validation: CI green; user confirmed detach instant mid-attach.
- Status: resolved.

### D-002 — Payload warmup on separate timer worker
- Issue: inline 60s warmup blocked pipe reads; detach never processed.
- Decision: `HostInitialize` quick-validate only; `HostRunWarmup` on its
  own timer-queue worker; service loop reads commands immediately.
- Validation: heartbeats + detach during warmup work live.
- Status: resolved.

### D-003 — Reader prefix-match for `initializing:` statuses
- Issue: all warmup progress dropped (exact-match bug).
- Decision: prefix-match, surface payload text as dialog detail.
- Status: resolved.

### D-004 — Timer-queue publication ordering
- Issue: warmup never started when service callback copied context before
  `timer_queue` was stored (fallback raw thread killed by Hyperion).
- Decision: publish queue before creating due-immediate timer; fresh
  queue fallback in service loop.
- Validation: warmup entry logs present after fix.
- Status: resolved.

### D-005 — Overlapped bounded pipe writes; drop redundant reconnect
- Issue: both-directions pipe wedge after hellos (threads frozen in
  `NtWriteFile`, opposite ends in `NtReadFile`, buffers ~empty).
- Decision: overlapped I/O + 1s write timeout (drop event, never wedge
  thread); remove redundant `ConnectNamedPipe`+hello on connected pipe.
- Validation: heartbeats flow live (`emit status ok=1` every ~2s).
- Status: resolved.

### D-006 — Fast scan: region cache + bulk snapshots + in-scan progress
- Issue: per-candidate `VirtualQuery` (~80k/attempt) made attempts take
  tens of seconds; heartbeats only between attempts looked frozen.
- Decision: last-region cache in `readable()`, bulk block reads, header
  prefilter, progress callback inside scan loops, yields, dialog
  elapsed timer.
- Validation: heartbeats advance during attempt 1 live.
- Status: resolved (performance), discovery correctness separate (D-008).

### D-007 — Encrypted-slot decrypt scan (executor-standard)
- Issue: `lua_State*` in ScriptContext is obfuscated on current clients;
  plain scans find only ciphertext.
- Decision: scan slots with add/sub/xor/reverse-sub ops keyed by slot
  address / SC base / offset (per-half + full-width), validate by header
  + shared-identity chain. Later added xor-low variant
  (`stored ^ (uint32)slot` both halves, from public getter decompile)
  and accessor-subobject (`holder+24`) variant.
- Validation: live probes found **no** validating candidate under tested
  ops/keyings on 0.750 → encryption scheme/layout differ; see
  RECURRING_ISSUES R-01. Infrastructure retained (cheap, runs first).
- Status: open — needs exact 0.750 scheme.

### D-008 — Signature-scan client getter (replaces vtable trial)
- Issue: brute scans get the warmup thread terminated within ~2–10s
  (external termination while executing mapped payload code).
- Decision: locate `ScriptContext::getGlobalState` by byte signature in
  payload (zzhub client pattern + RbxStu V4 pattern), call via existing
  VEH-guarded getter, accept only identity-validated results. Vtable
  trial (previous commit) removed: calling 64 unknown slots wedged the
  thread (slot 0 returned non-state; later slots hang/kill risk).
- Validation: pending live test on 0.750 (CI green expected; pattern
  match on this client unconfirmed — Studio pattern already missed).
- Status: open — awaiting in-game live test.

### D-009 — Per-version header port (planned, not yet implemented)
- Issue: vendored Luau headers pinned to 0.749 layout; client 0.750
  layout differs (candidates match neither vendored nor lfdyn at any
  shift tested). `schedule_pump` uses vendored struct accesses on the
  client `lua_State` — wrong layout = memory corruption/crash risk even
  if discovery succeeds.
- Decision (planned): port vendored headers (`lstate.h`, `lobject.h`
  CommonHeader, `lua.h` RobloxExtraSpace, `global_State`, `CallInfo`)
  to the confirmed 0.750 layout once derived live; accept dropping
  0.749 runtime support (profile already gates by exact client version).
- Status: blocked on live layout derivation (see NEXT_ACTIONS).

### D-010 — Live derivation attempts on 0.750 (2026-12-10, negative results)

- Signature scans (zzhub client pattern, RbxStu V2/V4 patterns) over live
  `.text`: **0 hits** after fixing an 8MB-chunk partial-read flaw that
  invalidated earlier scans (reads now 64KB + partial-return handling).
  Patterns are for other builds; do not retry without new patterns.
- Facet-cmp hunt (`cmp eax,3` prefilter → 710 candidates, disasm scoring):
  top windows are false positives (xorps noise); getter not identified.
- lfdyn-layout chain probe (their `ValidState` port, `userdata@0x80`):
  0 valid states on menu PID 11788. In-game runs were interrupted by
  process exits before completion — rerun in-game before concluding
  layout mismatch.
- SC plaintext slots `+0x768/+0x770` point to the same object in every
  process; dumped once: a **TString** (URL string), not `lua_State`.
  Closed lead.
- Decrypt matrix (per-half/full/xor-low × slot/base/off/zero/module/
  vtable keys, generalized belongs): 0 validated hits in-game and menu.
- Slot +4600 / +5216 / +80 rejection diagnostics confirmed working;
  those candidates are false positives (no ownership chain).
- Decision: stop blind scanning (protocol §5). Next session: ONE
  in-game, user-present run of `tools/probe_0750_layout.py` (fast,
  read-only), then header port (D-009) from its dumps. Vtable trial
  removed in `4b2c797` — do not reintroduce without screening.

### D-011 — Remove brute-force one-hop scan; cache signature scan
- Issue: warmup thread reliably terminated during the one-hop scan
  (dialog frozen at last heartbeat, no error — observed every attach
  on 0.750, e.g. PID 28340/21480/12428). Signature scan also repeated
  a ~100MB .text scan on *every* warmup attempt.
- Decision (protocol §5 bottleneck elimination): delete the one-hop
  brute-force section entirely (never succeeded on 0.750); cache
  signature-scan hits per warmup (`g_sigscan_tried`/`g_sigscan_hits`,
  reset in `HostInitialize`). Discovery now: profile slot → signature
  getter (cached) → decrypt/xor-low scans → plain direct loop →
  profile getter. Failed discovery cycles fast attempts and fails
  cleanly at the 60s deadline instead of wedging silently.
- Validation: pending CI + next live attach (expect attempt heartbeats
  advancing 1,2,3… or a clean deadline error — never a frozen attempt 1).
- Status: implemented, awaiting CI + live test.

### D-012 — Custom frameless installer (Option C), FrekiDev publisher, v1.0.0
- Issue: Installer used the stock Tauri NSIS wizard with `Exeki` publisher
  and `0.1.0` version metadata.
- Decision: Added a dedicated lightweight Tauri 2 + Rust self-extracting
  ZIP installer crate (`installer/src-tauri/`) with a static frameless
  dark cockpit UI (`installer/ui/`) matching Exeki External's tokens,
  beginner-friendly copy, current-user-only install (`%LOCALAPPDATA%\Exeki External`),
  native Win32 COM shortcuts, HKCU uninstall registration (`Publisher = FrekiDev`),
  and a matching dark `--uninstall` flow. Bumped app version to `1.0.0`
  and aligned `FrekiDev` across `src-tauri/tauri.conf.json` and `Cargo.toml`.
  Wired `scripts/package-installer.ps1` into `scripts/build-windows.ps1`
  and `.github/workflows/windows.yml` (`exeki-windows-setup` artifact,
  keeping `exeki-windows-nsis` as fallback).
- Validation: `npm run build`, `node --check installer/ui/app.js`, JSON
  validation, and PowerShell parser checks passed locally; Rust/MSVC
  installer build pending `.github/workflows/windows.yml` on `windows-2022`.
- Status: implemented, awaiting CI build.

### D-013 — Auto-open most recent workspace on startup
- Issue: App loaded `recentWorkspaces` from SQLite on launch but left the
  workspace closed until the user manually picked it again; `open_recent_workspace`
  also did not refresh `opened_at`, so switching to an older recent folder
  did not promote it to the top for the next restart.
- Decision: On startup (`get_preferences` effect in `src/App.tsx`),
  automatically reopen `recentWorkspaces[0]` silently via `open_recent_workspace`
  and load its file tree (falling back cleanly to empty state if the folder
  was removed). Updated `pick_workspace` and `open_recent_workspace` in
  `src-tauri/src/commands.rs` to record millisecond-precision `opened_at`
  timestamps (`strftime('%Y-%m-%d %H:%M:%f', 'now')`).
- Validation: `npm run build` passed locally; Rust compilation verified via
  `.github/workflows/windows.yml`.
- Status: implemented, awaiting CI build.

### D-014 — Script Library panel powered by ScriptBlox (2026-12-14)
- Issue: Exeki had no way to discover or load existing scripts for a game;
  users had to copy scripts from websites/Discord by hand.
- Decision: Added a Script Library sidebar panel (new ActivityRail icon
  below Explorer, `Ctrl+Shift+L`, command-palette entry) backed by the
  free keyless ScriptBlox public API (`/api/script/search` +
  `/api/script/fetch`, verified live: search matches game names and
  `placeId=` filters one exact game; CORS `*` confirmed, so the Tauri
  webview calls it directly with no Rust/network change). Search covers
  game/script/PlaceId with free/verified/universal/hide-patched/no-key
  filters and sorting; clicking a card's game applies its PlaceId filter.
  Open loads the script into a new editor tab (`library:<id>`), Execute
  opens then runs through the existing `runActive` path (pre-syncing
  `activeTabRef` so the new tab is seen in the same tick). Sidebar state
  generalised from `explorerOpen: boolean` to
  `sidebarView: "explorer" | "library" | null` (`Ctrl+B` unchanged in
  behaviour). Panel footer shows the required "Powered by
  ScriptBlox.com" attribution. rscripts.net was rejected (401 without a
  key); robloxscripts.com/RoScripts kept as documented fallbacks only.
- Validation: `npm run build` (tsc + vite) locally; ScriptBlox endpoints
  probed live with curl (search, `placeId=2753915549` fetch, trending).
  No Rust/tsconfig changes; native build verified via
  `.github/workflows/windows.yml` on CI.
- Status: implemented, awaiting CI build.

### D-015 — Custom multi-resolution installer icon
- Issue: Custom installer (`installer/src-tauri/icons/`) and fallback NSIS
  setup reused the main app icon without a setup badge.
- Decision: Designed a transparent-background Exeki Setup icon (`installer-icon.svg`:
  obsidian squircle, teal `{·}` mark with warm amber center dot, and
  bottom-right teal install-arrow badge), rendered `32/128/256/512` PNGs
  and a 7-frame (`16..256`) `icon.ico` into `installer/src-tauri/icons/`,
  and wired `src-tauri/icons/installer.ico` into `bundle.windows.nsis.installerIcon`.
- Validation: Visually inspected `128x128@2x.png` and `32x32.png` and
  verified all 7 PNG frames in both `.ico` files plus `tauri.conf.json` parsing.
- Status: resolved.

### D-015 — Script Library fetch blocked by Tauri CSP (2026-12-14)
- Issue: Script Library panel (D-014) showed "Could not load scripts /
  Failed to fetch" deterministically in the Tauri app, while the same
  ScriptBlox requests succeeded from curl in a shell (HTTP 200, CORS
  `*` present).
- Root cause: `src-tauri/tauri.conf.json` CSP was
  `connect-src ipc: http://ipc.localhost` with no ScriptBlox origin, so
  WebView2 blocked the webview `fetch` before it reached the network.
  Dev/browser contexts have no such CSP, which is why shell/browser
  tests passed.
- Decision: Add only `https://scriptblox.com` to `connect-src` and
  `img-src` (thumbnails) in the CSP; all other restrictions unchanged.
- Validation: CSP inspected in source; exact mount/search requests
  re-probed from shell (HTTP 200); `npm run build` passed. Native
  end-to-end retest requires a rebuilt Tauri binary (CI
  `.github/workflows/windows.yml`).
- Status: fixed, awaiting rebuilt-binary verification.

## Validation baseline

- CI (GitHub Actions `windows.yml`): green on `022f7df`, `2417aac`,
  `198e6a8`, `fe6abf6`, `7560b84`. `4b2c797` failed C2065 (scope bug,
  fixed in `71c5bd0`); `48555849776` (71c5bd0) result pending at time
  of writing.
- No local MSVC/CMake/Rust toolchain; CI is the compile check.
  Node available locally; frontend also builds in CI.
