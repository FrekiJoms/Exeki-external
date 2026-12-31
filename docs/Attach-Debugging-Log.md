# Attach Debugging Log — Roblox 0.750 (`version-70bb79661b974de9`)

Categorized record of the attach failures, root causes (with evidence), fixes,
and what remains. Commits are on `main`; CI is GitHub Actions
`.github/workflows/windows.yml` (artifact `exeki-windows-nsis`).

---

## 1. Symptom timeline

| # | Symptom | Stage |
|---|---------|-------|
| 1 | Injection fails immediately (`STATUS_INVALID_THREAD`, bootstrap crashes, partial writes) | Pre-`f49a1fe` |
| 2 | "Attaching external bridge…" takes a long time | `f49a1fe` build |
| 3 | Clicking **Detach** mid-attach makes the app unresponsive | `f49a1fe` build |
| 4 | After detach fix: window responsive, but attach sits at a static message | `6f7f23a` |
| 5 | Stuck at bare `initializing` for minutes (no timeout either) | `c989d54` |
| 6 | First heartbeat visible (`initializing: locating…`), then silence | `4e93927` |
| 7 | Heartbeats advance (attempt 1, 2s→10s), then thread vanishes; dialog shows ticking `(Ns)` but never `ready` | `2417aac` / `022f7df` |

## 2. Root causes found (evidence-backed)

### 2.1 Synchronous Tauri commands froze the UI
`attach_process`/`detach_process`/`run_script` were sync commands → main
thread. Attach blocked seconds (injector process + up to 30s pipe poll);
detach blocked on a pipe write. Window unresponsive; detach click unreachable.
**Fix (`6f7f23a`, `ab43f73`):** async commands on `spawn_blocking` workers;
session registered *before* injection with a cancel flag so mid-attach
detach aborts the attach instead of resurrecting it; optimistic frontend
detach; late warmup events for cancelled sessions dropped in the pipe reader.

### 2.2 Payload warmup blocked the pipe service loop for 60s
`HostInitialize` ran the locate loop inline; detach commands were never read.
**Fix (`6f7f23a`):** warmup scheduled on a separate timer-queue worker
(`HostRunWarmup`); service loop reads commands immediately; `detach` calls
`HostShutdown`. Shutdown checks added inside the scan loops.

### 2.3 Warmup progress was silently dropped by the Rust reader
Payload sends status text in the `status` field (`"initializing: …"`); the
reader exact-matched `"initializing"` and `continue`d. Dialog froze on the
attach-return text. **Fix (`c989d54`):** prefix-match + surface the text.

### 2.4 Timer-queue publication race → warmup never started
Service timer is due-immediately; `service_loop` copies `ServiceContext` by
value on entry and used `timer_queue` to schedule warmup. The queue was
stored *after* timer creation, so the copy could see `nullptr` → fallback
raw thread in mapped memory → Hyperion kills it → no warmup, no emits, no
deadline error (bare `initializing` forever; screenshot-confirmed).
**Fix (`152d17b`):** publish queue before creating the service timer; fresh
`CreateTimerQueue()` fallback instead of raw thread.

### 2.5 Named-pipe deadlock after the hellos (both directions)
Payload diagnostics log proved: warmup thread entered, first emit never
completed. Thread sampling: warmup threads frozen in `NtWriteFile`, service
threads in `NtReadFile`, Exeki readers in `NtReadFile`, Exeki detach writers
in `NtWriteFile` — while pipe quotas showed ~1MB free. Trigger suspect: the
redundant second `ConnectNamedPipe`+hello on the already-connected pipe at
the top of the service loop. **Fix (`ab43f73`):** removed redundant
reconnect/hello (only reconnect after disconnect); payload pipe switched to
**overlapped I/O with 1s bounded writes** (drop event on timeout instead of
wedging the thread); `CreateTimerQueueTimer` race also fixed there.

### 2.6 CI borrow error in async run/stop
`spawn_blocking` closures moved `Arc` but impls take `&Arc` (E0308).
**Fix (`4e93927`):** borrow at call sites.

### 2.7 Scan too slow + invisible progress
Per-candidate `VirtualQuery` (~80k/attempt); heartbeats only *between*
attempts. One attempt took tens of seconds → looked frozen; thread was
terminated during attempt 1 in the `4e93927` build (tid gone, no return log).
**Fix (`48d3524`):** last-region cache in `readable()` (mutex-guarded),
bulk block snapshots, header prefilter before field reads, progress emits
at attempt start and *during* the scan, yields in scan loops, ticking
`Attaching… (Ns)` elapsed counter in the dialog. Live result on
`2417aac`: heartbeats every ~2s (`attempt 1, 2s…10s`, `ok=1`).

### 2.8 CORE BLOCKER (open): `lua_State` not found on 0.750
Even with a fast scan, no valid state is located. Evidence from live
read-only probes (PIDs 8484/11796/5252/9584/2864/13852):

- ScriptContext itself is found reliably (FakeDataModel children, idx ~68).
- No plaintext `lua_State*` in SC[0..0x10000]; no one-hop hit within 0x800.
- Heap "candidates" from tt-byte filters were false positives (0x28-byte
  array elements with sequential counters).
- Ownership census (whole-VA qword scans): top Shared candidate has
  ~2–4.7k ExtraSpace references (e.g. `0x1d9067177c0` on PID 13852);
  Shared objects are stride-0x40 pool objects with `scriptContext` at
  **+0x28** (verified in memory). ExtraSpace layout verified live:
  `shared@+0x18` ✓.
- Thread-family candidates found via ExtraSpace chain have:
  `tt@+8 == 9`, constant fields at `+0x20` and `+0x70`,
  **ExtraSpace pointer at +0x68** (not vendored `+0x10`),
  five heap-pointer fields in `+0x28..+0x58`. None of these is stored in
  SC[0..0x2000] under tested decrypt ops/keyings, and neither vendored
  (0.749) nor lfdyn-current layouts pass validation at any shift around
  them → they are likely a wrapper/pool struct embedding or preceding the
  real `lua_State`, or 0.750 layout differs from both references.

## 3. Research synthesis (how other executors do it)

Sources: MGEx, SkidBase (`FindLuaStateForInstance`), lfdyn/RobloxExecutor
(`KiGetLuaState`, `Scheduler::Helpers::ValidState`, `Dependencies/luau`
`lstate.h`), RbxStu (`GetGlobalState` signature, `PointerOffsetEncryption`),
cesium/99offsetz/Offsetmanager dumps.

- **Encrypted slot:** newer clients store the `lua_State*` in ScriptContext
  obfuscated as two 32-bit halves. Standard recovery: scan SC slots
  `0x0..0x1000`, decrypt with add/sub/xor/reverse-sub keyed by slot address
  (SkidBase/lfdyn `enc_test`), validate strictly.
- **Getter alternative:** `ScriptContext::getGlobalState` /
  `rbxGetLuaState(SC, &identity, &script)` returns main thread directly.
  RVA changes every version (0.749: `0x1EE7C00` — matches our old profile;
  other versions `0x41…`–`0x42…`). No public 0.750 dump exists yet.
  Studio AOB signature does **not** match the client `.text` (0 hits live).
- **Identity validation (lfdyn `ValidState`):** tt/status fields, stack
  range `stack ≤ base ≤ top ≤ stack_last` (≤64MB), CI range
  `base_ci ≤ ci ≤ end_ci` with `(ci-base_ci) % sizeof(CallInfo)==0`,
  `userdata→shared→scriptContext == SC`, `global→mainthread` first byte
  `== LUA_TTHREAD`.
- **Layout drift:** lfdyn current `lua_State` (their “DYN-UPDATED”):
  `ci@0x08, stack_last@0x10, global@0x18, top@0x20, base@0x28, stack@0x30,
  finalizers@0x38, stacksize@0x40, size_ci@0x44, openupval@0x48,
  gclist@0x50, nCcalls@0x58, namecall@0x60, gt@0x68, end_ci@0x70,
  base_ci@0x78, userdata@0x80`, `sizeof=136`; `global_State.mainthread@0x2E8`,
  `cb@0x638`, `ptrenckey@0x6B8`. Our vendored 0.749 layout:
  `userdata@0x10, ci@0x38, stack_last@0x40, global@0x48, stack@0x50,
  base@0x58, top@0x60, end_ci@0x68, base_ci@0x70, gt@0x78`, `sizeof=0x88`.
  Live 0.750 candidates match **neither** cleanly (userdata-like field at
  `+0x68`, tt-like byte at `+8`) — exact 0.750 mapping still to pin down.
- **Job→SC offset `0x1C0`** corroborated (lfdyn + our 0.749 profile);
  jobs vector `+0xC8/+0xD0`, entries may be 16-byte.

## 4. Fixes landed (commit map)

| Commit | Change |
|--------|--------|
| `6f7f23a` | Async attach/detach + cancellable session; payload warmup off service thread; optimistic detach |
| `152d17b` | Timer-queue publication race fix |
| `c989d54` | Reader prefix-match for `initializing: …`; warmup heartbeat; bulk snapshot + header prefilter scan |
| `3c8b84f` | Payload diagnostics log (`%TEMP%\exeki-payload.log`) — kept for verification, remove after attach works |
| `ab43f73` | Overlapped pipe I/O w/ bounded writes; remove redundant reconnect; async run/stop |
| `4e93927` | E0308 borrow fix for run/stop closures |
| `48d3524` | Region cache in `readable()`; in-scan progress; yields; dialog elapsed timer |
| `2417aac` | Encrypted-slot decrypt scan v1 (slot/base keying, shared-identity validation) + `job_script_context=448` in 0.750 profile |
| `022f7df` | Decrypt scan v2: generalized userdata/Shared offsets, alt header (`tt@+8`), wider span (0x2000), more keyings/ops, rejection diagnostic emit |

Build state: CI green on `022f7df` (run 48350486614), artifact
`exeki-windows-nsis` produced. C++ (CMake/MSVC), Rust (Tauri), frontend
(`tsc -b && vite build`) all pass in CI.

## 5. What remains (next steps, in order)

1. **Pin the true 0.750 `lua_State` layout + SC slot encryption on a live
   in-game process:**
   - Re-run generalized ownership-chain probe (`probe_v9.py` pattern):
     Shared (top by refcount, `scriptContext@+0x28`) → ExtraSpaces
     (`shared@+0x18`) → candidate threads at *any* userdata offset;
     validate with lfdyn `ValidState` criteria adapted per layout.
   - From a confirmed main thread, deduce slot encryption by comparing
     stored SC slot halves vs plaintext (solve key/op per half).
   - Or derive `GetGlobalState` RVA for 0.750 (client-specific pattern /
     vtable slot trial through the existing VEH-guarded getter in
     `seh_getter.cpp`, which already passes `(SC, &identity, &script)`).
2. **Update vendored headers** (`vendor/luau/VM/src/lstate.h` +
   `lobject.h` GC header + `lua.h` RobloxExtraSpace) to the confirmed
   0.750 layout, and the hard-coded offsets in `luau_host.cpp`
   (`looks_like_lua_state`, `configure_extra_space`,
   `state_belongs_to_sc`) to match. Vendored VM code accesses client
   `lua_State` fields directly — layout must match the client exactly or
   `schedule_pump` will corrupt memory.
3. **Wire discovery order:** profile slot probe → decrypt scan (confirmed
   op/keying) → guarded getter (if RVA derived) → legacy plain/one-hop
   scan as last resort.
4. **Verify live end-to-end:** attach → `ready` → `print("hello")` →
   user script, via GUI and/or direct injector+pipe test. Watch
   `%TEMP%\exeki-payload.log` for `emit status ok=1 … scheduling Lua pump`
   then `ready`.
5. **Cleanup after verification:** remove/quiet payload diagnostics
   logging (`3c8b84f`), remove the decrypt-rejection diagnostic emit,
   re-run CI, final smoke test.

## 6. Operational notes

- No local MSVC/CMake/Rust toolchain on this machine; GitHub Actions is the
  compile check (~10 min/run). Node is present; frontend also builds in CI.
- Live probing used read-only `ReadProcessMemory` Python scripts
  (numpy-accelerated whole-VA qword scans). Thread RIP sampling via
  `GetThreadContext` (full buffer; Rip at +248, Rsp at +152 on this build).
- Roblox closes/restarts frequently during testing (PIDs 8484 → 11796 →
  5252 → 9584 → 2864 → 13852 …); addresses are per-process — always
  re-derive SC/base per session. Current client stays
  `version-70bb79661b974de9` (0.750.0.7502041).
- Unverified 0.750 profile fields intentionally left `0` (never invent
  RVAs): `nilobject`, `dummynode`, `get_lua_state`, `luau_execute`,
  `lua_resume`, `load_context_run`, `luaD_rawrunprotected`,
  `require_bypass`, `to_resume`, `sc_lua_state`. Payload fallbacks cover
  sentinels locally; execution still needs a validated root state first.

## 7. Latest live-probe findings (2026-12-10, PID 13852 in-game + PID 10776 menu)

- **Thread termination during scan:** warmup threads vanish mid-attempt
  (no return log, thread absent from process, service thread unaffected).
  Consistent with external termination of threads executing mapped payload
  code continuously. Previous builds survived longer when blocked in
  syscalls. Mitigation direction: O(1) deterministic lookup (no brute scan).
- **Decrypted-slot probes (SC[0..0x2000], ops add/sub/xor × keyings
  slot/base/off/zero, per-half + full-width):** multiple header-passing
  candidates, **none** pass identity validation under vendored or lfdyn
  layouts. Slot encryption on 0.750 is not the simple slot-address scheme
  (or the true slot is beyond 0x2000 / inside a wrapper object).
- **Ownership-chain census:** Shared pool objects are stride-0x40 with
  `scriptContext` at **+0x28** (verified in memory); ExtraSpace
  `shared@+0x18` verified. Top-Shared ExtraSpace families reference
  thread-like objects with ExtraSpace pointer at **+0x68**, a constant
  field at `+0x20`, another constant at `+0x70`, and `tt`-like byte at
  `+8` — matching neither vendored 0.749 layout (`userdata@0x10,
  global@0x48, tt@+1`) nor lfdyn current layout (`userdata@0x80,
  global@0x18, tt@+0`, `mainthread@global+0x2E8`) at any shift tested.
  These may be wrapper/pool structs embedding the real state elsewhere.
- **Getter route:** `GetGlobalState` RVA for 0.749 is `0x1EE7C00`
  (matches our old profile). Studio AOB signature gives 0 hits in the
  client `.text`. No public 0.750 dump found (checked Offsetmanager,
  cesium, 99offsetz). Our VEH-guarded getter (`seh_getter.cpp`) already
  passes `(SC, &identity, &script)` correctly if an RVA is derived.
- **Next live session checklist:** (1) join a game (not menu);
  (2) re-run generalized chain probe collecting *all* `ud@+0x68`-family
  candidates and test lfdyn `ValidState` criteria at every shift;
  (3) find SC slot whose stored halves decrypt to the confirmed main
  thread (solve op/key from known plaintext pair);
  (4) update vendored `lstate.h`/`lobject.h` + `luau_host.cpp` offsets to
  the confirmed layout; (5) rebuild, attach, verify `ready` +
  `print("hello")` via GUI or direct injector+pipe test.
- Roblox was relaunched headlessly for probing (PID 10776, home screen)
  and left running; Exeki was not running at time of writing.

### Update — decrypt v2 live test + menu/wrapper probes (2026-12-10 later)

- Live attach on `022f7df` (PID 27888): heartbeats flow every ~2s,
  `decrypt candidate rejected at slot +4600` diagnostic fired (~5s in),
  then attempt-1 heartbeats to 57s, then thread silence/death again.
  Slot +4600 candidate verified live: `key=off` per-half `a+b` →
  `plain = stored + 4600`, `tt@+1 == 9`, but **no ownership chain** at any
  userdata/Shared offset → false positive (other VM/GC object). A later
  attach rejected at slot `+5216` similarly.
- Menu VM probe (headless relaunch, PID 21748, SC idx 71): VMValue
  full-width slot scan over SC[0..0x2000] → 3 header candidates, none with
  ownership chain. Menu core VM may not expose the game state slot the
  same way; **use an in-game session for derivation**.
- SC vtable dumped (RVA `0x742C370`, 48 slots; several `ret 0` stubs).
  Wrapper objects referenced from SC (containing SC within 0x200) scanned
  with slot/base/SC/off/vtable/module keys × all ops: **0 hits**.
- lfdyn `ValidState` (their current layout) criteria captured for the
  next session: `tt@+0`, `status@+3 ≤ 6`, `ci@0x08, stack_last@0x10,
  global@0x18, top@0x20, base@0x28, stack@0x30, gt@0x68, end_ci@0x70,
  base_ci@0x78, userdata@0x80`, `sizeof(CallInfo)=48`,
  `global.mainthread@+0x2E8` with byte0 `== LUA_TTHREAD`,
  `ExtraSpace.shared@+0x18`, `Shared.scriptContext@+0x28`.
  Our live candidates match this at no shift — 0.750 layout is still
  unconfirmed; treat lfdyn layout as a hypothesis to test, not truth.
- Roblox exited again during probing (user-closed / single-instance
  handoff). Next session must start from a stable **in-game** PID;
  re-derive SC/base per process (ASLR) before probing.
- **Payload lfdyn-layout acceptance added:** `looks_like_lfdyn` (tt@+0,
  status@+3 ≤ 6, stack/CI ranges with `sizeof(CallInfo)=48`,
  `global.mainthread@+0x2E8` byte0 check, generalized shared identity
  incl. `userdata@0x80`) wired into decrypt + plain scan acceptance, plus
  `tt@+0` alt-header. If lfdyn's layout matches 0.750, discovery now
  succeeds without external probing; vendored-header offset updates in
  `lstate.h`/`luau_host.cpp` are still required before `schedule_pump`
  can safely touch the state (next step once a state validates live).

## 8. Internet research + fix for the 145s hang (2026-12-11)

Recurring report on `037010a`: dialog reaches `Attaching… (145s)` with the
last payload line `initializing: found ScriptContext, locating Lua state
(attempt 2, 13s)...`, then silence. The `037010a` changes (brute-force
removal, sigscan cache) did not fix it. Deep research against public
0.750 sources found three compounding defects:

### 8.1 Public 0.750 offsets contradict both validators in the payload

- **Vexor validated dump** (`getvexor.fyi/offsets.hpp`, dumped 08/12/2026
  for exactly `version-70bb79661b974de9`, 498 offsets validated):
  `lua_State.global = 0x70`, `lua_State.ci = 0x78`,
  `global_State.mainthread = 0x3E8`, `GCObject.tt = 0x1`,
  `TaskScheduler.Pointer = 0x9AAE938`, `FakeDataModel.Pointer = 0x9B1EF88`
  (matches profile). Also `LuaVM.lua_gc = 0x24D69F0`.
- **rbxoffsets verified dump** (1714 offsets, same version): no
  `lua_State`/`GetGlobalState` entries at all (external-only dump);
  `FakeDataModel.Pointer = 0x9B1EF88`, `RealDataModel = 0x1F8` agree.
- **lfdyn/RobloxExecutor** (working executor, current source):
  `KiGetLuaState(SC)` is a *pure read-only* slot decrypt — scan
  `SC+0x0..0x1000`, four per-half ops keyed by slot address only
  (`b-a`, `a+b`, `a^b`, `a-b`), validated by `Helpers::ValidState`
  (`tt`, `status<=6`, stack/CI ranges incl. `sizeof(CallInfo)==48`,
  `userdata->shared->scriptContext == SC`,
  `global->mainthread` byte0 `== LUA_TTHREAD`). No getter RVA, no
  brute force.
- **SkidBase** `Offsets.h` (`GetGlobalState` RVA exists per-version but
  is version-specific; not transplantable to 0.750).

Conclusion: the true 0.750 `lua_State` (`global@0x70`, `ci@0x78`) matches
**neither** the vendored 0.749 header (`global@0x48`, `ci@0x38`,
`mainthread@0x70`) **nor** the lfdyn header (`global@0x18`, `ci@0x08`,
`mainthread@0x2E8`). Every live candidate was therefore rejected by
construction. Live probes additionally found the ExtraSpace pointer at
**+0x68** — an offset the C++ `state_belongs_to_sc` list
(`0x10/0x80/0x78/0x48/0x28`) did not even try. The constant field at
+0x70 in probe candidates is exactly a shared `global` pointer.

### 8.2 Why `037010a` still hung for 145s

1. **No internal deadline.** `warmup_loop` checked its 60s deadline only
   *between* attempts. `find_lua_state` had no deadline: one slow
   attempt (decrypt matrix = 1024 slots × 24 candidates, each with
   scattered-pointer `VirtualQuery`s through Hyperion) or one wedged
   getter call ran unbounded while the frontend timer counted to 145s.
2. **Unsafe getter guard.** `seh_getter.cpp` used a VEH that rewrote
   RIP/RSP to the faulting frame's return slot. That does not restore
   callee-saved registers a faulting getter already clobbered, so the
   caller resumed with a violated ABI — usually a hang, not a reject.
   Signature candidates were also called *before* the read-only scan.
3. **Validation order/cost.** `state_belongs_to_sc` (up to ~35 reads)
   ran before the cheap structural checks, per candidate.

### 8.3 Fix applied (working tree, pending CI + live test)

- **Internal deadline everywhere:** `g_warmup_deadline` +
  `scan_aborted()` checked in plain/decrypt/xor-low scans, the `.text`
  signature scan, and getter-candidate loops. Warmup now always ends
  by ~60s with a clean `error:` line.
- **Snapshot validation:** one guarded 0x90-byte read per candidate;
  all field checks run on the buffer. Range/alignment/image-range
  prefilter (`plausible_state_ptr`) rejects garbage plaintexts with
  zero syscalls.
- **Slot-only decrypt (lfdyn scheme):** 4 ops/slot over `SC[0..0x1000]`
  instead of the 24-candidate matrix (~6× fewer Hyperion-visible reads).
- **Generic 0.750 layout acceptance:** `global@0x70` + `ci@0x78`
  (Vexor) + mainthread self-backlink searched in `global[0..0x600]`
  (0x3E8 expected) + generalized ownership chain (any userdata offset,
  priority 0x68 first; `shared@+0x18`, `scriptContext@+0x28` verified
  live) + ordered stack quadruple + CallInfo bracket (`%48`).
  Found offsets are recorded in a diagnostic string.
- **Discovery order:** profile slot → plain/decrypt/xor-low (read-only)
  → signature getter → profile getter. Client code is no longer called
  when the read-only path succeeds. Signature scan now also reads one
  pattern-length past each 64KB chunk (cross-boundary hits were missed).
- **Real SEH getter guard:** `seh_getter.cpp` rewritten with
  `__try/__except(EXCEPTION_EXECUTE_HANDLER)`; TU compiled `/EHs-c-`
  per-source in CMake (same pattern as `bootstrap.cpp`).
- **Pump-safety gate (fail-closed):** if the found state matches a
  non-vendored layout, warmup emits
  `error: located the Lua state (0.750 layout: global@0x70 ci@0x78
  mainthread@global+0x… userdata@0x… shared.ScriptContext@0x…
  stack@0x… base@0x… top@0x… stack_last@0x… base_ci@0x… end_ci@0x…),
  but the vendored VM headers describe the 0.749 layout…` **instead of**
  scheduling the pump on a mismatched layout (which would corrupt the
  client). That line is the exact header-port input for step P1 in
  `NEXT_ACTIONS.md`; paste it back after the live test.

### 8.4 Expected behavior on next live test (in-game attach, once)

- Decrypt/plain hit + vendored layout → `scheduling Lua pump…` → `ready`
  in seconds.
- Decrypt/plain hit + 0.750 layout → the `error: located the Lua state
  (0.750 layout: …)` line above within seconds (no hang). Report that
  exact line; headers get ported from it next.
- No hit anywhere → attempts cycle visibly and a clean
  `error: could not locate…` at 60s. The 145s freeze cannot recur:
  every loop now checks the deadline, and no client getter is called
  before the read-only scan has had its chance.

### 8.8 Header port to the 0.750 E-layout (PID 23260 census)

Census-derived field map (E = lua_State base, pool stride 0x90):
header bytes `[memcat=9, tt=9, marked, status=0]` (vendored CommonHeader
interpretation holds), `namecall@+0x08` (TString target verified),
`gclist@+0x10`, `global@+0x18`, `base@+0x20`, `stack_last@+0x28`,
`base_ci@+0x30`, `top@+0x38`, `stack@+0x40` (span 0x280 = 40 slots),
`end_ci@+0x48`, `ci@+0x50`, `finalizers@+0x58`, `userdata@+0x60`,
`gt@+0x68`, `openupval@+0x70`, packed nCcalls block @+0x78,
`stacksize/size_ci@+0x80`, reserved @+0x88.
`vendor/luau/VM/src/lstate.h` ported: lua_State reordered to the above
(`sizeof` 0x90); global_State permuted with `frealloc@+0x40` (sole
early IMAGE pointer), `ud@+0x48`, custom `strt@+0x50`
(`hash@+0, size@+8=262144, nuse@+0x18=125264` — hash-array candidate
verified TString-shaped), `registry@+0x620`, `cb@+0x660` (IMAGE
cluster). GC page-list fields keep vendored relative order shifted;
the huge GCthreshold at +0x00 should keep GC steps out of the pump
window. `mainthread` offset in global is unverified (no plaintext
thread pointer found in the first 128 KB; likely encrypted) — placed
at +0x78 by structure, and `vendored_layout_ok` no longer requires
mainthread equality.
Payload: validator updated to E-offsets (holder threads now classify
pump-compatible), `cb.userthread` gate removed in
`configure_extra_space` (unverifiable offset; our threads never pass
through the client callback), reserved slots +0x80..+0x90 zeroed on
threads we create. **Risk:** global_State fields beyond
frealloc/strt/registry/cb/mainthread are shifted guesses; a wrong
one will fault inside the pump — now capturable via
`%TEMP%\exeki-fault.log` only if it happens during CRT entry, and via
payload-log silence + process exit otherwise. Iterate from the
attach test result.

### 8.9 First pump attempt on the ported headers crashed at schedule_pump

Install of `84d01bd`: discovery reached `scheduling Lua pump...` in two
consecutive sessions (PIDs incl. 6032) and the process died inside
`schedule_pump` both times (no `ready`, no error emit, no fault log —
the bootstrap VEH only covers CRT entry). Added pump instrumentation:
step emits (`newthread/anchor/configure/sandbox/load` ok) recorded in
the payload log, plus a VEH around `schedule_pump` appending
`pump-fault stage=… code=… rip=… rsp=…` to `%TEMP%\exeki-fault.log`.
Next attach attempt pinpoints the crashing sub-step and fault RIP;
fix that field/offset and iterate.

### 8.10 Pump fault at anchor -> LuaTable port

Instrumented attach (two sessions): `newthread ok`, then AV at
`stage=anchor`, RIP RVA `0x1CCC4` both times — `lua_ref` into the
registry. Registry offset itself was right (`global+0x620` table holds
a thread TValue in its array); the fault was the **LuaTable
permutation**: vendored `array@+0x20/node@+0x18` vs 0.750
`node@+0x10/array@+0x18`, and header bytes
`nodemask8@+3 (63/127/7 = capacity-1), lsizenode@+4 (6 -> 64 registry
nodes, first empty slot 52), safeenv@+5, readonly@+6 (metatables
nonzero, registry zero), tmcache@+7 (metatables nonzero, registry
zero)`. LuaNode layout unchanged (val@0/key@16, stride 0x20, registry
C-function lightuserdata keys confirm). `lobject.h` LuaTable ported
(size 0x30, asserts updated). Pump VEH is now permanent
(`stage=runtime` after ready) so client-thread execution faults from
our chunk (e.g. a permuted Proto) are also captured to
`exeki-fault.log`.

### 8.15 Task lookup failure -> tmname/gclist-metatable offsets (PID 24096)

Attach with main-thread root reached `pump step load ok` then clean
error `task library is not available` (no crash; game survived).
Main gt verified by probe: `task` at node 14 = `hash & 127` with
lsizenode=7 (lookup math correct), TString hash encoding VMValue3
correct (decodes match `luaS_hash` exactly for `task`/`game`).
Root causes found by census: (1) `tmname` actually at `global+0x338`
(`__index` TString field; `__namecall` at +0x350) and `ttname` at
`global+0x3E0` (`number`/`string`/`table`/`function` at +0x3F8/+0x408/
+0x410/+0x418) — the port had `mt[]` there, so `luaT_gettm` read a
garbage `__index` key and the sandbox proxy chain missed. (2) LuaTable
`gclist@+0x20 / metatable@+0x28` (gt's +0x20 holds the mainthread GC
link, not a table) — vendored metatable reads hit the gclist slot.
Both fixed (tmname/ttname relocated, mt[] placed after ttname as an
unverified placeholder; LuaTable gclist/metatable swapped). Also
recorded: re-injection into an already-injected process AVs during
bootstrap (stage=Pending) — injector now pre-flights the
`exeki-<pid>` pipe and fails cleanly (see `main.cpp`).

### 8.16 Deterministic pipe name + guard probe (PID 25584 multi-inject)

Three attach attempts landed in one process (25584): the first died in
discovery (thread terminated), the second (main-resolved build) reached
`load ok` then the clean `task` error, the third bootstrap'd a second
payload copy and stalled. Root enabler: pipe names were per-attach
random (`exeki-<pid>-<timestamp>`), so the injector guard probed a
name that never exists yet. Host now uses deterministic
`exeki-<pid>`; injector probes both the passed name and the
deterministic name. Note the tmname fix (6b2a6ab) was still untested at
that point — the sessions above ran pre-fix builds (guard absence
proves it). Fresh-process attach on the fixed build is the decisive
test.

### 8.11 Load-stage fault -> Proto port (PID 13548 census)

Next fault: `stage=load`, RIP RVA `0x1E737` (anchor/configure/sandbox
all ok). Heap census via stack closures (Closure layout unchanged:
env@+0x10, Proto*@+0x18) identified live Protos (pool stride 0xF0) and
VMValue decode matrix per field: `source@+0x08` VMValue2 -> TString
(data `=CorePackages...`), `lineinfo@+0x10` VMValue1 (line-delta
bytes), `debugninsn@+0x30` VMValue4 (null = -addr), `debugname@+0x48`
VMValue4 -> TString, `k@+0x60` plain TValue array (verified double
1000.0 + tt=3 slot), `code@+0x68` plain (permuted bytecode),
`abslineinfo@+0x70` VMValue1 (increasing line ints), `codeentry@+0x80`
== code, `optimized@+0x88` plain Proto*. TString layout itself is
vendored-identical (next@+0x08, hash@+0x10, len@+0x14 verified
83/84/82, data@+0x18 inline). `lobject.h` Proto reordered accordingly
(int block: sizelineinfo@+0x98 ... linedefined@+0xB0, sizelocvars
@+0xB4, sizeupvalues@+0xB8) and `Encryptions.hpp` macros updated
(SOURCE->VM2, LINEINFO->VM1, ABSLINEINFO->VM1, LOCVARS->VM2,
DEBUGNAME->VM4, DEBUGINSN->VM4). Remaining guesses: header byte
order (+3..+7), `p@+0x38`, `typeinfo@+0x78` VMValue2, `upvalues@+0x58`
plain, `gclist@+0x50`. Next attach fault (if any) will land in
`stage=load` again or `stage=runtime` (client execution) — both now
captured with RIP.

### 8.13 Load fault at debuginfo -> fresh-page allocator bypass

Instrumented attach: `... load-parray ✓ load-lineinfo ✓` then fault
at `stage=load-debuginfo` (RIP RVA `0x28171`). Locvars/upvalues
allocations go through `newblock` freepages lists at guessed global
offsets. Bypass: `newblock`/`newgcoblock` in `lmem.cpp` now ignore
the client page freelists (`page = nullptr` → always `newclasspage`
via frealloc). Our pages are self-consistent; frees still link into
the ignored lists within our own allocations. Pages leak for the
session (acceptable for attach/testing; refine once the true
freepages/freegcopages offsets are pinned from a global dump).

### 8.14 Load succeeds; task lookup needs the main thread (PID 28276/20868)

Attach on the fresh-page allocator build: all pump steps through
`load-mainclosure` and `pump step load ok` passed, then clean error
`Roblox's task library is not available on this thread` from
`schedule_closure` — no crash. Holder threads are coroutines whose gt
is a tiny env table (lsizenode=2, no `task` key in a 32768-node scan).
Main thread identified via registry array slot 0 (tt=9, ExtraSpace
chain to SC, stack/base/top/last ordering confirms the ported
`lua_State` offsets). Main gt (`lsizenode=7, nodemask=127`) holds
`task` at node 14 = `luaS_hash("task") & 127` exactly, and `game` at
node 93 = `hash & 127` — lookup semantics with ported
`nodemask8@+3/lsizenode@+4` are correct. Payload holder walk now
resolves registry[mainthread] from any holder thread and roots the
pump there. Also: injector re-injection guard (pipe-exists pre-flight
in `main.cpp`) — a third attach into an already-injected process
(PID 28276) AV'd during bootstrap at stage=Pending; the injector now
fails cleanly instead of mapping a second payload copy.

### 8.12 Load-stage fault persists (RVA 0x28B39) -> in-loader hooks

After the Proto port, attach still crashed at `stage=load` (new RIP
`0x1E0028B39`; setglobals+compile passed). Artifact download is
auth-gated (401), so RIP->function via the binary isn't available;
instead `lvmload.cpp` now calls `exeki_pump_stage()` (implemented in
`luau_host.cpp`) at every `loadsafe` section boundary
(source/strings/remap/protos/proto-header/code/constants/udata/
parray/lineinfo/debuginfo/mainclosure). The next crash names the
exact loader section in both logs.

### 8.5 Live test of 043be04 (PID 8380) — thread terminated at ~13s again

New-build session in `exeki-payload.log`: SC found at 2s, plain candidate
at slot +1896 (= **SC+0x768**) rejected, heartbeats to attempt 1 / 13s,
then silence. Post-mortem (read-only, PID still alive at the time):

- Warmup tid gone from the process thread list; service thread alive;
  no final emit → external termination, not a clean deadline exit.
  Deadline enforcement cannot save a killed thread.
- SC+0x768 object dumped live: **stride-0x80 wrapper/array pool**
  (`tt@+8`, `global@0x70 = 0x20000075`, no backlink/ownership) — not a
  `lua_State`. Rejection was correct.
- Full decrypt matrix over SC[0..0x2000] with generalized validation:
  **0 hits**. Accessor-holder decrypts: only a page-aligned pool-page
  false positive (`0x24f00000000`, `global@0x70 = 0`).

**Survival patch:** signature-scan/getter path removed from warmup
(code kept, call dropped — re-enable only from a hijacked legit thread);
decrypt/plain/xor-low loops paced with `Sleep(1)` so the worker stays
mostly blocked. Discovery is now read-only-only on the warmup thread.

**Ownership census (partial, PID 9412 menu instance; PID churned
8380 → 9412 → exited before completion):** top Shared by refcount
`0x1f691747580` with **820 ExtraSpace references**; but **zero** heap
qwords point at the derived ExtraSpace bases (`occ-0x18`), so either
the Shared-field offset in ExtraSpace differs on 0.750 or threads store
the ExtraSpace pointer shifted/encrypted. Rerun in-game with the
combined-shift pass (`occ-Y`, Y in [-0x40..0x80]) once Roblox is
relaunched in a game; that pins both the ExtraSpace layout and, via
the thread candidates, the true `lua_State` permutation.

### 8.6 Census completed in-game (PID 9656) + validator corrections

Full census on PID 9656 (in-game; 26715 SC refs, 2454 MB heap scanned):

- Top Shared `0x20b23ae7240`, **2629 refs**; Shared-field occurrences
  are pool-strided: occ diffs are multiples of **0xC0** → ExtraSpace
  pool stride in 0.750 is **192 bytes** (payload `kExtraSpaceSize`
  updated 0xB0 → 0xC0).
- ExtraSpace context dumps: `shared@+0x18` ✓ (dominant stored-pointer
  shift Y=24=0x18 in-game; the earlier zero-hit pass was menu-only),
  constant fields at `occ-0x10` (== Shared+0x18), `occ+8`, `occ+40`,
  `occ+96=3`. `shared.scriptContext@+0x28` ✓.
- Thread candidates storing the ExtraSpace base: dominant
  `(Y=0x18, uoff=0x60)` 1204 + `(Y=0x18, uoff=0x68)` 597 — the same
  objects at two base shifts 8 bytes apart. Group analysis
  (uoff=0x60 base): heap fields +0x20..+0x50 per-thread, +0x58 const 0,
  stored ExtraSpace at +0x60, **+0x68 few-unique pointers (8 values —
  global-like)**, +0x70 const 0, +0x78 packed small ints. Shifted by
  −8 this matches the §2.8 family exactly (`ExtraSpace@+0x68`,
  `tt@+8`, heap ptrs +0x28..+0x58, global-like field at +0x70), and
  `global@0x70` agrees with the Vexor dump. True base is therefore
  most likely the −8 shift (standard `next`-header `tt@+8`).
- **`ci@0x78` is not a pointer** in true candidates (const 0 / packed
  ints), contradicting the Vexor label — payload `layout_0750_ok` no
  longer anchors the CallInfo bracket (or the plausibility gate) on
  +0x78; it accepts any bracket triple among snapshot qwords.
- Focused inline-dump pass did not complete: PID 9656 churned/exited
  mid-work (process restarts every few minutes). `tools/census_ownership.py`
  (auto-top-Shared + inline dumps) is ready for the next stable
  in-game session to confirm the −8 shift via the mainthread backlink
  (`global@0x70 -> mainthread@+0x3E8 == candidate` expected).

## 8.7 Census completed (PID 23260): holder walk + CrtInit fault logging

Full census on PID 23260 (in-game): top Shared `0x24906ae7e40` (2233
refs). Thread dumps (286 header-passing candidates, pool stride 0x90)
confirm the E-family shape: header qword `0x90000000xxxx0909`
(`tt@+0/+9`, status@+3 == 0), const-per-VM fields at +0x08/+0x18/+0x68
(E-coords), ExtraSpace stored at **+0x60**, packed small ints at +0x78.
No const field backlinks to either holder thread within 0x10000 bytes
(both are likely coroutines; main thread not among holder refs yet),
and no field decodes to an equal pointer under VMValue xor/sub/add
except the plain consts. Known-plaintext slot solve against the two
holder thread addresses over `SC[0..0x2000]` (all ops/keyings):
**0 hits** — threads are not stored in SC slots in any tested scheme.

**Breakthrough path:** `SC+0x768`/`+0x770` holder (0x80-stride
elements) stores thread pointers **plaintext at element +0x00/+0x40**.
Payload discovery now walks the holder first (`holder_thread_ok`:
`ExtraSpace@+0x60 -> +0x18 Shared -> +0x28 == SC`), then plain/decrypt.
`layout_0750_ok` global backlink now tries fields {0x70, 0x68, 0x18,
0x08}. Holder-thread hits still trip the pump-safety gate with the
layout diagnostic (vendored headers predate 0.750) — by design.

**Bootstrap CrtInit crash (PID 1908, first attach on the new build):**
target exited `0xC0000005` during CRT entry (`status=9` at the time =
entry call in progress), no payload-log lines (died before
`ExekiStart`), no WER event (Hyperion suppresses). The VEH fault
recorder wrote into the args block, which dies with the process — the
injector read back zeros. Fixes: recorder now also appends
`%TEMP%\exeki-fault.log` (pid/tid/code/rip/rva/rsp/status, kernel32
IO under nested `__try`); status sequencing corrected (`CrtDone` only
after the entry call succeeds, so a crash reports `CrtEntryCall`);
mapper polls fault fields during the bootstrap wait and caches them
before exit. Next repro attach on PID churn will capture the exact
fault RVA in `exeki-fault.log` (or the injector message).

### 8.8 Live in-game attach AV at stub stage (PID 1756, version-70bb79661b974de9)

Injector reported `exit code: 4`, `stage=Running(stub entered, bootstrap
not yet reported)`, `status=4294967294` (`0xFFFFFFFE` = Running),
`exit_code=3221225477` (`0xC0000005`), all fault fields zero, and no new
`exeki-fault.log` line: the hijack stub executed but `ExekiBootstrap`
never wrote its first status (20/7), and the VEH (installed only at
CRT-entry stage) never ran. Per the stage-20 split (`9520b4b`) the fault
is on the stub's `call bootstrap` itself. Contributing defects found:

- Section `VirtualProtectEx` results in `inject()` were unchecked: a
  failed/reverted `.text` RX protect in a live Hyperion client left the
  bootstrap page non-executable, and the hijack resumed anyway.
- `select_threads` ranked any thread with RIP inside
  `RobloxPlayerBeta.exe` first, which includes Hyperion's own `.byfron`
  watchdog threads (hot in a live session, parked at menu).
- The bootstrap poll overwrote the last-read status with `Pending` on
  `ReadProcessMemory` failure during teardown, and polled at 10 ms —
  fast stage transitions (TLS/CRT in a few ms) could be missed entirely.

Fixes: section protects checked + verified via `VirtualQueryEx`, plus a
pre-resume pre-flight in the hijack path (bootstrap + stub pages must
still be executable and bootstrap bytes must still match the mapped
image, else the victim is restored untouched and injection aborts
cleanly instead of crashing the client); thread tiers now exclude
`.byfron` RIP/start threads and deprioritize ntdll-parked threads;
new stub sentinel `StubCallingBootstrap=21` written immediately before
the call; poll keeps last-good status, caches `fault_stage`, polls at
2 ms; fault VEH installs at bootstrap entry (RAII removal) instead of
at CRT entry, and records the live status as `fault_stage`.

### 8.9 Log analysis (payload + fault logs through PID 17616, 2026-12-13)

`%TEMP%\exeki-payload.log` (1083 lines, 56 `ExekiStart` sessions,
mtime 16:22) and `%TEMP%\exeki-fault.log` (13 pump-fault lines, zero
bootstrap `pid=` lines) checked against source:

- **Injection path now works end-to-end**: latest session PID 17616 ran
  `ExekiStart` → pipe created → service timer → `HostInitialize ok` →
  warmup, with no crash (contrast PID 1756 §8.8). Across the log 51/56
  sessions reach `HostInitialize -> ok`; the 5 fragments stall right
  after `service_loop entered` (blocked in pipe connect — repeated
  `ExekiStart` into the same PID 25584 without restarting Roblox; the
  prior payload still owns the pipe).
- **Zero sessions ever reached `ready`** (`ready` count = 0). Of 15
  warmup endings: 13× `error: Roblox's task library is not available on
  this thread.`, 2× the fail-closed layout gate (§8.7 holder sessions).
  The 13× pattern is deterministic: `main thread resolved via
  registry` → pump steps newthread/anchor/configure/sandbox/compile
  ok → `luau_load` ok (`load ok`) → `schedule_closure(T,"spawn")` fails
  at `lua_getglobal(T,"task")` (`luau_host.cpp:354`) ~90 ms later.
  Vendored-created keys work (`__exeki_*` globals, compile/load), the
  client-created `task` key misses — prime suspect is TString
  interning identity vs the client VM (vendored `strt` at
  `global_State+0x50`, census-verified `task@node14` in main gt by raw
  scan on PID 20868, which bypasses interning); the Dec-11
  tmname/ttname fix (`6b2a6ab`) did not close it (still failing
  2026-12-13). Secondary suspects: sandbox-proxy `__index` chain over
  the ported LuaTable layout, or registry mainthread gt ≠ game VM gt.
  Discriminator for next live run: log `task` lookup on root L
  pre-sandbox, on T pre-sandbox, post-sandbox, and by raw gt node scan.
  Likely fix shape: raw-find the existing `task` TString/table in root
  gt and copy the table into T's gt under the vendored-interned key
  (fixes both `schedule_closure` and the pump chunk's own
  `task.spawn`/`task.wait` GETGLOBALs).
- **Spawn faults in fault log are mostly misattributed**: 6×
  `stage=spawn code=0xE06D7363` (C++ exception at kernelbase
  `0x7FF9C2E1569A`) + latest on tid 7648 (PID 17616's hijacked
  `ExekiStart` thread, not warmup tid 7668). Cause: pump VEH is
  permanent and `g_pump_fault_active`/`g_pump_stage="spawn"` are never
  disarmed on the `schedule_pump`-failure path
  (`luau_host.cpp:1767-1769`), so the next unrelated in-game C++
  exception gets logged as a pump spawn fault. Fix: disarm on failure
  returns. Older real pump faults: anchor AV ×2 @ payload RVA
  `0x1CCC4`, load AV @ `0x1E737`/`0x28B39`, load-debuginfo @ `0x28171`,
  spawn AV inside Roblox image @ `0x7FF7061392A0` — none recur in the
  latest session (load now passes).
- **Silent death during scan**: PID 12396 stopped at `attempt 5, 9s`
  with no error/fault line — the client died during `find_lua_state`
  before the pump VEH installs (`luau_host.cpp:1758`), so scan-phase
  faults are invisible. Install the pump VEH at warmup entry.

### 8.10 Task-library copy fix + pump VEH disarm (post-§8.9)

Implemented the §8.9 fixes in `payload/luau_host.cpp`:

- **`ensure_task_global(root, T, probe)`**: fast-path `lua_getglobal`
  on T; fallback raw-scans root gt hash nodes comparing TString
  content (`raw_find_gt_string`, bypassing vendored-vs-client interning
  identity) and copies the `task` table into T's gt under the
  vendored-interned key via `lua_setglobal`. Wired into
  `schedule_closure` (both pump `spawn` and run `defer` paths) and
  pre-applied in `schedule_pump` with a discriminator emit:
  `task probe root_direct=<table|missing> ensure=<direct|copied|raw-missing|raw-not-table|copy-failed|no-root-gt|stack-full>`.
  `root_direct=table` + `ensure=copied` proves interning/proxy miss;
  `raw-missing` proves the registry mainthread gt is not the game VM
  gt — the next live attach's payload log settles which. The error
  string now carries `(probe=…)` on failure.
- **Pump VEH hygiene**: installed once at warmup entry
  (`stage=scan`, so scan-phase faults are recorded), and
  `disarm_pump_faults()` runs on every failure exit (layout gate,
  schedule failure, deadline, shutdown) — success keeps
  `stage=runtime` armed. Spawn-stage misattribution from §8.9 is gone.

### Update — active task probe falsifies the copy-fix theory (2026-12-13)

The active `%TEMP%\exeki-payload.log` now contains three fresh sessions
(PIDs 19024, 8024, 11656). Each reaches `main thread resolved via registry`,
all pump/load milestones, then reports
`Roblox's task.spawn is not available on this thread.` Each also emits
`task probe root_direct=missing ensure=copied`. This establishes that
`lua_getglobal(L, "task")` misses even on the purported root/main thread,
while the raw scan of `root->gt` finds a table and the previous helper's
write/readback reports success. It does **not** prove a client interning
mismatch: the target thread's effective global table and the raw node/key
ABI were not independently verified by that probe.

Source trace: `schedule_pump` creates T, calls `luaL_sandboxthread(T)`,
then compiles and loads a chunk whose global access is `task.spawn`.
`luaL_sandboxthread` creates a proxy gt with the root gt as `__index`.
`lua_getglobal` resolves through the thread's gt, and the vendored VM's
`luaH_getstr` uses vendored `TString::hash` plus pointer identity.
The prior helper's write/readback used that same VM API, so its `copied`
result was not independent confirmation.

Change made: helper keeps the raw root table scan read-only, reports the
distinct sandbox gt, and attempts to bind the already-found task TValue in
the pump proxy through `lua_setglobal`, leaving the root gt untouched. It
then retries the proxy lookup. This is a narrowly scoped test of the
documented proxy design, not a confirmed root-cause fix; `lua_setglobal`
still uses the vendored VM's table/hash path and a live result is required.
The probe reports root API lookup, root raw key/value type, pump lookup,
and setter/readback outcome separately.

The crash James reports is not established by these three log sessions:
each warmup returns after the scheduling error, and no matching new fault
line appears in the inspected fault-log tail. The exact crash PID and
corresponding fault record remain unknown. Do not treat the older
`pump-fault` records as matching evidence.

Verification at this edit: source trace and current logs inspected; no
local MSVC, CMake, or Cargo toolchain is available, so the code change has
not been built or live-tested. Next evidence required: a fresh attach's
`task probe root_direct=… root_raw=… thread_direct=… ensure=…` line, then
check whether it reaches `pump step load ok`/`ready` or emits a new error.
If Roblox exits, capture its exact PID and matching new fault-log entry.

### 8.17 Task shadow binding: spawn-member lookup fix (PIDs 19248/21628/2184)

Evidence classification (logs in `%TEMP%\exeki-payload.log` +
`docs` above, source inspected):

- **CONFIRMED**: PID 19248 (pre-`c66ba11` build): `root_direct=missing
  root_raw=table thread_direct=missing ensure=distinct-gt` →
  `task library is not available (probe=distinct-gt)`.
- **CONFIRMED**: PIDs 21628/2184 (`c66ba11` build): `root_direct=missing
  root_raw=table thread_direct=table ensure=copied`, pump load ok, then
  `Roblox's task.spawn is not available on this thread.` Resolving
  `task` as a table is not sufficient; the `spawn` member lookup on the
  client task table fails. Same signature in 19024/8024/11656.
- **CONFIRMED** (vendored source): `luaH_getstr` (`ltable.cpp`) requires
  the hash bucket from the decoded TString hash, pointer identity with
  the vendored-interned key, and a correctly decoded `gnext` chain.
  `lua_getfield` goes through `luaV_gettable` → `luaH_getstr` with a
  vendored-interned key. Root API lookup misses while the raw content
  scan finds `task`, so at least one of bucket/identity/chain diverges
  for client-created tables/keys. Which one is **UNVERIFIED** (the
  probe below now distinguishes absent field / raw tag / raw address
  vs API readback on the next live run).
- **CONFIRMED latent bug** in the old raw scan: it compared the raw
  BYTE at `node+28` to `LUA_TSTRING`. `TKey` packs `tt:4` (low bits)
  and `next:28` in that word (`lobject.h`), so byte equality also
  required `(next & 0xF) == 0` and could skip a present key. The new
  scan masks `& 0xF` (cf. the `0x1C` comment in `validate_profile`).
- **CONFIRMED**: fault log has no new entries matching PIDs
  19248/21628/2184/13568; the reported client crash remains
  unexplained and must be correlated by PID + a NEW fault record.
- PID 13568 stalled at `locating ScriptContext/Lua state...` with no
  attempt/elapsed line: `find_script_context` loops had no
  `scan_aborted()` checks and no progress path, so a slow scan there
  could run past the 60s deadline silently. External thread
  termination (seen before, §8.5) remains possible and leaves no log.

Fix (this commit, `payload/luau_host.cpp`):

- `bind_task_shadow`: raw-scan the root gt for `task` (content only),
  collect ALL live string-keyed members of the client task table
  read-only, copy each TValue verbatim into a vendored-created shadow
  table, and bind the shadow as `task` in the thread's sandbox proxy
  gt. Root gt and the client task table are never written. This
  extends the confirmed `copied` mechanism one level deeper and also
  covers bytecode `GETIMPORT task.<member>` in pump/run chunks
  (executed by the client VM; vendored `luau_execute` forwards to
  `Roblox::Luau_Execute`), since shadow member keys and chunk
  constants are interned through the same vendored path.
- `schedule_closure` restructured into phases: API lookup → shadow
  binding + API lookup → raw member TValue pushed directly. Failure
  errors carry the probe (`shadow/raw=…`, tag) instead of a bare
  "not available".
- Diagnostics (plan item 1/2): pre-load probe now emits
  `client_task=… spawn_raw=function|missing|non-function
  spawn_tag=N spawn_addr=… entries=N spawn_api=… build=<__DATE__ __TIME__>`;
  a post-load probe emits task/spawn API state after `luau_load`.
- Discovery (plan item 6): `scan_aborted()` checks inside
  `find_script_context` job/children loops; throttled attempt-start
  marker per warmup attempt; deadline and shutdown-exit lines now
  carry attempt + elapsed seconds.
- Isolated harness (plan item 4): new `tests/sandbox_proxy_test.cpp`
  (`exeki-sandbox-test`, ctest `exeki-sandbox-proxy`) exercising, in
  the standalone vendored VM: sandbox proxy inheritance,
  duplicate-TString pointer-identity miss, and the shadow
  collect/copy/bind/call pattern. It does not substitute for the
  live client.

Verification status at this commit: source + logs inspected; no
local MSVC/CMake (`Get-Command cmake/cl/cargo/gh` empty), so no
local build was run — CI (`.github/workflows/windows.yml`) is the
compile check for this commit. Live verification still required:
fresh-process attach on the CI artifact for this commit, requiring
probe `spawn_raw=function ensure=shadow spawn_api=function`,
post-load `spawn=function`, `ready`, a harmless test script, a
second run, and clean detach, with any client exit correlated to
its PID and a new fault-log entry. Until then: **FIXED BUT NOT
FULLY VERIFIED** (spawn-field resolution is the probable immediate
failure; exact sub-mechanism and the client crash remain open).

CI outcome for §8.17: run 49100173710 (3bcb9fa) failed only at the
harness link (`exeki_pump_stage` LNK2019); stub commit bb1b91c →
run 49100659972 **success** (executor build + ctest, artifact
`exeki-windows-nsis` id 16671345604). Harness + payload compiled in
CI; no local build.

### 8.18 Live run on bb1b91c: shadow works, spawn call crashes client (PIDs 19172/8596/21200/8208)

Fresh-process attaches on the bb1b91c artifact:

- **PID 19172 CONFIRMED service-thread death:** payload log stops at
  `service_loop entered` (19:16:18); tid 22280 absent from the live
  process thread list minutes later while Roblox stayed alive;
  host had already opened the client pipe (frontend showed the
  "payload mapped" text) so the attach hung indefinitely. No pump
  code ran. Same external-termination pattern as §8.5.
- **PID 8596 UNVERIFIED stall:** pipe connected, warmup entered
  `locating...`, then 60s of silence (next session starts +60.25s)
  with no attempt/deadline line and no fault entry for the warmup
  tid (6880). Thread terminated mid-scan vs stuck in an unchecked
  loop remains open; fault-log `stage=scan` entries in this window
  carry other tids (8580 `0x406D1388`, 15268 AV rip=0) and are not
  attributable to 8596's warmup from available evidence.
- **PIDs 21200/8208 CONFIRMED (shadow) + CONFIRMED (crash):** probe
  `root_direct=missing root_raw=table client_task=0x… spawn_raw=
  function spawn_tag=7` (log line truncated at 120 chars, hiding
  `spawn_addr/ensure/spawn_api`), load ok,
  `task probe post-load task=table spawn=function`, then client
  crash during `schedule_closure` pcall. Fault log:
  `stage=spawn AV rip=0x…060B0 tid=<warmup>` in both, with
  **rip == client_task − 0x31660 in both PIDs** (deterministic heap
  layout). Both Roblox processes exited; no `ready`.
  Root-cause reading: vendored `luau_precall` does
  `func = clvalue->c.f; func(L)` — a layout-misread C-closure
  function pointer jumped to directly (heap RIP at a deterministic
  offset from the task table), i.e. the client C-closure layout at
  `f@+0x18`/`isC@+3` does not match the vendored `Closure` struct,
  which was census-verified only for Lua closures (env/Proto).
  Exact client C-closure field map is **UNVERIFIED** — the raw
  qwords were truncated away by the 120-char log cap.

Fix (this commit):

- `schedule_closure` pre-call validation: dumps the function
  closure's raw qwords (`+0x08..+0x28`, `isC@+3`, `f@+0x18`) via a
  guarded read, and calls only when `isC!=0` and `f` points into
  committed executable pages inside the client image
  (`pointer_in_client_image`). Otherwise it fails clean with the
  full dump in the error — the next attach either reaches `ready`
  (layout actually matches and the crash was elsewhere) or returns
  the exact qwords needed to port the C-closure layout, without
  killing the client either way.
- Payload log status truncation raised 120 → 512 chars
  (`main.cpp`) so probe/invoke lines are no longer cut mid-field.

Verification required on next live attach: `task invoke` line
values; if `f_in_image=0`, port `Closure` C-layout from the dumped
qwords (candidate fields at +0x18/+0x20/+0x28) before calling.
Do not re-enable the unguarded call on a failed validation.

### 8.19 C-closure layout ported from live dump + inject→ready hardening

Live run on the guard build (session tid 10100, build stamp
`Dec 13 2026 11:38:05` = the §8.18 artifact): probe
`spawn_raw=function spawn_tag=7 spawn_addr=0x20424f2b650
ensure=shadow entries=7 spawn_api=function`, post-load
`spawn=function`, then the guard correctly blocked the call —
**no crash, no new spawn fault** (previous-session faults unchanged).

Dumped spawn closure `0x20424f2b650` (= `spawn_addr`, confirmed):
isC=1, q18=`0x20424efa0b0` (heap), q20=`0x20424f2b670` (== &field,
i.e. VMValue3-encoded NULL), q28=`0x7ff779a5cce0` (plain image
pointer). Offline decode of every qword under VMValue1/2/3/4:
no field except q28 decodes to an image pointer. **H1 (PROBABLE,
falsifiable next run): client C-closure layout is rotated —
debugname TString* plain @+0x18, cont (VMValue3) @+0x20,
f plain @+0x28, upvals @+0x30.** Falsification: updated guard
checks q28 is in executable client-image pages and q18 is a
plausible TString (len/printable); failure still blocks cleanly.

Changes (this commit):

- `lobject.h` Closure.c reordered to H1; `c.debugname` is now
  `TString*`. All vendored readers/writers fixed: `lapi`
  (pushcclosurek interns the name), `lclass`, `laux`, `ldebug`,
  `lgcdebug` (×3). This fixes both directions: vendored precall
  reading client closures, and client VM calling our closures
  (`print`, `__exeki_pump`, …) which previously had `f` written
  at the client-wrong offset.
- Guard updated to the +0x28 candidate + TString sanity + q30 in
  the dump.
- Host attach watchdog (`executor.rs`): session event timestamps,
  ping every 2s while attaching, precise error after 45s of
  silence (PID 19172 class). Release builds no longer fall back
  to cargo-tree dev resources. Escaped-frame size enforced
  host-side. `compile_error` events now mapped (previously
  dropped by the reader match).
- Detach actually detaches: pump chunk exits via `__exeki_alive`,
  service loop terminates and closes the pipe (name frees;
  same-PID re-inject possible).
- Fault VEH installed at `HostInitialize` (stage=service) and no
  longer disarmed by routine VC++ EH / thread-exit exceptions.
- Opcode-table validation strengthened: ≥248 distinct bytes.
- Scripts compile at enqueue on the service thread (not on the
  client scheduler thread in `l_pump`).
- Injector: `FlushInstructionCache` after image/stub writes;
  stub+stack pages freed on bootstrap success (were leaked RX).

Deferred (classified, not forgotten): service-thread supervision
against Hyperion termination (host watchdog converts the hang to
a clean error meanwhile); allocator freelist offsets + per-run
anchor/ExtraSpace reaping (needs GC-safety evidence); `mt[]`
offset pinning; `request` global (MCP-bridge pattern) — all
after the first `ready`. Verification required: CI green on this
commit, then live attach expecting `task invoke … f_in_image=1
dbg_len=5(spawn) dbg_print=1` → `ready` → harmless script →
second run → clean detach/reattach same PID.

### 8.20 H1 confirmed, crash moves inside client spawn (PID 17548)

Live run on the §8.19 build (build stamp `Dec 13 2026 11:56:20`):
`task invoke … f28=0x7ff779a5cce0 f_in_image=1 dbg_len=5
dbg_print=1` — **H1 confirmed** (f@+0x28 executable image pointer,
+0x18 is a 5-char printable TString, presumably "spawn"). The
ported precall entered the real client function and faulted
*inside* it: `pump-fault stage=spawn AV rip=0x7ff779030c63
tid=<warmup>` (image RIP, ~0x9C07D before f28), process exited.
PID 19220's warmup separately went silent during discovery (no
fault for its tid — thread-termination class, still open).

Reading: closure layout is right; the remaining mismatch is in
what client spawn reads from our vendored-created thread T.
Prime suspect: `configure_extra_space` copied only
Shared/Capabilities/Identity, leaving Actor/Script weak_ptrs and
InstanceDefiningCapabilities zeroed in the 0xC0 block.

Changes (this commit):

- `configure_extra_space` copies the entire parent block
  (`memcpy` 0xC0); Identity/Capabilities overrides unchanged
  (applied by `set_thread_capabilities` at both call sites).
- Fault VEH logs AV `fault_addr` (ExceptionInformation[1]) and a
  16-byte RIP snapshot — distinguishes null/garbage deref from
  fetch faults (RIP alone could not).
- Pre-call guard emits a second line with T's ci/base/top/
  stack_last/gt/userdata, closure-env==root-gt check, and
  child-vs-parent ExtraSpace qwords for the next comparison.

Verification required on next attach: `ready` + script output
(copy-all sufficient), or a new fault line whose fault_addr +
invoke-thread dump pin the next field. Status until then:
**FIXED BUT NOT FULLY VERIFIED** (H1 confirmed; in-spawn crash
cause now narrowed to T/ExtraSpace state, exact field UNVERIFIED).

### 8.21 Menu run: ExtraSpace copy verified, crash persists — CallInfo suspect

Run without joining a game (home screen, build stamp
`Dec 13 2026 12:12:35`): injection/discovery/pump-build all work
in-menu (main thread resolved ~3.5s). `task invoke-thread`:
**extra_child == extra_parent** for q0..q3 and
`env_eq_rootgt=1` — the §8.20 copy-all fix is in place and
verified, but spawn still crashes inside client code:
`stage=spawn AV rip=0x7FF69D90D887 fault_addr=0x3F2875FAD5
rip_bytes=0fb64003…` = `movzx eax, byte [rax+3]` reading a
closure `isC` byte through garbage `rax=0x…AD2`.

**ExtraSpace-inheritance hypothesis FALSIFIED** as the crash
cause (identical blocks, same crash). Next suspect: **CallInfo
field permutation** — vendored precall writes ci fields in
vendored order (p/func/top/base/savedpc/nresults+flags); client
GC/precall reading `ci->func` at a client-permuted offset gets a
garbage TValue/closure pointer, matching the fault signature.

Changes (this commit): pre-call guard emits a third line
(`task invoke-ci`) with raw ci qwords, stack-slot qwords, and
ExtraSpace caps/identity child-vs-parent — emitted *before* the
call so the data survives the crash. Expected ci pattern if
vendored order were right: qword1 (func) = top−16 (spawn slot),
qword3 (base) = top−8, etc. Matching actual qwords against these
known values identifies the client permutation directly; porting
CallInfo then follows the same pattern as the Closure port.

### 8.22 Menu run #2: idle-CI dump matches vendored init; garbage fields identified

Same in-spawn crash on the §8.20 build (build stamp
`Dec 13 2026 12:30:33`), now with full invoke dumps. Decoding
against `invoke-thread` (T stack base `0x…7d70`, top `0x…7da0`):

- Slots are valid vendored TValues: tt words `0x700000000`
  (function), `0x665697265` (table, tt=6), `0x700000000`.
- Idle CI (pre-precall, frame 0) matches vendored `stack_init`
  exactly: func=`base−0x10` (stack[0]), top=`base+0x140`
  (base+LUA_MINSTACK slots), base=`base`. The remaining qwords
  (`p`@+0x00 and savedpc@+0x20) hold identical uninitialized
  leftovers (`0x7bff87560`) — vendored init never writes them
  for frame 0, and precall never writes `p` for C frames.
- Fault (×2 threads, same rip): `movzx eax, byte [rax+3]`,
  `rax` garbage ending `…AD2` in all three recorded crashes —
  consistent with client GC/precall reading a closure `isC`
  through a pointer taken from a permuted CallInfo offset
  (e.g. vendored `p` slot read as `func`).
- `caps_parent=0 ident_parent=0` at vendored ExtraSpace offsets
  +0x38/+0x40 — either the main thread legitimately has null
  caps/identity 0 there, or those struct offsets are also
  permuted on 0.750 (child fields are our overrides regardless).

Changes (this commit): guard emits a further line
(`task invoke-ci2`) with the client-created root thread's active
CI qwords (client-set values identify its CallInfo permutation
directly, as the closure dump did) plus T's frame-1 qwords.
Next run: match rootci values against rootbase/roottop/rootstack
to map client offsets, then port CallInfo in `lstate.h`.

### 8.23 Client CallInfo permutation identified (func/base/top); active-frame census added

Menu/in-game run on the §8.22 build (tid 21532 + 22212, same
in-spawn crash, fault_addr now `0xFFFF…` = `rax=-4` at the same
`movzx [rax+3]`). Root idle CI decode vs rootbase/roottop/
rootstack: **client CallInfo = [base@+0x00, ?@+0x08, func@+0x10,
top@+0x18, ?@+0x20, ?@+0x28]** (vendored: p/func/top/base/
savedpc/packed). Slots on T are valid TValues (tt 7/6/7). Client
precall/GC therefore reads `func` from vendored `top`'s slot —
a stale stack TValue — matching the garbage-isC fault.

Changes (this commit): guard emits `task invoke-ci3` — first
registry thread with an active (non-idle) client Lua frame, its
CI qwords distinguish savedpc/p/packed among the three zero
slots. Port `CallInfo` in `lstate.h` once those roles are named;
do not guess savedpc/p order blind — Lua-frame execution
(pump chunk under the client VM) consumes both.

### 8.24 Client precall disassembly settles CallInfo; ported + fault recorder hardened

Crash code located by scanning the running client's memory
(pattern `0fb6400341884504488b81d0000000` is absent from every
on-disk binary; it lives in runtime-decrypted pages at client
RVA 0x244D887). Disassembly of client `luaD_precall` there writes
CallInfo fields directly: **client = [base@+0x00, p@+0x08,
func@+0x10, top@+0x18, savedpc@+0x20, nresults@+0x28,
flags@+0x2C]** vs vendored [p, func, top, base, savedpc, ...] --
a rotation of the first four slots. This fully explains the
spawn crash chain: client precall read our ci slot0 (unwritten
`p`, heap tt-word garbage such as 0x700000000) as `base`, derived
a garbage closure pointer from tt-words, and faulted at
`movzx [rax+3]` (fault_addr 0x700000003). Also confirmed from the
same disassembly: client lua_State ci@+0x30 / end_ci@+0x48 /
base_ci@+0x50 (already ported), CallInfo stride 0x30, and
TValue tag in the high dword of the second qword (tt@+12; the
vendored TValue with LUA_EXTRA_SIZE=1 already matches, as does
Closure.isC@+3 -- CallInfo was the only permuted struct).

Changes (this commit):
- `lstate.h`: CallInfo reordered to client field order with
  offsetof static_asserts. All VM code accesses fields by name,
  so this fixes every vendored writer/reader against client
  readers at once. No raw-offset CallInfo accesses exist outside
  the census dumps.
- `lstate.cpp` stack_init: base_ci array memset to zero and the
  first ci fully initialized (p/savedpc NULL, nresults=-1,
  flags=LUA_CALLINFO_RETURN), so client code can never read heap
  garbage from an unwritten slot again.
- `luau_host.cpp` fault handler: removed the one-shot disarm
  (`g_pump_fault_active = false` after first log) that let an
  unrelated fault consume the only log slot and hide the real
  fatal crash (run2). Handler now logs every hardware fault
  while armed, with pid, wall-clock time, and RIP allocation
  base added to each line.

Verification: NOT built locally (no MSVC/CMake on this machine);
CI (windows.yml) is the first real build. Live re-attach pending:
expect spawn to complete -> `ready` -> script output. If a fault
still occurs, its line now carries pid/time/alloc so the owning
attach and code region are identifiable without guessing.

### 8.25 Post-CallInfo-fix crash: uninitialized Proto tail (+0xD0 chain garbage)

Run on c44f529 (build Dec 14 2026 07:34:03, Roblox pid 1112,
16:00:48): invoke-ci dump now perfectly client-shaped (base@0 =
T base, p@8 = 0, func@0x10 = base-0x10, packed@0x28 =
0x1ffffffff = nresults -1 | RETURN) -- the S8.24 CallInfo port
works. But the crash persisted at the same precall RIP
(alloc 0x7FF760640000 + RVA 0x244D887) with a new garbage class:
fault_addr 0x3FCDD9FAD5 (same 0x3F...FAD5 pattern family as
pre-fix runs 0x3F2875FAD5 / 0x3FA8F2FAD5 / 0x3F381EFAD5).

Full client luaD_precall disassembly (fresh pid 14176, in-memory)
decodes the fault loop exactly: for a Lua closure (isC==0),
rcx=[closure+0x18] (Proto*), then loop { rax=[rcx+0xD0]; if null
done; rcx=rax; closure->p=rax; al=byte[rax+3];
closure->byte4=al; } -- a Proto chain walk through the +0xD0
qword (optimized-variant chain; final node becomes ci->p at
[r8+8], confirming client p@+0x08 / base@+0x00 / func@+0x10 /
top@+0x18 / savedpc@+0x20 / nresults@+0x28 / flags@+0x2C once
more). Our protos fault here because vendored luaF_newproto
never initializes the Proto tail: optimized@+0x88,
deoptimized@+0x90, execcount@+0xD0, cost@+0xD8, lazychunk@+0xE0
are heap garbage (the allocator does not zero), so
[proto+0xD0] = garbage pointee (0x3FCDD9FAD2 class, leftover
heap-double bits) instead of NULL. Pre-fix this was masked by
the earlier ci-layout crash at precall entry; the S8.24 fix let
precall progress to the Lua-closure path (task.spawn resume of
the vendored pump chunk under the client VM) where this second
bug lives.

Changes (this commit): luaF_newproto explicitly zeroes
optimized/deoptimized/execcount/cost/lazychunk/_pad_proto.
Chain head NULL = single-node chain = client precall keeps our
proto as ci->p, the only correct state for protos without
optimized variants (vendored VM never creates any).

Verification: NOT built locally (no MSVC/CMake); CI is the first
real build. Live re-attach pending on the same Roblox instance
(pid 14176 was up and unattached at fix time). If precall now
completes, expect spawn -> ready -> the pump chunk executing
under the client VM; any next fault will be logged with
pid/time/alloc and read directly from the logs.

### 8.26 Proto+0xD0 high-dword padding garbage (partial zeroing insufficient)

Run on 7d38ee2 (build Dec 14 2026 08:09:28, Roblox pid 14176,
16:18:44, pump tid 14380): same precall-loop fault, but
fault_addr now 0x21D00000003 -- rax = 0x21D00000000, i.e. the
low dword at proto+0xD0 is clean zero (the S8.25 execcount=0
assignment worked) and the HIGH dword is heap garbage 0x21D.
The vendored Proto declares `int execcount` at +0xD0 with
implicit padding to cost@+0xD8; that padding dword (+0xD4) was
never written by anyone and the client reads the full qword as
a pointer. In the c44f529 build both dwords were garbage
(0x3FCDD9FAD5); each partial fix strips one half, which is
itself the confirmation that [proto+0xD0] is the faulting
field and must be a clean NULL qword.

Changes (this commit): luaF_newproto memsets the entire Proto
to zero immediately after allocation (before luaC_init sets
the header), covering every implicit padding slot, not just
named fields. The explicit tail assignments from S8.25 remain
as documentation.

Verification: NOT built locally; CI first. Live re-attach
pending. Separately observed live: pid 13564 run (same build)
stalled after "pump step sandbox ok" for minutes with no
fault logged and no progress -- unresolved, possibly an
instance-dependent task-probe scan hang; not the precall crash
(no fault line, process alive). Revisit only if it reproduces
on the fixed build.

### 8.27 Silent crash inside lua_pcall on memset build; boundary instrumentation added

Run on 4ec73db (build Dec 14 2026 08:32:48, Roblox pid 10268,
19:12:32, pump tid 1952): invoke-ci dump again perfectly
client-shaped, then the client process died inside
lua_pcall(task.spawn) -- no VEH fault line (handler armed,
stage=spawn), no "ready" emit (warmup :2464), no "error:" emit
(:2469). User confirmed the client crashed on its own (manual
close falsified). Death bounded by source to inside the pcall
at schedule_closure:908: a dispatchable AV would have logged
stage=spawn like every pre-memset run, so termination is
non-VEH-visible (fail-fast / client fatal exit during client
VM execution of the pump chunk's first iteration), or an
exception class the VEH never sees. H2 (proto+0xD0 field) fix
is therefore PROBABLE -- precall loop no longer faults -- with
death moved downstream into chunk execution; suspect H4
(proto header byte layout / code semantics read by client
luaV_execute) as the next trace target, not yet evidenced.

Changes (this commit, instrumentation only -- no behavior
change): schedule_closure emits "task invoke-call" before
lua_pcall and "task invoke-returned status=N" after; l_alive
and l_pump emit one-time first-entry markers. Next run
localizes death to: inside pcall before alive / between alive
and pump / inside pump / at wait-yield / after pcall return.

Verification: NOT built locally (no MSVC/CMake); CI first.
Live re-attach pending on a fresh Roblox instance; leave the
instance running after attach and read logs directly.

### 8.28 Opcode permutation: profile encoder table wrong for 0.750; recovered mapping hardcoded

Instrumented run (build Dec 14 2026 11:21:15, tid 2896): died
inside lua_pcall after "task invoke-call", before l_alive entry,
no VEH line. Client execute disassembly (fresh pid 20424) shows
dispatch: stored_byte-5 -> class table (RVA 0x2494534) -> handler
table (RVA 0x24943B8); unmapped stored bytes land on class 94 at
RVA 0x2493CF7 whose first instructions are `mov ecx,0x25;
int 0x29` -- a fail-fast that bypasses VEH, explaining the
silent deaths. The vendored RuntimeEncoder permutes via the
profile OpcodeLookupTable (RVA 0x692C940, slot=opcode*227): that
table matches 0/14 handler-semantics mappings recovered from
the dispatch tables, no byte table satisfying the confirmed
mappings exists anywhere in the client image (256MB scan, all
modules), and no *227/direct/inverse formula fits it -- it is a
stale candidate from another client version (profile itself
marked it UNVERIFIED). Every chunk compiled through it therefore
contained garbage stored bytes and fastfailed on first dispatch
under the client VM.

Recovered mapping (upstream LOP -> stored byte) from dispatch
tables + handler semantics, pattern-confirmed unless noted:
LOADNIL 2->183, LOADB 3->169, LOADN 4->164, MOVE 6->24,
GETGLOBAL 7->7, CALL 21->8, RETURN 22->16, JUMP 23->206,
JUMPBACK 24->5, JUMPIF 25->220, JUMPIFNOT 26->64, SUB 34->15,
MULK 41->25, DIVK 42->34. Also identified but not yet mapped:
LOADKX->250, GETTABLEKS->126, NEWCLOSURE->95 (all three also
hardcoded in the map above); DUPTABLE->215 probable,
GETUDATAKS-family->177; LOADK plain handler not yet isolated
(avoided in the pump chunk by wait-with-no-argument).

Changes (this commit):
- RuntimeEncoder: hardcoded recovered mapping; profile table no
  longer consulted. Unmapped opcodes pass through (client
  fastfail if executed -- extend table as handlers are ID'd).
- Pump chunk simplified to loop-only form (spawned directly; no
  wrapper closure, error-string branch, or constants) using only
  GETGLOBAL/CALL/JUMPIFNOT/JUMPBACK/RETURN.
- schedule_pump copies client task.wait into T globals as
  __exeki_wait after shadow binding, avoiding GETTABLEKS in the
  chunk (wait() with no argument resumes next frame).

Verification: NOT built locally (no MSVC/CMake); CI first.
Live re-attach on the new build is the falsification test:
expect invoke-call -> entered l_alive -> entered l_pump ->
invoke-returned -> ready. If GETGLOBAL/CALL/JUMPBACK ids are
wrong, death stays before l_alive and the map gets corrected
handler-by-handler from full-window reads.

### 8.29 Silent death in wait-copy/compile window on encoder-map build

Run on a117b18 (build Dec 14 2026 11:59:06, Roblox pid 15300,
21:02:27, pump tid 13820): reached task probe (build stamp
printed), then the pump thread vanished and the process died
within minutes with no VEH fault line, no compile-ok emit, no
ready/error emit. Death bounded by source to the window
between the probe emit and the compile-ok emit, which contains
exactly two new elements vs the previous build: the
__exeki_wait copy block (getglobal/getfield/setglobal on the
shadow-bound T) and compile_chunk with the hardcoded-map
RuntimeEncoder. External thread sampling confirmed tid 13820
gone while pid 15300 briefly lingered with a single thread;
no dispatchable exception was logged, so termination was again
non-VEH-visible or external. Earlier post-sandbox stalls
(pids 13564/20424, thread alive, no progress) are a related
but distinct signature and remain unexplained.

Changes (this commit, instrumentation only): stage=waitcopy
plus enter/done emits around the wait-copy block and a
compile-enter emit before compile_chunk. Next run splits the
window: death before wait-copy done => shadow-table lookup in
the copy block; between compile enter and compile ok =>
compiler/encoder.

### 8.30 First ready; chunk dies on PREPVARARGS (unmapped) at scheduler resume

Run on 4c3e7d0 (build Dec 14 2026 13:13:30, pid 20140): wait-copy
and compile passed instantly, load ok, invoke-call ->
invoke-returned status=0 -> ready (first ready in project
history). But l_alive/l_pump entry markers have never fired
(0 in the whole log): task.spawn queued the coroutine without
resuming it during pcall, and at scheduler resume the chunk
died before its first host call (runtime AV logged 21:43:43 on
the bootstrap tid in ntdll reading an exe page; process died
~21:47). Cause: every vararg function begins with
LOP_PREPVARARGS (Compiler.cpp:338) and main chunks are vararg;
PREPVARARGS was not in the encoder map, so its stored byte was
the upstream index -> wrong client handler. Handler
identification from the dump: stored161 reads byte[ci->p+4],
computes (top-func)/16 - byte4 - 1 with inlined growstack --
PREPVARARGS semantics. Client precall also reads proto+4 as
the nil-fill/fixed-arg count and proto+5 as the is_vararg gate,
while vendored headers write is_vararg@+4 / numparams@+5
(8.11 census guess), so header bytes are swapped for
client-executed protos.

Changes (this commit):
- Encoder map += LOP_PREPVARARGS -> 161.
- client_swap_proto_header() in luau_host swaps proto bytes
  +4/+5 recursively after luau_load (pump chunk and user
  chunks). Vendored execution never runs these protos
  (luau_execute forwards to the client), so this is safe.

Verification: NOT built locally; CI first. Falsification test:
next attach must show entered l_alive within seconds of ready
(scheduler resume), then l_pump on first script run.

### 8.31 Bypass PREPVARARGS: spawn inner non-vararg pump function directly

Runs on c511772 (builds 13:54:40, pids 6292/4236): both died
silently inside lua_pcall after invoke-call, before l_alive and
before invoke-returned, with no VEH line (fail-fast). The
PREPVARARGS->161 identification and/or header swap did not cure
it; stored161 may be GETVARARGS rather than PREPVARARGS.
Instead of guessing further, bypass the prologue: pump_source
is now return-form (return function() while...end) and
schedule_pump extracts the inner proto (p[0], non-vararg, no
`...` in source) host-side via luaF_newLclosure and spawns that
closure directly. Its first instruction is GETGLOBAL
__exeki_alive; if that marker now fires, GETGLOBAL/CALL ids are
correct and PREPVARARGS was the blocker. User-script chunks
(wrap_source function(...) form) still emit PREPVARARGS and
remain blocked until its handler is identified for certain;
pump loop itself needs no vararg handling.

### 8.32 Live proto ground truth: PREPVARARGS=200, header layout confirmed

Heap scan of the live client (pid 16804) found real protos
(CorePackages sources, tt=14, VMValue2-decodable source,
codeentry==code). Header bytes across 10 protos: +4 in 0..3
(numparams), +5 mostly 0 with a single 1 (is_vararg), matching
the S8.30 swap direction. The ONLY proto with +5=1 (vararg)
is the ONLY one starting with stored opcode 200 -- so
LOP_PREPVARARGS = 200, not 161 (stored161 reads
byte[proto+4] in a vararg-count computation, matching
GETVARARGS semantics). Also observed in live code:
LOADNIL=183 (R2..R5 nil-ing at chunk start), GETIMPORT=57
(AUX path-encoded 0x40000000/0x80000400), MOVE=24,
LOADN=164, NEWCLOSURE=95 patterns consistent with prior IDs.

Changes (this commit): encoder map LOP_PREPVARARGS 161->200;
schedule_pump emits main sizep + inner-extracted markers so
the next run proves the bypass engaged (previous silent
deaths may have taken the sizep==0 no-extraction path).
Still unverified live: GETGLOBAL->7 / CALL->8 identifications
(stored7 handler reads base[A] value pre-call, SETGLOBAL-like;
if l_alive marker still never fires, GETGLOBAL is the next
false identification to re-derive from proto byte patterns).

### 8.33 First VEH-visible death in client NEWCLOSURE upvalue tail (global+0x98==0)

Run on 586b196 (build 15:54:30, pid 16804): pump main sizep=1 ->
pump inner extracted -> task invoke-call, then
pump-fault stage=spawn code=0xC0000005 rip=exe+0x24896DA
fault_addr=0x10 tid=17120 (scheduler thread, not warmup 18496).
No l_alive, no invoke-returned. Disassembly of RVA 0x24896DA
in pid 7460 (bytes match rip_bytes exactly) shows the client
NEWCLOSURE upvalue-capture tail: per following-word, A=0 copies
a register TValue, A=1 creates a 0x28-byte UpVal (tt=0xf),
walks L->openupval (L+0x70) sorted by stack-slot address, then
inserts it into a global doubly-linked list: prev=&global+0x80,
next=[global+0x98], [oldhead+0x10]=new, [global+0x98]=new.
Crash: rax=[global+0x98]==0, mov [rax+0x10],rbx faults at 0x10.
So the head field was 0 when client code first created an
UpVal after our spawn. Vendored luaE_newthread/luaC_init do
not write global+0x98 by inspection; vendored global_State
head layout (allpages@0x80, freepages@0x88) is upstream-guess,
only frealloc/strt/registry/cb/mainthread are census-pinned.
Change (this commit): dump_global_lists emits g=, f40=, q80,
q88, q90, q98, q1f0, q330, q688 after start/newthread/anchor/
sandbox/setglobals/loadok/preinvoke so the next run shows
exactly which step zeroes q98 (or that it was already 0,
which would falsify the sentinel interpretation). Healthy
baseline scan (exeki_globalscan.py: frealloc image ptr @+0x40
+ strt size 262144 @+0x58) prepared for the next live pid.
Note extraction now CONFIRMED engaged (sizep=1 + extracted
markers on pid 16804), so PREPVARARGS bypass works; death is
downstream in client GC-object insertion, not opcode dispatch
fail-fast (first VEH-visible fault in the spawn window).

### 8.34 Root cause: vendored freepages writes zero client GC sentinel during luau_load

Second sample (2169fad gdump build, pid 21440, build 16:23:56):
identical AV at RVA 0x24896DA after invoke-call. gdump sequence
is decisive: q98 = g+0x80 (sentinel self-link) at start/newthread/
anchor/sandbox/setglobals, then q88/q90=q98 overwritten
(q98=0) at loadok. The window is vendored luau_load. Root
cause in source: vendored newblock() always allocates fresh
pages and writes g->freepages[sizeClass] (vendored offset
0x88+class*8); class 2 lands on client global+0x98 (sentinel
next), and page-exhaustion writes page->next=NULL. Client
global+0x80 is an embedded GC sentinel (prev@+0x90, next@+0x98,
healthy self-linked per gdump start). Fix (this commit):
lmem.cpp keeps freepages/allpages lists in payload-owned dummy
storage (g_freepages_dummy/g_allpages_dummy); the allocator
never reuses freepages (fresh-page strategy already in place),
so no behavior change except removing writes through wrong
client offsets. freegcopages@0x1F0/allgcopages@0x330 untouched
(client-congruent per crash-code pools). Falsification test:
next attach must show q98=g+0x80 at loadok/preinvoke and no
0x24896DA fault; if the crash moves downstream, sentinel
corruption is cured and the next defect is separate.
UNVERIFIED remainder: vendored uvhead offset (0x1C8 vs client
sentinel +0x80) matters only if vendored code creates/closes
upvalues -- currently only client VM executes.

### 8.35 Opcode map wholesale correction from handler semantics (9 entries)

Sentinel fix verified live twice (pid 11908 app, pid 21324 CLI):
gdump loadok/preinvoke q98=g+0x80 intact, no 0x24896DA fault.
Chunk still dies silently after invoke-call (fail-fast), before
l_alive. Full handler classification by live disassembly
(pid 1088) + client proto ground truth found the encoder map
wrong in 9 entries: stored7=2-word binop-K (not GETGLOBAL),
stored8=FASTCALL (not CALL), stored95!=NEWCLOSURE,
stored206=LOADK (not JUMP; proto [206,A,kidx,0] with string
consts), JUMPIF/JUMPIFNOT(64/220) mirror pair was swapped.
Confirmed identifications: GETGLOBAL=242 (wide [242,A,0,cache]
+aux kidx32; C byte is an inline-cache index patched by the
slow path, emit 0), SETGLOBAL=210, CALL=163 (1-word, B=0 ->
top nargs), NEWCLOSURE=179 (B=proto index, closure alloc,
upvalue loop tail inside handler), JUMP=181, JUMPIF=64,
JUMPIFNOT=220, LOADK=206, DIVK=59, GETUPVAL=149, SETUPVAL=118,
GETIMPORT=57, RETURN=16, JUMPBACK=5, SUB=15 confirmed.
Vendored GETGLOBAL is already 2-word (getOpLength=2), so no
stream length changes: pure byte0 remaps. Changes (this
commit): encoder entries above; inner-proto word dump after
extraction for post-mortem dispatch simulation.

### 8.36 Compiler emits GETIMPORT not GETGLOBAL; JUMPBACK=181 (stored5 is JUMPX)

Live run on c2beca3 (pid 19020, CLI inject): still silent death
after invoke-call, no fault line. The new inner-words dump is
decisive: stream is [12,0,0,0]+aux, CALL163, JUMPIFNOT220,
[12,0,0,0]+aux, CALL163, [12,0,0,0]+aux, CALL163, JUMPBACK,
RETURN. Opcode 12 = vendored LOP_GETIMPORT identity-passed by
the encoder (no case) -> client stored12 routes to the
fail-fast default handler (class94). The vendored compiler at
optimizationLevel=1 emits GETIMPORT (2-word, aux path
0x40000000|(kidx<<21)) for our __exeki_* globals, not
GETGLOBAL. Client GETIMPORT handler = stored57 (confirmed:
k[B] cache check + aux-path resolver call; proto ground truth
[57,A,B,0]+aux). Also: 4247-proto scan found zero op5 loopback
words in s16 or s24 encoding -> client compiler never emits
byte5; stored5 handler (GC prelude + sar8) is JUMPX (E=s24),
and loopbacks use the s16 unconditional JUMP handler (181,
movsx word[pc+2]). Changes (this commit): encoder adds
LOP_GETIMPORT->57, LOP_JUMPBACK 5->181, LOP_JUMPX->5.
Falsification: next attach must show entered l_alive.

### 8.37 GETIMPORT load-time resolution unreliable here; compile at opt level 0

Live run on 7ba1cf3 (pid 19068): stream now fully mapped
(57,163,220,181,16) yet still silent fail-fast death ~145ms
after invoke-call, no l_alive, no fault line. Vendored loader
pre-resolves imports only on the safeenv branch
(resolveImportSafe: !safeenv -> k[B]=nil); with our sandbox
thread env the slots stay nil and the client GETIMPORT
slow-path resolver dies before the first host call. Fix (this
commit): compile_chunk optimizationLevel 1->0, so
compileExprGlobal emits GETGLOBAL (242; emitABC with
C=getStringHash(name) byte + aux kidx, matching the client
handler's env-hash probe exactly) and index chains emit
GETTABLEKS instead of GETIMPORT chains; FASTCALL emission is
also suppressed at opt 0 (unmapped fastcall variants would
fail-fast in user scripts). GETIMPORT->57 mapping retained
(harmless; no longer emitted). Falsification: next attach
must show entered l_alive (242 slow/fast env probe) then
l_pump; death after l_pump markers would incriminate
CALL163 precall or task.wait yield instead.

### 8.38 Still silent death on correct stream; diagnostic GETGLOBAL-only chunk

Live run on 25fbe24 (pid 15484, build Dec 15 11:35:22): inner
words now exactly [242,163,220,242,163,242,163,181,16] stream
shape (GETGLOBALs at words 0/4/7 with aux kidx 0/1/2, C=hash
bytes 0x48/0x2c/0x8c), sentinel intact, yet silent death after
invoke-call: no l_alive, no VEH line (handler logs all codes
while armed), no WER archive entry for this death (previous
pid 9532 scan death did produce one) -> termination-style death
(fail-fast bypassing first-chance or Hyperion TerminateProcess
on cross-boundary call), not a catchable AV. Diagnostic build
(this commit): pump inner reduced to `return __exeki_alive`
(GETGLOBAL only, no host CALL) + inner k-tag and closure-header
dumps. Survival -> killer is CALL into host C (precall-C /
call-target validation from scheduler thread); death ->
GETGLOBAL-242 execution or inner precall layout. Temporary
source; restore loop chunk next iteration.

### 8.39 Getter-only survived to ready; ready-but-dead explained; Step B single-call diagnostic

Live runs on b523d5d (#141, build Dec 15 2026 12:20:51; PIDs
15380, 21568, 21912): all reached ready with invoke-returned
status=0. Inner words size=3 (480000f2 00000000 00020010 =
GETGLOBAL242 + aux + RETURN), ktag k0:t5. No entered l_alive /
l_pump markers -- expected, the body makes no CALL. CONFIRMED:
GETGLOBAL-242 execution, inner precall, proto/closure layout and
task.spawn scheduling all survive client execution. Also
CONFIRMED why scripts cannot execute and cancel appears broken
on this build: ready is emitted on schedule_pump()==true alone
(luau_host.cpp:2663-2667), but the getter-only inner returns
immediately so l_pump never runs to drain g_queue (:2171-2177)
or observe RunState.cancelled (:2180-2183; HostCancel only sets
the flag, :2848-2851). Enqueued runs sit queued forever. This is
diagnostic-build behavior, not a separate cancel bug. Step B
(this commit): inner = `return __exeki_alive()` -- one host CALL,
no loop, no pump/wait calls. Falsification: entered l_alive +
invoke-returned 0 + ready -> CALL-into-host-C once works, killer
is downstream (loop opcodes 220/181, pump body, task.wait;
Steps C/D). Silent death before entered l_alive -> precall-C /
call-target validation (H1); debug that layer, stop opcode work.

### 8.40 Step B died 2/2 before l_alive; Step B2 client-native CALL control

Live runs on 80b3f3d (#142, build Dec 15 2026 13:04:35; PIDs
15036, 9568): inner words 480000f2 00000000 000100a3 00000010
(GETGLOBAL242 + aux + CALL163 A=0,B=1,C=0 + RETURN), k0:t5.
Both died silently after task invoke-call: no invoke-returned,
no entered l_alive (marker emits synchronously on entry,
luau_host.cpp:2153-2155), no new VEH line (fault log unchanged
since 20:50:16), no new WER (newest 20:51:51 predates attempts)
-> termination-style death at precall-C dispatch, before payload
code runs. Getter-only survived 3/3, single payload-C CALL died
2/2: H1 (precall-C / call-target) SUPPORTED, not yet separated
from a general CALL163/precall failure. Step B2 (this commit):
inner = `return __exeki_wait()` -- single CALL to the
client-native task.wait C closure (f inside client image;
copied into T globals before compile). Survival ->
killer is payload-image f (call-target validation or
C-closure header mismatch); fix direction inverts control:
payload threads drive pcall/resume, client VM stops calling
payload C. Identical death -> CALL163 handler / precall frame
semantics; disassemble handler next. Note: wait yields once,
so survival shows as invoke-returned 0 + ready; the resumed
return next frame is not itself logged.

### 8.41 Step B2 survived: CALL/precall cleared; killer is payload C closures; Step B3 header diff

Live run on 073d0b8 (#143, build Dec 15 2026 13:37:18; PID
9532): inner words 8c0000f2 00000000 000100a3 00000010
(GETGLOBAL __exeki_wait, CALL163, RETURN), k0:t5.
invoke-returned status=0 -> ready; Roblox still alive and
responding ~35 min later. CONFIRMED (live): CALL163 handler,
precall-C and call-frame semantics work under the client VM for
our compiled inner when the callee is a client-native C closure.
Step B payload-C calls died 3/3 (15036, 9568, 17020) at the same
point: the killer is specific to calling payload C closures.
Source check: vendored luaF_newCclosure/pushcclosurek initialize
through the client-rotated layout (debugname@+0x18 plain,
cont@+0x20 VMValue3, f@+0x28 plain; lfunc.cpp:112-114,
lapi.cpp:749-752), so header mismatch is not obvious; remaining
suspects: (1) call-target validation of f against the client
image (silent fail-fast fits), (2) env pointer (ours T->gt vs
client root gt), (3) subtle field diff (stacksize byte,
cont encoding assignment). A stage=runtime rip=0 VEH line at
22:20:31 for PID 9532 is UNVERIFIED noise (process survived).
Step B3 (this commit, dumps only, B2 inner retained): raw
qword dump of __exeki_alive vs __exeki_wait closures pre-spawn
(cldump lines: isC/pre/stk/nup bytes, env@+0x10, q18, q20 vs
&field, q28 + in-image flag). Identical except f/env ->
suspect 1/2: invert control (client VM never calls payload C;
inner waits/polls a Luau table flag, calls user closures
Lua-to-Lua, print etc. become Lua shims). Field diff ->
fix that initializer field, then Step B retest.

### 8.42 B3 header diff CONFIRMED: stacksize/preload bytes swapped vs client; B4 swap + Step B retest

Live run on 908e3ec (#144, build Dec 15 2026 14:30:25; PID
8540; first attempt on 15324 stalled pre-connect -- service
thread flake, connector-confirmed dead, no data): invoke-
returned 0 -> ready, process alive. cldump: alive(payload)
isC=1 pre=0 stk=20 nup=0, q20 == &field, q28 payload ptr
(img=0); wait(client) isC=1 pre=20 stk=0 nup=0, q20 == &field,
q28 image ptr (img=1). CONFIRMED: vendored Closure declares
preload@+0x04/stacksize@+0x05, client C closures carry
stacksize=20@+0x04/preload=0@+0x05 -- client precall-C reads
stacksize=0, preload=20 from our closures. Cont encoding,
debugname, isC/nupvalues all match. Scripts hanging on B3 is
expected diagnostic behavior (no l_pump drain; Roblox stayed
responsive, CPU flat). B4 (this commit): swap stacksize/
preload declaration order in lobject.h Closure (vendored
consumers use field names: precallC ccl->stacksize at
lvmexecute.cpp:286,296; writers lfunc.cpp:93-94,109-110,
lvmload.cpp:584 -- no semantic change, wire layout now
client-ordered); inner back to Step B `return __exeki_alive()`;
cldump retained + expected-&l_alive emit to verify q28
assignment at +0x28. Falsification: cldump pre=20 stk=0 and
entered l_alive + ready -> byte order was the killer; proceed
Steps C/D. Death before l_alive with matching bytes ->
call-target validation (f must be in client image); invert
control redesign next, do not re-litigate header fields.

### 8.43 B4 died with matching header bytes; B5 f-swap discriminator

Live run on bdd10cc (#145, build Dec 15 2026 15:12:33; PID
9368): cldump alive pre=20 stk=0 now matches wait(client)
pre=20 stk=0; q20 == &field both; alive-expected-f ==
0x1e00121f0 == q28 (assignment verified). Still died silently
after task invoke-call: no entered l_alive, no invoke-returned,
no ready; PID gone. VEH captured a death-time line with the
usual bogus rip=0 context -- no usable signature. Byte-order
hypothesis FALSIFIED as sole cause (swap retained: wire layout
now client-correct regardless). Remaining diffs vs client
closures: (1) f location -- payload manual-map img=0 vs image
img=1 (call-target validation prime suspect), (2) env --
T->gt sandbox vs root gt, (3) q0/q8 (next/gclist) not yet
dumped. B5 (this commit): cldump extended with q0/q8; pre-
spawn patch of __exeki_alive +0x28 to task.wait's image f
(alive-f-patched emit), inner unchanged (__exeki_alive() now
executes task.wait code). Survival (invoke-returned 0 + ready)
-> precall accepts header/env/gclist, gates only on f in
client image: call-target validation CONFIRMED, invert-control
redesign next (payload-driven execution; Lua shims for print
etc.). Identical death -> env or q0/q8 field incriminated;
extended dump shows the diff, fix that field.

### 8.44 B5 CONFIRMED call-target validation; VEH recorder hardened (storm/hang amplifier)

Live run on 0342cb5 (#146, build Dec 15 2026 15:37:54; PID
1188): alive-f-patched from=0x1e0012210 to=0x7ff62714d4f0 ->
invoke-returned 0 -> ready, process alive. Identical closure
(header/env/q0/q8 all tolerated) lives with image f, dies 4/4
with payload f: CONFIRMED client precall gates on f in client
image. No header fix can make client bytecode call payload C;
invert-control redesign required (S8.45 skeleton next). Also:
PID 19152 (prior attempt) produced 149 VEH lines in ~1s
(23:59:16-17, many client threads, breakpoint + execute faults)
then died; PID 1188 died silently ~00:09:30-00:10:22 after a
script attempt (no new fault lines, no WER). Scripts cannot
run on diagnostic builds regardless (no l_pump drain). VEH
audit CONFIRMED hazard: first-chance handler on all threads,
fopen/fprintf per fault, direct RIP deref after VirtualQuery,
no reentrancy guard/rate limit, armed forever -- fault bursts
stall in handler IO (hang) and handler faults recurse. Fix
(this commit): record only C0000005/C000001D, budget 25 records
per attach (reset at warmup/service install), drop RIP deref
(rip_bytes always none). Trigger of PID 1188/19152 deaths
(handler stall vs Hyperion delayed termination) UNVERIFIED;
hardening removes the confounder so next death signature is
attributable.

### 8.45 Phase 1 invert-control skeleton: client-native wait/toggle loop + payload sampler

This commit (on top of S8.44 VEH hardening): pump inner =
while-true loop calling only client-native __exeki_wait and
toggling __exeki_ticks = 1 - __exeki_ticks (mapped opcodes
LOADB/JUMPIFNOT/JUMPBACK/LOADN/SUB/SETGLOBAL; ADD unmapped,
avoided). __exeki_ticks initialized 0 pre-spawn. No payload C
calls from client bytecode (f-swap patch removed). Payload
detached sampler thread reads ticks+lua_status after 10s
(8 samples x25ms) and emits "skeleton ticks10s". Falsification:
samples alternating + status=LUA_YIELD + process alive ->
loop iterates across frames under client VM with zero payload
C calls; Phase 2 (table-flag dispatch of user closures) next.
Constant samples / status dead / silent death -> loop opcode
or wait-resume issue; inner-words dump localizes. Scripts
still cannot execute in Phase 1 by design (no dispatch yet);
ready-but-dead remains expected until Phase 2.

### 8.46 Skeleton toggle emitted unmapped LOP_SUBRK; client force-updated to 0.751

Source trace (2026-12-31, no live test possible): inner toggle
`__exeki_ticks = 1 - __exeki_ticks` has a register RIGHT operand,
so Compiler.cpp:2061-2070 (*RK fast path) is missed and the
constant-left branch at :2080 emits LOP_SUBRK (upstream idx 71).
RuntimeEncoder maps LOP_SUB->15 only; SUBRK passes through as
stored 71, handler unidentified on 0.750 -> skeleton would
fail-fast on its first toggle iteration even on a matching
client. The S8.45 claim "mapped LOADN/SUB" was wrong for this
expression shape. Also: sampler thread called lua_* on T from a
foreign thread with no lock (race, impact unverified). Live
client force-updated 0.750 -> 0.751 (version-dad5a61e875c45b3);
no bundled profile matches, executor.rs refuses mismatch by
design -- even a perfect build cannot attach today. TEMP logs
absent (machine TEMP cleared); PID 19940 skeleton attempt
stalled at locating ScriptContext (17/12 00:42), never reached
the toggle, so SUBRK death is UNVERIFIED live, CONFIRMED by
source trace. Recommendation adopted: fix code against pinned
0.750 now, refresh 0.751 profile as a separate deliberate task.

### 8.47 Phase 1 fix (field toggle) + Phase 2 dispatch via __exeki_state

This commit: (a) toggle becomes boolean field write
(__exeki_state ticks field) -- GETTABLEKS126/SETGLOBAL210/
LOADB169, no arithmetic, no SUBRK; (b) __exeki_state table
created pre-spawn {fn=nil, phase="idle", err=""}; (c) inner
loop: wait -> read fn -> clear -> pcall(fn) (client-native
pcall) -> write phase done/error + tostring(err); (d) sampler
thread removed (foreign-thread lua_* race). Falsification on a
matching-profile client: ready + skeleton state observable +
no client death across frames -> Phase 2 dispatch path live;
user scripts additionally gate on H6 (unmapped-opcode audit of
wrap_source output) which may still fail-fast -- that audit is
the next step if dispatch proves out. NOT built locally (no
toolchain); CI first. Live test BLOCKED until 0.751 profile
refresh lands.

### 8.32 Build fix: lgc.h include for setclvalue/isdead in luau_host

CI run for d9c4f29 failed deterministically in the "Build Roblox
executor" step: luau_host.cpp:2465 error C3861 'isdead':
identifier not found. The S8.31 extraction call
setclvalue(T, T->top, inner_cl) expands via checkliveness to
isdead(g, v), defined only in lgc.h, which luau_host.cpp never
included (it had never used the setter macros before). Fix:
#include "lgc.h" next to the lfunc.h include added in S8.31.
No behavior change.
