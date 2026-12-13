# Code Audit — Exeki External (2026-12-13)

Method: staged audit. (1) Discovery — no modifications. (2) Static audit.
(3) Deep bug audit. (4) Security/performance. (5) Controlled remediation,
one group at a time. (6) Final verification. Severity/confidence per finding
in `BUG_TRACKER.md`; dead code in `DEAD_CODE_REPORT.md`; future risks in
`RISK_REGISTER.md`; progress in `AUDIT_PROGRESS.md`.

## Architecture map (Stage 1)

- **Frontend** (`src/`, React 19 + Vite 8 + Monaco): single-window editor.
  `App.tsx` (1,566 lines) owns tabs/workspace/run/attach state;
  18 components under `src/components/`; `src/lib/{format,settings,runtimeCopy}.ts`;
  `src/types.ts` mirrors Rust payloads. Entry `src/main.tsx`.
- **Host** (`src-tauri/src/`, Rust/Tauri 2): `lib.rs` state (SQLite +
  workspace + optional remote session); `commands.rs` file/workspace/
  preferences commands; `runtime.rs` thin async `run_script`/`stop_run`
  delegating to `executor.rs`; `executor.rs` (660 lines) enumerates
  `RobloxPlayerBeta.exe`, launches the injector, owns the named-pipe
  session, emits `attach-status`/`run-event`. `database.rs` two tables.
- **Injector** (`src-tauri/executor/injector/`, C++17): CLI `--pid/--dll/
  --pipe/--profile`; manual PE mapper (`mapper.cpp`), thread hijack
  bootstrap, re-injection guard on pipe names.
- **Payload** (`src-tauri/executor/payload/`, C++17 DLL, manually mapped):
  `bootstrap.cpp` (pre-CRT TLS/unwind/fault recorder), `ExekiStart` in
  `main.cpp` (pipe service loop, timer-queue workers), `luau_host.cpp`
  (1,915 lines: ScriptContext/lua_State discovery, pump, queued runs,
  `HttpGet` via WinHTTP), `pipe.cpp` (overlapped, 1s bounded writes),
  `seh_getter.cpp` (SEH-guarded client getter call).
- **Vendored Luau** (`executor/vendor/luau/`): Roblox-patched VM/compiler,
  pinned to a derived 0.750 layout (see `RECURRING_ISSUES.md` B-01/B-02).
  Excluded from line-level audit; integration points audited.
- **Local worker** (`src-tauri/worker/`): standalone Luau sandbox process.
  **Not invoked by the host** — `runtime.rs` states every run is remote.
  Built by CI and `scripts/build-windows.ps1` only. See DEAD_CODE_REPORT.
- **Config/build**: `package.json` (npm audit clean), `Cargo.toml`
  (edition 2024, rust-version 1.94), `tauri.conf.json` (NSIS, CSP
  `default-src 'self'` + Monaco blob workers), CMake for executor/worker,
  GitHub Actions `windows.yml`. No `Cargo.lock` tracked (see BUG_TRACKER).
- **Data flows**: editor `run_script(source)` → Rust (1 MiB cap) →
  pipe JSON `{command:execute}` → payload queue → pump compiles wrapped
  source with opcode encoder → `task.defer` on holder/main thread →
  `print/warn` shim events → pipe → Rust `run-event` → `App.tsx` output.
  Attach: React → `attach_process` (spawn_blocking) → injector process →
  payload pipe `\\.\pipe\exeki-<pid>` → hello/status → `ready`.

## Headline findings

| ID | Sev | Finding | Status |
|----|-----|---------|--------|
| AUD-H01 | HIGH | Save race clears dirty with stale disk content (`App.tsx` `saveTab`) | Fixed (Group 1) |
| AUD-H02 | HIGH | Injector ignores profile value `0` for u32 fields → stale `require_bypass=0xA30` written into 0.750 ScriptContext | Fixed (Group 3) |
| AUD-H03 | HIGH | Backend global sort corrupts Explorer tree nesting | Fixed (Group 2) |
| AUD-M01 | MEDIUM | `scripts/build-windows.ps1` builds dead worker, never executor → clean-tree `tauri build` fails | Fixed (Group 4) |
| AUD-M02 | MEDIUM | Sync Tauri file commands (recursive canonicalize) block UI thread | Open — recommend async |
| AUD-M03 | MEDIUM | Payload `readable()` region cache can go stale; `memcpy` without SEH | Open (C-05 area) |
| AUD-M04 | MEDIUM | Named pipe default DACL + deterministic name | Open — recommend user-only DACL |
| AUD-M05 | MEDIUM | No `Cargo.lock` in repo | Open |
| AUD-M06 | MEDIUM | Monaco full import → 4.47 MB main chunk + ~50 language workers | Open |
| AUD-M07 | MEDIUM | README local-sandbox mode/limits describe removed runtime | Fixed (Group 4 docs) |
| AUD-M08 | MEDIUM | CI treats executor self-test failure as non-blocking | Open |
| AUD-M09 | MEDIUM | Unbounded `%TEMP%\exeki-payload.log`, logs script source prefix (E-01) | Open (planned P3) |
| AUD-L01 | LOW | Rust pipe JSON parser decodes `\b`/`\f` as `b`/`f` | Fixed (Group 2) |
| AUD-L02 | LOW | `stop_run` interpolates `run_id` into JSON unescaped | Open (trusted internal id) |
| AUD-L03 | LOW | `listen()` cleanup races promise resolution (3 effects) | Open |
| AUD-L04 | LOW | `RuntimeEvent.line` / TS `line` never populated end-to-end | Open (dead plumbing) |
| AUD-L05 | LOW | Stale `TARGET_PROFILE` (0.749), unused `APP_NAME` | Fixed (Group 5) |
| AUD-L06 | LOW | Dead CSS: `.attach-detail`, `.banner-hint`, `.status-dot.pulse` | Fixed (Group 5) |

Security summary: no hardcoded secrets, no `dangerouslySetInnerHTML`,
no `eval` in `src/`; `npm audit` clean (DOMPurify pinned via overrides for
Monaco's transitive dep). CSP is restrictive. The payload's process
injection is the product's documented purpose (own-client use; README
risk notes). No CRITICAL host-app findings confirmed.

Performance summary: frontend build passes (`tsc -b && vite build`,
6.6s). Dominant cost is Monaco bundle weight (AUD-M06). Payload discovery
scan pacing/`Sleep(1)` yields are deliberate anti-termination measures
(see `ENGINEERING_LOG.md` D-011), not idle waste. `payload_log` opens the
log file per message — acceptable for diagnostics, remove with E-01.
