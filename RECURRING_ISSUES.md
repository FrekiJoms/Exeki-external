# Recurring Issues Register

Categories per protocol §2. Frequency counts observed failures this project.
Evidence detail: `docs/Attach-Debugging-Log.md`.

## A. Build / CI-CD

| ID | Issue | Freq | Root cause | Permanent fix | Status |
|----|-------|------|------------|---------------|--------|
| A-01 | Rust E0308 borrow in spawn_blocking closures | 1 | impls take `&Arc`, closures moved owned `Arc` | Borrow at call sites (`4e93927`) | Resolved |
| A-02 | C++ C2065 `kDecryptSpan` undeclared | 1 | Constant scoped inside decrypt block, referenced after it (patch-code locality) | Literal `0x2000` at use site (`71c5bd0`); review diffs for scope before push | Resolved |
| A-03 | Node 20 deprecation warning in CI | ongoing | actions/* pinned to Node 20 runtime | Bump actions when convenient; non-blocking warning only | Open (low) |

## B. Architecture / Implementation

| ID | Issue | Freq | Root cause | Permanent fix | Status |
|----|-------|------|------------|---------------|--------|
| B-01 | Version-pinned vendored Luau headers (0.749) vs moving client (0.750) | every client update | Discovery + pump depend on exact struct layouts/RVAs; headers not updated per version | Per-version header port process (D-009); treat layout as versioned data, not constants | **Open — systemic** |
| B-02 | Two execution models mixed (vendored VM on client state + client getter) | ongoing | Vendored pump assumes vendored layout == client layout | Decide after layout derivation: either port headers (vendored pump) or switch execution to client functions (RVAs per version) | Open |
| B-03 | Discovery by brute-force scanning vs deterministic lookup | every attach on new client | No verified getter RVA / slot scheme for new versions | Signature-scan getter (D-008) + confirmed slot decrypt; scans only as fallback | Open |

## C. Runtime / Functionality

| ID | Issue | Freq | Root cause | Permanent fix | Status |
|----|-------|------|------------|---------------|--------|
| C-01 | UI freeze on attach/detach/run | 3 | Sync Tauri commands doing blocking I/O on main thread | Async + spawn_blocking everywhere (`6f7f23a`, `ab43f73`) | Resolved |
| C-02 | Attach stall with no progress/error | many | Compound: dropped status events (exact-match bug) + warmup inline blocking pipe + timer race + pipe wedge | D-002..D-005 | Resolved |
| C-03 | Pipe deadlock both directions after hellos | 2 attaches observed | Redundant `ConnectNamedPipe` on connected pipe + unbounded synchronous writes | D-005 (remove reconnect, overlapped bounded writes) | Resolved (heartbeats flow) |
| C-04 | Warmup thread terminated during scan | every attach on 0.750 | Extended continuous execution of mapped payload code (scan/VQ flood) detected/terminated externally | O(1) deterministic discovery (D-007/D-008) completing in «1s; minimize payload-code residency | **Open — primary blocker** |
| C-05 | Roblox crash on attach (intermittent) | 2+ | Likely hijack/bootstrap race and/or pump touching client state with wrong-layout accesses; correlates with attach attempts, not read-only probes | Isolate via payload log stage markers; fix layout before pump (D-009); never probe-suspend threads in tests | Open |
| C-06 | `lua_State` not found on 0.750 | every attach | Encrypted slot scheme + layout differ from all tested ops/keyings/layouts | Derive exact scheme live (NEXT_ACTIONS P0) | **Open — primary blocker** |
| C-07 | Webview `fetch` to a remote API fails with "Failed to fetch" in the Tauri app but works in curl/browser | 1 (Script Library, D-014/D-015) | Tauri CSP `connect-src` in `tauri.conf.json` allows only `ipc:` — WebView2 blocks the request before the network; `img-src` likewise blocks remote thumbnails | Add each remote origin explicitly to `connect-src` (and `img-src` for images) in the CSP whenever a feature fetches remote data; test in the built Tauri binary, not just curl/browser | Resolved (D-015), awaiting rebuilt-binary verification |

## D. Performance / Bottlenecks

| ID | Issue | Freq | Root cause | Permanent fix | Status |
|----|-------|------|------------|---------------|--------|
| D-01 | VirtualQuery flood in scan (~80k/attempt) | every attempt | `readable()` syscall per field read | Region cache + bulk snapshots (`48d3524`) | Mitigated |
| D-02 | Heartbeats only between attempts | every attempt pre-fix | Progress checked after full scan | In-scan progress callback + attempt-start emit | Resolved |

## E. Maintainability / Debt

| ID | Issue | Freq | Root cause | Permanent fix | Status |
|----|-------|------|------------|---------------|--------|
| E-01 | Payload diagnostics logging left enabled (`exeki-payload.log`, emit+command logging) | since `3c8b84f` | Added for diagnosis; kept for verification cycle | Remove/quiet after attach verified live | Open (planned) |
| E-02 | Decrypt-rejection diagnostic emits in production path | since `022f7df` | Temporary troubleshooting | Remove with E-01 after verification | Open (planned) |
| E-03 | Unverified profile fields left 0 by design (correct) but no derivation pipeline | ongoing | No dumper/signature derivation wired into build | Add signature-derived RVAs where patterns exist; keep 0 = unset semantics | Open |
| E-04 | Repeated live-probe scripts in %TEMP% not versioned | ongoing | Probes ad-hoc per session | Promote the definitive derivation probe into `tools/` in-repo before next live session | Open |
