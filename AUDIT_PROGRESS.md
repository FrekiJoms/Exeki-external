# Audit Progress (2026-12-13)

## Stage checklist

- [x] **1. Discovery** — repo map in CODE_AUDIT.md. Stack: React 19/Vite 8/
  Monaco frontend, Rust/Tauri 2 host (SQLite, pipe session), C++17
  injector + manually-mapped payload + vendored Roblox Luau, dead local
  worker. No modifications made during this stage.
- [x] **2. Static audit** — `tsc -b` strict + `noUnusedLocals` clean;
  export/reference census; CSS class census; byte-identical duplicate
  detection (`json.cpp`); dead-code verification incl. dynamic-import/
  registration guards (DEAD_CODE_REPORT.md).
- [x] **3. Deep bug audit** — logic/async/state/edge-case trace of
  `App.tsx`, components, `commands.rs`, `executor.rs`, `runtime.rs`,
  payload `luau_host.cpp`/`main.cpp`/`pipe.cpp`/`bootstrap.cpp`,
  injector `main.cpp`/`process.cpp`/`mapper.cpp` (PE/import/reloc paths).
  Explorer sort bug reproduced by simulation.
- [x] **4. Security & performance** — secrets/XSS/CSP/pipe-DACL review;
  `npm audit` clean; bundle measured via production build; sync-command
  and cache risks recorded (BUG_TRACKER.md, RISK_REGISTER.md).
- [x] **5. Controlled remediation** — sequential groups, diff-reviewed:
  - Group 1 (frontend): AUD-H01 save-race fix.
  - Group 2 (Rust): AUD-H03 tree order + AUD-L01 `\b`/`\f` decode.
  - Group 3 (C++): AUD-H02 profile-zero semantics (injector + payload).
  - Group 4 (build/docs): AUD-M01 build script + AUD-M07 README staleness.
  - Group 5 (cleanup): dead Rust fn, dead exports/CSS, stale profile copy.
  - Audited-but-not-removed documented-dead C++ (signature scan,
    unreachable scans, worker) — see DEAD_CODE_REPORT.md.
- [x] **6. Final verification** — see below.

## Verification (observed, not assumed)

- `npm run build` on unmodified tree: **pass** (tsc + vite; warnings only
  for chunk size — AUD-M06).
- `npm audit`: **0 vulnerabilities** (72 deps).
- Rust/C++ toolchains (cargo/rustc/cmake/cl) are **not installed on this
  machine** — `cargo check`, CMake builds, and `ctest` could not run here.
  Rust/C++ fixes were kept to minimal, mechanically-reviewable diffs and
  **require the CI `windows.yml` run as their compile gate**. Do not treat
  this audit as CI-green until that workflow passes.
- Frontend fixes re-verified with `npm run build` after edits.
- `git diff` reviewed per group; no unrelated files touched.

## Outstanding (deliberately not fixed without compile/runtime verification)
AUD-M02 sync commands, AUD-M03 readable-cache SEH, AUD-M04 pipe DACL,
AUD-M06 Monaco bundle surgery, AUD-L02 serde_json serialization,
AUD-L03 listener cleanup pattern. Each is small but compile- or
runtime-sensitive; listed with recommendations in BUG_TRACKER.md.

## Pre-existing blockers (unchanged by this audit)
0.750 end-to-end attach (`lua_State` discovery/pump) remains as documented
in PROJECT_HEALTH.md / NEXT_ACTIONS.md P0–P2. This audit did not alter
discovery behavior except AUD-H02's zero-field correction, which removes
an invalid write on the discovery path.
