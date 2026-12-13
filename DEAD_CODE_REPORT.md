# Dead Code Report (2026-12-13)

Removal rule applied: nothing deleted on name-search alone where the code
is an intentional, documented disable with a re-enable path. Such items are
listed as *documented-dead* with a recommendation instead of removal.

## Removed in this audit

| Item | Location | Evidence |
|------|----------|----------|
| `has_active_session()` | `src-tauri/src/executor.rs` | Single reference (its own definition); module is private to the binary crate |
| `APP_NAME` export | `src/version.ts` | Export count 1 (definition only) |
| `.attach-detail`, `.banner-hint`, `.status-dot.pulse` (+ reduced-motion override) | `src/styles.css:3083,3040,2051,3945` | Class names occur nowhere in TSX (dynamic names like `run-${tone}` verified distinct) |

## Confirmed dead — not removed (product/decision needed)

| Item | Location | Why not removed now |
|------|----------|---------------------|
| Local Luau worker (`exeki-luau-worker`, 273-line `main.cpp` + CMake FetchContent) | `src-tauri/worker/` | Never spawned by host (`runtime.rs`: "every run is remote"). CI still builds it. Removal is a product decision (drop local mode formally, or rewire). Build script no longer builds it (AUD-M01); CI step remains until decision. |
| `try_signature_getters()` + `SigPattern`/`parse_sig_pattern`/`sig_matches`, `g_sigscan_*` state (~200 lines) | `payload/luau_host.cpp:1068-1232` | Intentionally uncalled; in-code note (lines 1248-1258) documents re-enable only from a hijacked legit thread. Dead today, deliberate. |
| Plain/decrypt/xor-low slot scans after `return nullptr;` | `payload/luau_host.cpp:917-982` | Unreachable by construction; comment documents busy scans get the warmup thread killed. Reference implementation for a future scheme — extract or delete at D-009 port. |
| `LaunchArgs.offset_to_resume` / profile `to_resume` | `exeki_launch.h:79`, injector `main.cpp:304` | Set by injector, never read by payload (`HostInitialize` copies no such field; `Config` has none). Kept for ABI stability of the shared launch block. |
| `LaunchArgs.reserved_whitelist[3]`, `page_mask`, `page_shift` | `exeki_launch.h:85-90` | Documented in-header as never-populated ABI placeholders. |
| `RuntimeEvent.line` (Rust) + `RuntimeEventPayload.line` (TS) | `executor.rs:37-44,87-94`, `types.ts:19-24` | Always `None`/absent; frontend recovers line numbers by regex (`extractLineNumber`). Remove plumbing or wire payload `line` field through. |
| Byte-identical `json.cpp`/`json.h` copies | `payload/` vs `injector/` (SHA-256 equal) | Duplication, not dead: two standalone binaries. Drift risk — recommend one shared source compiled by both CMake targets. |

## Checked and alive (false-positive guards)

- All 18 `src/components/*` components are rendered from `App.tsx`.
- Monaco `beforeMount` language registration, `KeyboardShortcuts` lists,
  `ShortcutList` (Settings) — rendered.
- Dynamic CSS classes (`run-${tone}`, `toast-${severity}`,
  `resize-${orientation}`, console kind classes) — alive by construction.
- `dompurify` npm override — pins Monaco's transitive vulnerable version;
  not a direct dependency, correctly kept.
- `vendored_layout_ok`/`layout_0750_ok`/`lfdyn_layout_ok`/`holder_thread_ok`
  — all reachable via `accept_candidate_snapshot`.
- `docs/*`, `tools/*.py` probes — referenced by `NEXT_ACTIONS.md` P0.

## Minor export hygiene (no action taken)

`SETTINGS_KEY`, `Shortcut` type, `isReducedMotion` are exported but only
used inside their own modules. Harmless in a single-app bundle; unexport
opportunistically in a future touch.
