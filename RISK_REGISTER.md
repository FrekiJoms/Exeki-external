# Risk Register (2026-12-13 audit)

Potential future problems not yet confirmed as bugs. Likelihood: L/M/H.

| ID | Risk | Likelihood | Impact | Mitigation |
|----|------|-----------|--------|------------|
| R-01 | Client version churn invalidates RVAs/layouts; vendored headers assume 0.750 (existing B-01/B-02/C-06) | H (every client update) | Attach fails or, worse, pump writes corrupt client state | Continue P0/P1 derivation; fail-closed gates already in `validate_profile`/`accept_candidate_snapshot`; fix AUD-H02-class zero bugs |
| R-02 | Payload thread terminated by client anti-cheat during discovery scans (C-04) | H on new versions | Attach hangs/crashes game | Holder-walk-only discovery (done); keep busy scans out; never call unverified getters from warmup thread |
| R-03 | Stale `readable()` region cache + unguarded `memcpy` snapshots fault after heap free (AUD-M03) | M | Roblox crash during attach | SEH-wrap snapshot reads; treat cache as hint, revalidate on AV |
| R-04 | `read_profile` absent-field fallback to hardcoded 0.749 RVAs (residual of AUD-H02) | M | Wrong-version RVAs passed to payload for future profiles | Zero-initialize `Profile{}`; require profile completeness validation in injector |
| R-05 | Payload offset `0` → `target_base + 0` semantics in `HostInitialize` (pre-fix) | M | Header bytes pass opcode distinct-count check; corrupt bytecode | Fixed Group 3: zero offset stays zero |
| R-06 | Local process squats/connects to `\\.\pipe\exeki-<pid>` (AUD-M04) | L–M | Attach DoS; command injection into payload from another local account | User-SID DACL on pipe; random suffix reintroduces guard-defeat tradeoff — document choice |
| R-07 | `payload_log` grows unbounded in `%TEMP%`; contains script source prefixes (AUD-M09) | M (long sessions/repeated attaches) | Disk fill; source disclosure to same-machine readers | Cap/rotate; strip command bodies; remove at P3 |
| R-08 | No `Cargo.lock`: CI resolves fresh Rust deps each run (AUD-M05) | M | Non-reproducible builds; surprise breakage from upstream yank/update | Commit lockfile; build with `--locked` in CI |
| R-09 | CI executor self-test non-blocking + shallow (AUD-M08) | M | Broken payload PE ships green | Fail on ctest; extend self-test (reloc/import resolution against fake image already partially covered) |
| R-10 | Monaco bundle growth (AUD-M06) | H (already 4.5 MB main) | Slow cold start in WebView2; installer size | Editor-only imports; measure with `vite build` output |
| R-11 | Settings split-brain (SQLite font_size vs localStorage) | L | Font size mysteriously reverting if storage cleared on one side only | Single source of truth; keep debounce |
| R-12 | `listen()` cleanup race duplicates listeners under StrictMode/HMR (AUD-L03) | L (production root never unmounts) | Duplicate toasts/output in dev | Adopt `disposed` pattern uniformly |
| R-13 | Hand-rolled JSON in Rust host (parse + serialize) drifts from payload emitter | M | Silent text corruption (cf. AUD-L01), injection via unescaped ids (AUD-L02) | Use serde_json both directions; fuzz parser against payload escape set |
| R-14 | Worker subsystem bit-rot: CI clones unpinned Luau tag 0.748 via FetchContent for dead code | M | Wasted CI time/network; supply-chain surface with zero product value | Remove worker + CI step after product decision (DEAD_CODE_REPORT) |
| R-15 | `memset(T+0x80, 0x10)` hardcoded thread reserved slots in `l_pump`/`schedule_pump` | M on layout change | Corrupts client lua_State if offsets move | Derive from ported headers with static asserts; gate on layout validation |
