# Bug Tracker (2026-12-13 audit)

Severity: CRITICAL/HIGH/MEDIUM/LOW/INFORMATIONAL. Confidence:
Confirmed (reproduced/directly verified) / Probable / Potential.

## AUD-H01 — HIGH / Confirmed — Save race marks tab clean with stale content
- **Where:** `src/App.tsx` `saveTab` (await `write_text_file` with captured
  `tab.content`, then `saved: item.content` from latest state).
- **Repro:** Type in editor → Ctrl+S → type more during the async write →
  tab shows clean; disk has the older text. Close/restart loses newer edits.
- **Fix (Group 1):** `saved` = the exact written content;
  `dirty = item.content !== writtenContent`.
- **Validation:** `npm run build` (tsc strict + vite) passes. Manual
  type-during-save check still recommended in the desktop app.

## AUD-H02 — HIGH / Confirmed — Profile `0` ignored; stale RVA written to client
- **Where:** `executor/injector/main.cpp` `read_profile` — u32 fields use a
  zero-initialized `temporary` and `if (temporary)` before assigning, so a
  profile value of `0` (0.750: `require_bypass: 0` = disabled) keeps the
  hardcoded 0.749 default `0xA30`. Payload `luau_host.cpp` `find_lua_state`
  then writes byte `1` at `ScriptContext+0xA30` when readable.
- **Impact:** Arbitrary byte write into an unverified client field on 0.750.
- **Fix (Group 3):** assign u32 profile fields whenever the key is present
  (including 0). Residual: fields *absent* from a profile still fall back to
  hardcoded 0.749 defaults in `Profile{}` — consider zero-initializing.
- **Validation:** code/diff review only locally (no MSVC/CMake toolchain on
  this machine); CI `windows.yml` build is the compile gate.

## AUD-H03 — HIGH / Confirmed — Explorer tree corruption from backend sort
- **Where:** `src-tauri/src/commands.rs` `list_workspace_files` global
  `entries.sort_by(name)` after DFS; `Explorer.tsx` `buildTree` assumes
  DFS pre-order (stack by depth).
- **Repro (simulated with the exact algorithms):** entries `src/`(d0),
  `src.lua`(d0), `src/main.luau`(d1) sort to `src, src.lua, src/main.luau`;
  `main.luau` becomes a child of the `src.lua` **file** node.
- **Fix (Group 2):** sort siblings within each directory during collection;
  drop the global sort, preserving pre-order.
- **Validation:** Node simulation of pre-fix order (wrong) vs DFS order
  (correct). Rust compile unverified locally — CI gate.

## AUD-M01 — MEDIUM / Confirmed — Local build script cannot build a clean tree
- **Where:** `scripts/build-windows.ps1` builds only the dead worker, never
  the executor; `tauri.conf.json` resources (`executor/exeki-injector.exe`,
  `exeki-payload.dll`, `roblox-0.7xx.json`) absent on a clean checkout
  (verified by directory listing) → `tauri build` fails or bundles stale files.
- **Fix (Group 4):** build executor, run its test (fail-fast), copy the four
  artifacts exactly as CI does; drop the worker build.

## AUD-L01 — LOW / Confirmed — `\b`/`\f` corrupted in pipe output text
- **Where:** payload `json::escape` emits `\b`/`\f`; Rust
  `parse_json_string_field` falls to `other => push(other)` → literal `b`/`f`.
- **Fix (Group 2):** explicit `'b'`/`'f'` arms.

## Fixed in audit (stale/dead surface, Group 5)
- `TARGET_PROFILE` said 0.749 only → now lists bundled 0.749/0.750 profiles.
- Removed dead `APP_NAME`, dead Rust `has_active_session`, dead CSS rules
  (see DEAD_CODE_REPORT.md).

## Open (documented, not fixed this pass)
| ID | Sev/Conf | Issue | Recommendation |
|----|----------|-------|----------------|
| AUD-M02 | MEDIUM/Probable | Sync file commands block UI thread; `list_workspace_files` canonicalizes ≤2000 entries recursively | `async` + `spawn_blocking` like attach/run (D-001 pattern) |
| AUD-M03 | MEDIUM/Potential | `readable()` caches region; freed region → `memcpy` AV in payload | SEH-guard snapshots or revalidate on fault (C-05) |
| AUD-M04 | MEDIUM/Potential | Pipe DACL default; deterministic name `exeki-<pid>` connectable by other local processes | Explicit DACL for current user SID |
| AUD-M05 | MEDIUM/Confirmed | No `Cargo.lock` tracked | `cargo generate-lockfile`, commit it |
| AUD-M06 | MEDIUM/Confirmed | Monaco full import: 4.47 MB main, ts worker 6.9 MB, ~50 lang chunks | Editor-only Monaco imports + minimal workers |
| AUD-M08 | MEDIUM/Confirmed | CI: `ctest` failure reset to exit 0 (`windows.yml:41`); self-test only checks PE surface | Fail CI on test failure |
| AUD-M09 | MEDIUM/Confirmed | `payload_log` unbounded temp log; logs command prefix incl. script source (E-01/E-02) | Gate behind debug macro; rotate/cap (planned P3) |
| AUD-L02 | LOW/Potential | `stop_run` format! interpolates `run_id` unescaped (`executor.rs:658`) | Serialize all commands via serde_json |
| AUD-L03 | LOW/Probable | `listen()` unlisten may resolve after cleanup (3 effects in `App.tsx`) | `disposed` flag pattern already used for `onCloseRequested` |
| AUD-L04 | LOW/Confirmed | `line` field plumbed Rust→TS but never populated | Wire through or delete (DEAD_CODE_REPORT) |
| — | LOW/Potential | Ctrl+Enter: Monaco action + window handler may double-fire; `runningRef` syncs on render, not synchronously in `runActive` | Set guard ref synchronously at run start |
| — | LOW/Confirmed | Duplicate settings truth: SQLite `font_size` only vs localStorage full `Settings` | Single store; DB writes debounced already |

## Explicitly checked, no bug found
No secrets in tree. No XSS sinks (`dangerouslySetInnerHTML`/`eval`) in
`src/`. `npm audit`: 0 vulnerabilities. `tsc` strict + `noUnusedLocals`
clean. Workspace path containment (`ensure_under_root` on canonicalized
paths, symlink skip) sound for a local single-user app. Profile selection
fails closed on version mismatch (`select_profile_for_version`).
