# Project Health

Section-by-section status (protocol §6). States: Working / Implemented-
unverified / Partial / Broken / Not implemented. Evidence:
`docs/Attach-Debugging-Log.md`, `ENGINEERING_LOG.md`.

## Sections

### Host UI (Tauri frontend + Rust host) — Working
- Attach/detach/run/stop async off-thread; dialog shows live detail +
  ticking elapsed; detach instant even mid-attach.
- Verified live by user across multiple builds.

### Injector / manual mapper — Working (intermittent crash risk)
- Maps payload, hijack bootstrap, cookie reseed, headers erased.
- One crash on PID 10228 within <1s of ExekiStart (no pipe-connected log)
  suggests an intermittent hijack/bootstrap race (C-05). Not yet isolated.

### Payload bootstrap (CRT/TLS/unwind) — Working
- Verified across many attaches (ExekiStart → service thread consistently).

### Payload service + pipe transport — Working
- Overlapped I/O, bounded writes, hello/status/command flow proven live.
- Diagnostics logging still enabled (E-01 cleanup pending).

### Discovery: ScriptContext — Working
- Scheduler-jobs path + FakeDataModel children fallback both in place;
  SC found every live attach (idx ~68–71).

### Discovery: lua_State — Broken on 0.750 (primary blocker)
- Plain scan: nothing (slot is encrypted).
- Decrypt scan (multiple ops/keyings/layouts): no validated candidate.
- Signature getter: implemented, live match unconfirmed (CI green,
  in-game test pending on build `71c5bd0`+).
- Brute one-hop scan: too slow; thread terminated during it.

### Execution pump (`schedule_pump`) — Implemented, unverified for 0.750
- Uses vendored Luau (0.749 layout) accesses on client state.
- Will corrupt/crash if client layout differs (expected on 0.750).
- Blocked on D-009 header port after layout derivation.

### Profiles — Partial
- 0.750 profile: scheduler/FakeDataModel/SC-vtable derived live;
  execution RVAs intentionally 0 (unverified).
- 0.749 profile retained for reference; injector defaults already
  carry `job_script_context=0x1C0`.

### CI/CD — Working
- GitHub Actions green on all recent commits except the two fixed
  failures (A-01, A-02). Artifact `exeki-windows-nsis` produced per run.

## Bottleneck summary

Single bottleneck: **deterministic `lua_State` discovery + layout-matched
execution on the moving client version** (B-01/B-03/C-04/C-06). Everything
upstream (injection, transport, UI) is proven working live. Everything
downstream (pump, script run) is implemented but cannot be exercised
until discovery succeeds with a layout-correct header set.

## Overall assessment

Buildable, stable host/transport/UI. Attach reaches warmup reliably and
reports progress honestly. Not yet attachable-to-ready on 0.750.
Next engineering effort belongs entirely on the discovery/layout
derivation (NEXT_ACTIONS P0), not on further transport/UI work.
