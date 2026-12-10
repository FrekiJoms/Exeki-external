# Next Actions (prioritized by evidence)

Read with `PROJECT_HEALTH.md` + `RECURRING_ISSUES.md` before starting.
One logically scoped change at a time; reassess after each (protocol §4/§9).

## P0 — Derive 0.750 `lua_State` layout + slot scheme (live, in-game)

Precondition: Roblox **in a game** (not menu), stable PID. Read-only
probes only — no injection, no thread suspends (user constraint after
crashes). Promote probe scripts into `tools/` first (E-04).

1. Re-derive SC/base for the live PID (ASLR per process).
2. Generalized ownership chain: top-Shared (by refcount) → ExtraSpaces
   (`shared@+0x18`) → candidate threads at *every* userdata offset
   0..0x88; validate with BOTH vendored and lfdyn `ValidState` criteria
   (tt@+1/@+0, stack/CI ranges incl. `sizeof(CallInfo)=48`).
3. From a confirmed main thread: solve SC slot encryption
   (compare stored halves vs plaintext; identify op + keying:
   slot/base/offset/vtable/module keys, per-half vs full-width vs
   xor-low32-replicated).
4. If chain fails: signature-scan live `.text` for getter patterns
   (zzhub client pattern first); validate any hit by disjoint criteria
   (return value's shared identity) before trusting it.

Exit criterion: one candidate passing identity + layout checks, with
slot/op/keying identified from known plaintext.

## P1 — Port vendored headers to confirmed 0.750 layout (D-009)

Only after P0 evidence. Update `lstate.h` (lua_State/global_State/
CallInfo/stringtable), `lobject.h` (CommonHeader), `lua.h`
(RobloxExtraSpace/Shared), `lmisc` offsets in `luau_host.cpp`
(`looks_like_*`, `configure_extra_space`, caps/identity semantics),
`kExtraSpaceSize` (192→184 if lfdyn layout confirmed).
Validate: CI compile loop → live attach (pipe log: `scheduling Lua pump`
→ `ready`, no crash) → reassess (ACCEPT/REFINE/RETHINK) before P2.

## P2 — End-to-end live verification

Install CI artifact → clean Roblox+Exeki restart → attach in-game →
expect `ready` → run `print("hello")` → run a user script → detach.
Record results in ENGINEERING_LOG.md. If pump crashes at
`scheduling Lua pump`, layout port is wrong/incomplete — return to P0
with the crash context (which field access faulted, via payload log +
thread RIP sampling *with user present and consenting*).

## P3 — Cleanup after verified attach

- Remove/quiet payload diagnostics logging (E-01) and decrypt-rejection
  diagnostic emit (E-02); keep hello/status/run protocol unchanged.
- Rebuild CI green; final smoke test attach→run→detach.

## P4 — Reduce version-churn pain (strategic, B-01)

- Document per-client-version update checklist in docs: which RVAs/
  offsets to re-derive (FakeDataModel, TaskScheduler, SC vtable),
  which layouts to re-check (lua_State, global_State, ExtraSpace),
  and the probe sequence from P0 as a runnable `tools/` script.
- Consider deriving getter RVA by signature at runtime (already
  implemented) so profile stays minimal per version.

## Explicitly do NOT repeat

- Brute-force one-hop heap scans as primary discovery (thread-kill, C-04).
- Vtable-slot trial calls (wedged/killed thread; removed in `4b2c797`).
- Hardcoding unverified RVAs/offsets into the 0.750 profile.
- Heavy whole-process probing during user sessions without consent
  (crash correlation, C-05).
