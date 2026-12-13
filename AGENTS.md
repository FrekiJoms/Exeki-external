# AGENTS.md

Instructions for any AI agent (or human contributor) working in this repo.
These rules are mandatory for substantial changes — do not skip a step.

## The rule for big edits: document → check → commit → push/sync

A **big edit** is any change that is multi-file, behavior-changing, or
touches the injection path (`src-tauri/executor/injector/**`,
`src-tauri/executor/payload/**`, `src-tauri/executor/include/**`), the
Rust/Tauri host (`src-tauri/src/**`), client profiles
(`src-tauri/executor/profiles/**`), or a bug fix of any size. For every
big edit, the work is **not done** until all five steps below are done.

### 1. Document

- Record the change in the matching project doc before finishing:
  - Injector/payload/bootstrap/attach bugs → a new numbered entry in
    `docs/Attach-Debugging-Log.md` (symptom with exact error codes,
    root cause, files changed, verification result).
  - General engineering history → `ENGINEERING_LOG.md`.
  - Repeated or known failure modes → `RECURRING_ISSUES.md`.
- For small edits, a clear commit message (step 3) is enough documentation.

### 2. Check

- Review the full `git diff` yourself: only intended files, no debug
  leftovers, no secrets, no build artifacts (`executor/build/`,
  `target/`, `dist/`) staged.
- Build/test when the toolchain is available
  (`scripts/build-windows.ps1`, or CMake on `src-tauri/executor` +
  `ctest`). If it is **not** available on the machine, say so honestly —
  never claim a build passed that you did not run. CI (below) is the
  source of truth in that case.
- `git status` must show only your intended changes before committing.

### 3. Commit

- Stage only the intended files (`git add <paths>`, not blanket adds of
  unrelated work).
- One commit per logical change, with a descriptive message: what broke
  or changed, why, and the key mechanism of the fix — not just "fix bug".

### 4. Push and sync

- Push to `origin main` (`git push origin main`) and verify the branch
  is synced afterwards (`git status -sb` shows `main...origin/main`
  with no ahead/behind).
- If the push is rejected (remote moved), fetch/rebase first — never
  force-push.
- Confirm CI will run: `.github/workflows/windows.yml` builds on every
  push to `main`. Note the commit hash in your report so the run can be
  found under the repo's Actions tab.

### 5. Report

Close out with: files changed, commit hash, push result, CI status/link
when known, and anything honestly unverified (e.g. "not built locally —
no MSVC/CMake on this machine; CI will be the first real build").

## Project notes

- Stack: Tauri 2 + React/TypeScript frontend (`src/`), Rust host
  (`src-tauri/src/`), native C++ executor — manual-map injector +
  payload DLL with vendored Luau (`src-tauri/executor/`).
- Bundled runtime profiles in `src-tauri/executor/profiles/` are pinned
  to exact client versions (`roblox-0.750.json` =
  `version-70bb79661b974de9`). Attach refuses unknown client versions —
  update the profile deliberately, never silently reuse stale offsets.
- Injector/payload ABI lives in `src-tauri/executor/include/exeki_launch.h`
  (`LaunchArgs`, `PayloadStatus`). Changes there must be coherent across
  injector and payload in the same commit, or the manual map breaks.
- Build all of it with `scripts/build-windows.ps1`; the Linux/macOS dev
  box may not have MSVC/CMake — that is expected, CI covers it.
