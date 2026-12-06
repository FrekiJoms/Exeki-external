# Exeki — Technical Project Specification

**Status:** Proposed implementation baseline  
**Target:** Windows 11 x64 desktop  
**Document date:** 5 December 2026  
**Product category:** Local Luau learning, prototyping, and script-workspace application

## 1. Product definition

Exeki is a Windows desktop application for writing and running Luau scripts. It supports a local sandboxed worker runtime and an optional Roblox client attach mode. The Roblox mode injects an executor into a user-selected `RobloxPlayerBeta.exe` process, executes scripts through Roblox's Luau state, and is intended for controlled/private client use.

The application provides a Monaco-based editor, local project and file management, diagnostics, a controlled Luau execution environment, console output, and persistent local preferences. The local sandbox runs scripts with only explicitly registered host functions and no ambient filesystem, process, network, or game-client access. The Roblox attach mode is a separate explicit mode with its own process/pipe boundary and runtime profile.

### Product boundary

- Local sandbox mode does not expose host filesystem, process, network, or game-client APIs to scripts.
- Roblox attach mode is explicit and user-initiated. It targets a selected `RobloxPlayerBeta.exe` process and uses a manual-map injector + in-client executor.
- The implementation includes anti-detection/bypass engineering measures (manual map, no loader entry, no RWX image mapping, thread-hijack bootstrap, PE header erase, static CRT, pipe IPC). It does not claim undetectability.
- The Roblox mode is a local client tool. Using it may violate Roblox Terms of Use and can result in account or client enforcement.
- Network services, remote script loading, auto-update, cloud sync, accounts, collaborative editing, LSP, debugger, or AI features are out of scope for this MVP.

## 2. Goals and MVP scope

### MVP capabilities

1. Launch as a signed or signable Windows desktop application with a custom, premium dark interface.
2. Create/open a local workspace and manage `.luau` files and tabs.
3. Edit Luau with Monaco, syntax highlighting, editor themes, diagnostics, and basic autocomplete.
4. Run the active file in an isolated local Luau worker and display structured output and errors.
5. Stop a running script, enforce configured time and memory limits, and recover from a worker crash.
6. Save/open files through explicit dialogs; persist editor preferences and recent workspace paths locally. Keep script contents in the files selected by the user.
7. Provide a clear “Local sandbox” runtime status and show the APIs available to the current script.

### Later enhancements

- Luau language-server process, richer type checking, go-to-definition, and project-wide diagnostics.
- Workspace templates, snippets, formatter, debugger hooks, and multi-file module resolution with workspace-root confinement.
- Import/export of workspace bundles, recent-workspace picker, and opt-in backups.
- Update channel, signed auto-update, crash reporting only with informed opt-in, and localization.
- Optional WASM or another capability-restricted extension format if extensions become necessary.

Do not include cloud sync, telemetry, plugin execution, code marketplace, or game-client connectivity in MVP.

## 3. User experience and interface direction

Build a distinctive dark interface rather than a stock component-library shell. Use a restrained charcoal/navy canvas, high-contrast editor surface, one cool accent color, clear typography, compact spacing, and consistent keyboard interaction. Avoid excessive glow, decorative gradients, and unreadable low-contrast text.

### Primary layout

- **Title bar:** Exeki mark, workspace name, window controls, runtime badge.
- **Activity rail:** Explorer, search, and settings entry points.
- **Explorer pane:** Workspace tree and recent files; hidden until opened on narrow window sizes.
- **Editor area:** Tab strip and Monaco editor with minimap disabled by default.
- **Output panel:** Console and Problems tabs; collapsible in the MVP. Resizing and persistent run history are later enhancements.
- **Status bar:** Current file, encoding/line endings, Luau mode, and run status.

### Interaction requirements

- `Ctrl+Enter` runs the active script; `Shift+F5` requests stop; `Ctrl+S` saves.
- Run state is visible and unambiguous. A run captures a source snapshot so edits made during execution cannot silently alter it.
- Output distinguishes `print`, warnings, compile errors, runtime errors, cancellation, and limit termination.
- Confirm before discarding unsaved changes. Make file paths and workspace roots visible when opening files.
- Expose reduced-motion and font-size controls; meet WCAG AA contrast for text and controls.

## 4. Architecture

Use a layered architecture with a narrow, typed boundary between the UI and host, and a separate process for script execution.

```mermaid
flowchart LR
  UI[React + TypeScript UI\nMonaco, workspace views] -->|typed Tauri commands| Host[Rust desktop host\nfiles, settings, SQLite, run orchestration]
  Host -->|versioned JSON over stdio| Worker[Luau worker process\nC++ host shim + official Luau VM]
  Host --> DB[(SQLite\npreferences, recent workspaces)]
  Host --> FS[User-selected workspace files]
  Worker -->|structured events| Host
```

### Frontend

- React single-page application bundled by Vite; strict TypeScript.
- Monaco Editor, loaded from local packaged assets (no CDN or remote editor scripts).
- UI state organized by feature; keep editor text and tab models out of unnecessary global rerenders.
- Call the host only through typed command wrappers and validated request/response models.
- The frontend never receives direct filesystem, process, or database handles.

### Rust desktop host

- Tauri 2 owns the window, command IPC, application lifecycle, file dialogs, settings, and worker orchestration.
- Tauri commands use explicit request/response structures, input validation, and typed errors. Keep command handlers small and delegate to application services.
- A repository layer is the sole owner of SQLite connections and migrations.
- The host launches only the bundled worker executable by an absolute resolved path; never invoke a shell or construct a command line from script text.
- Standard output is reserved for the worker protocol; capture standard error separately for bounded diagnostics.

### Luau worker

- Build the official `luau-lang/luau` compiler and VM from a pinned upstream revision. Link only the compiler and VM components required for compilation and execution; do not enable native code generation/JIT for MVP.
- Put the C++ integration behind a small C ABI or `cxx` bridge wrapper. Rust communicates with this worker process over a versioned, length-bounded JSON-lines protocol.
- Create a fresh Luau VM for each run. Compile source, create an isolated execution thread, enable Luau safe environments (`luaL_sandbox` and `luaL_sandboxthread`), then execute.
- Register only documented Exeki host functions. MVP exposes `print`, `warn`, and a deterministic, bounded subset of basic Luau libraries. Do not register `loadfile`, `dofile`, `require` for arbitrary paths, OS/process APIs, sockets, game services, or native FFI.
- Keep callback output bounded (for example, 2,000 events or 1 MiB per run); truncate with a visible notice rather than growing memory without limit.
- The worker receives source text and a run ID, not a path to read. If module loading is later added, resolve canonical paths under the selected workspace and reject traversal and symlink escapes.

### Isolation and runtime limits

Luau safe environments isolate script globals and protect built-in libraries from mutation; this is a language-level boundary, not an operating-system security sandbox. The separate worker process prevents a VM crash from taking down the UI and permits hard termination. Run the worker under the same user account with no elevated privileges, no inherited application secrets, and only the protocol handles it needs.

For each run, assign the worker to a Windows Job Object with a memory ceiling and kill-on-job-close behavior. Enforce a host-side wall-clock deadline and terminate the job on stop or timeout. Use Luau instruction/time interruption hooks where supported as a cooperative limit, but rely on the host deadline for a hung worker. Apply bounded protocol frame sizes and output queues. Job Objects constrain resources; they do not by themselves prevent filesystem or network access. The primary capability boundary is that no such APIs are exposed to the script.

Any later feature that grants filesystem, network, process, native extension, or broader module access requires a separate threat review and explicit user-facing capability grants.

### Persistence

User source files remain ordinary files in a user-selected workspace. SQLite stores application metadata, not a hidden copy of source content:

- Schema version and migration state.
- Preferences and recent workspace/file paths.
- Optional bounded run metadata (timestamp, duration, exit state), with no source text by default.

Use transactions for migrations and related writes. Enable foreign keys. WAL mode is appropriate for concurrent UI reads and host writes; keep the database local and perform periodic checkpoints. Never place the database in a shared/network directory by default. If a feature stores source snapshots later, document retention and provide deletion controls.

## 5. Repository and folder structure

```text
Exeki/
├── docs/
│   ├── Exeki-Project-Specification.md
│   └── decisions/                 # Short architecture decision records
├── public/
│   └── assets/                    # Local icons/fonts only
├── src/
│   ├── app/                       # App shell, routing, providers
│   ├── components/                # Shared UI primitives
│   ├── features/
│   │   ├── editor/                # Monaco setup, tabs, editor state
│   │   ├── explorer/              # Workspace tree and file actions
│   │   ├── output/                # Console, diagnostics, run history
│   │   ├── settings/              # Preferences and runtime limits
│   │   └── workspace/             # Workspace selection and metadata
│   ├── services/                  # Typed Tauri command client
│   ├── styles/                    # Tokens, themes, global styles
│   └── types/                     # Shared frontend DTOs
├── src-tauri/
│   ├── capabilities/              # Narrow per-window permissions
│   ├── migrations/                # Ordered SQLite SQL migrations
│   ├── src/
│   │   ├── commands/              # IPC command adapters
│   │   ├── config/                # Validated application configuration
│   │   ├── db/                    # Connection, migrations, repositories
│   │   ├── files/                 # Explicit workspace file operations
│   │   ├── runtime/               # Worker manager, protocol, Job Objects
│   │   ├── services/              # Use cases and domain rules
│   │   ├── errors.rs
│   │   └── lib.rs
│   ├── worker/                    # CMake project for worker and C++ shim
│   │   ├── src/
│   │   ├── include/
│   │   └── CMakeLists.txt
│   ├── tauri.conf.json
│   ├── Cargo.toml
│   └── build.rs
├── tests/
│   ├── e2e/                       # UI-to-host acceptance flows
│   ├── fixtures/                  # Small safe Luau snippets/workspaces
│   └── protocol/                  # Worker protocol compatibility cases
├── package.json
├── pnpm-lock.yaml
├── tsconfig.json
└── vite.config.ts
```

Keep frontend and Rust DTOs aligned through a schema or checked-in contract fixtures. Avoid generating a large cross-language codegen system until the IPC surface is stable.

## 6. Dependency choices

Pin exact direct dependency versions in lockfiles and update in reviewed batches. The versions below define compatibility lines, not a promise that every transitive patch is frozen forever.

| Area | Choice | Use and rationale |
|---|---|---|
| Desktop shell | Tauri 2.x (`tauri`, `tauri-build`, `@tauri-apps/api`, CLI 2.x) | Windows desktop window and typed IPC with explicit capabilities. The official release page currently shows 2.13.0; start from the latest compatible 2.x patch. Use the official dialog plugin for native file pickers if the built-in dialog APIs are insufficient. |
| Frontend | React 19.3, TypeScript 5.x, Vite 8.x, `@vitejs/plugin-react` 6.x | Mature component model and SPA build path recommended by current Tauri frontend guidance. Vite 8 is the current supported line and uses Rolldown/Oxc. Prefer pnpm for repeatable installs. |
| Editor | `monaco-editor` 0.58.x; optionally `@monaco-editor/react` 4.x as a lifecycle wrapper | Monaco provides the VS Code editor surface. Bundle worker scripts and assets locally; no CDN. Override its exact DOMPurify subdependency to a patched release when upstream pins a vulnerable version. |
| Rust | Current stable Rust toolchain, Rust 2024 edition where supported across the selected Tauri baseline | Use `rust-toolchain.toml` to pin CI and developer toolchain. |
| Luau | Official `luau-lang/luau` source at a reviewed commit/tag; CMake + MSVC on Windows | Upstream compiler and VM; build only required targets, no unofficial Roblox runtime forks. |
| Rust/C++ bridge | `cxx` 1.x or a narrowly scoped, hand-written C ABI | Keep exceptions and C++ ownership from crossing into Rust. Choose one approach and document ownership. |
| SQLite | `rusqlite` 0.3x with bundled SQLite, or `sqlx` SQLite if async query volume later warrants it | MVP favors the simpler synchronous repository API, called off the UI thread. Bundled SQLite avoids runtime installation. |
| Serialization/errors/logging | `serde`, `serde_json`, `thiserror`, `tracing` | Typed IPC/protocol models, actionable errors, and structured local diagnostics. Redact paths where logs leave the local machine. |
| Windows resource control | `windows-sys` 0.6x (Job Object APIs) | Small, explicit Win32 surface for worker limits and termination. |
| Frontend state | React state/context initially; add Zustand only if measured complexity justifies it | Avoid a state-management dependency before the application needs one. |
| Frontend tests | Vitest, Testing Library, Playwright (Tauri/WebView compatible harness as feasible) | Unit/component and acceptance coverage; pin and review test tooling like runtime dependencies. |

### Current recommendation check

Checked against official sources on **5 December 2026**. Tauri documentation is on the v2 line and recommends Vite for SPA frameworks; its current project templates include React. The official React versions page reports React 19.3 as latest. Vite’s official release notes identify 8.x as current and supported; Tauri’s release page shows 2.13.0. Monaco’s release page lists 0.58.0; the project-level npm advisory check also led to pinning a patched DOMPurify override. Luau’s official repository documents CMake builds and integration through its Compiler and VM libraries, and recommends `luaL_sandbox`/`luaL_sandboxthread` for safe environments. Rust’s current book assumes Rust 1.98+ and the 2024 edition. Confirm exact package patch versions and compatibility at implementation start, then commit `package-lock.json`, `Cargo.lock`, and the Luau source revision. No version number in this document substitutes for a vulnerability review before release.

## 7. Security model

### Assets and trust boundaries

- **Assets:** user scripts, workspace files, preferences/database, application binaries, and the host process.
- **Untrusted input:** Luau source, imported workspace contents, filenames, IPC payloads, and worker output.
- **Boundaries:** WebView to Rust IPC; Rust host to worker protocol; user file paths to filesystem APIs; bundled application to updates/dependencies.

### Required controls

1. Define a strict Tauri capability for the single main window. Expose only required commands; avoid broad filesystem, shell, HTTP, and process plugins. Keep remote origins out of capabilities.
2. Set a restrictive Content Security Policy. Bundle scripts, fonts, and Monaco assets locally; do not load remote scripts or navigate the main window to remote pages.
3. Validate all IPC arguments, file sizes, path roots, protocol versions, frame lengths, and worker messages. Return structured errors without panics.
4. Open files only through user selection or within a selected workspace. Canonicalize paths and enforce workspace containment for tree operations. Save atomically using a temporary sibling file and rename.
5. Run the Luau worker unprivileged and without ambient script APIs. Use a fresh VM per run, output quotas, deadline, memory ceiling, and job termination.
6. Avoid logging source by default. Keep diagnostic logs local, size-rotated, and scrub sensitive path data where practical.
7. Pin and audit dependencies; build release artifacts from CI with locked dependencies. Sign installers and update manifests when distribution begins.
8. Do not implement update fetching until signature verification and rollback policy are specified.

### Threats and residual risks

The design reduces impact from malicious scripts, malformed IPC, path traversal, VM crashes, resource exhaustion, and frontend compromise. It does not claim that an in-process Luau VM alone is a security boundary or that a same-user worker is a hostile-code OS sandbox. A Luau VM/compiler vulnerability could compromise the worker; a worker with no sensitive handles or script-visible OS interfaces reduces impact, but stronger adversarial isolation would require an OS sandbox/token or restricted container and a separate security review. The user can access their own files outside Exeki; Exeki cannot protect a user from code they manually copy into another environment.

## 8. Milestone plan

| Milestone | Deliverable | Exit criteria |
|---|---|---|
| M0 — Product and UX foundation | Scope, non-goals, threat model, interface wireframes, decisions | Product boundary documented; core workflows and runtime API list agreed. |
| M1 — Desktop shell | Tauri 2 + React/TS/Vite app, dark design tokens, window layout, CI build | Windows dev and release build launch; main window has minimal capabilities and CSP. |
| M2 — Workspace and persistence | Open/save, tabs, workspace explorer, preferences, SQLite migrations | Files save atomically; restart restores preferences/recent workspace; paths stay inside selected workspace for tree operations. |
| M3 — Embedded Luau worker | Pinned official Luau build, C++ wrapper, Rust worker protocol, compile/run/stop | Valid snippets run; errors/output render; crash, timeout, and memory-limit paths recover without freezing UI. |
| M4 — Editor and diagnostics | Monaco language setup, completion, console and diagnostics UI, keyboard flows | Core editing/run workflows usable end-to-end; accessibility and unsaved-change behavior reviewed. |
| M5 — Hardening and release candidate | Abuse tests, dependency/license review, installer signing pipeline, docs | Security checks pass; release package installs/uninstalls cleanly; acceptance criteria below met. |
| M6 — Post-MVP language tooling | Analyzer/language server, formatter, project module support (if approved) | Separate scope and security review completed before implementation. |

## 9. Implementation sequence

1. Record decisions: local-only product scope, workspace model, supported Windows versions, runtime limits, and allowed Luau globals.
2. Scaffold the Tauri 2 React + TypeScript + Vite project. Enable strict TypeScript, format/lint hooks, Rust formatting/lints, locked dependency installs, and a Windows CI build.
3. Implement design tokens and shell layout with keyboard navigation and accessible contrast before feature-specific visual polish.
4. Add typed IPC contract and host error model. Configure a main-window-only Tauri capability and restrictive CSP before adding file operations.
5. Add SQLite migration and repository layer for settings/recents. Keep user script content in its chosen files.
6. Implement explicit open/save operations, path validation, atomic save, tabs, and unsaved-change handling.
7. Pin official Luau and build a minimal worker executable. First validate compile/run/diagnostic protocol independently of the UI.
8. Add worker lifecycle management, Job Object memory/process limits, bounded channels, timeout, cancellation, and crash recovery.
9. Connect Monaco and run/output UI through typed services; add the minimal documented host API and runtime-limit settings.
10. Complete accessibility, threat-focused testing, dependency/license review, packaging, signing, and user documentation.

## 10. Testing strategy

### Unit and component tests

- Rust unit tests for DTO validation, path containment, atomic file save, settings validation, migrations, and error mapping.
- Worker tests for compile errors, runtime errors, safe-environment behavior, output quotas, malformed protocol messages, and reset between runs.
- Frontend component tests for editor tabs, dirty-state prompts, output event rendering, run-state transitions, and keyboard shortcuts.

### Integration and end-to-end tests

- Run the bundled worker through Rust using a known Luau fixture; verify structured output and diagnostics.
- Exercise workspace open/edit/save/reopen; test Unicode paths, long paths where supported, read-only files, and failed writes.
- Verify timeout and stop terminate runaway scripts without locking the UI; verify a worker crash does not poison the next run.
- Verify the application works offline and has no required remote asset or runtime service.
- Smoke-test install, upgrade, and uninstall on clean Windows 10/11 environments supported by the release.

### Security and resilience tests

- Attempt path traversal, symlink escape, oversized source, malformed/oversized worker frames, log flooding, and output flooding.
- Run infinite-loop and allocation-heavy scripts; confirm CPU-time response, worker termination, configured memory cap, and UI recovery.
- Inspect Tauri capabilities/CSP and packaged binary dependencies in CI; ensure no shell execution, network access, or unintended plugin API is present.
- Fuzz protocol decoding and path validation; use sanitizers on the C++ wrapper where supported in CI.
- Scan locked Rust/npm dependencies and record license notices for bundled Luau and other redistributables.

## 11. Acceptance criteria

MVP is ready when all of the following hold:

- A clean Windows installation launches a cohesive dark UI and opens local `.luau` files.
- Users can create, edit, save, reopen, and close multiple files without losing unsaved changes unexpectedly.
- Monaco supports Luau highlighting and readable diagnostics; common keyboard shortcuts work.
- A script can print and warn; compile and runtime failures produce useful output with line information when available.
- Each run executes in a fresh worker/VM, with no Roblox/game-client integration and no unapproved filesystem, network, process, or native API available to scripts.
- Stop, timeout, output quota, worker crash, and memory-limit behavior leave the UI responsive and permit a subsequent run.
- Tauri exposes a minimal, reviewed command/capability set; bundled app assets load locally under a restrictive CSP.
- Preferences and recent workspace metadata survive restart; SQL migrations are versioned; script source remains in user-controlled files.
- Automated unit, integration, end-to-end, and security tests pass in the supported Windows CI environment; release artifacts are reproducible from locked inputs and carry required licenses.
- Product copy and in-app help identify Exeki as a local Luau environment and make no claim that scripts execute in Roblox.

## 12. Open decisions before implementation

- Minimum supported Windows build and installer format (MSIX versus signed MSI/NSIS).
- Exact memory, wall-clock, and source-size defaults; expose safe user-adjustable ceilings or keep them fixed.
- Whether to support workspace-rooted `require` in MVP; default recommendation is defer until path/module semantics are designed.
- Whether to retain run metadata and for how long; default recommendation is local metadata only with a clear-history action.
- Exact Luau revision and dependency patch versions at project bootstrap, subject to compatibility and security review.

## 13. Official references

- [Tauri 2: Create a Project](https://v2.tauri.app/start/create-project/) — official scaffold choices and commands.
- [Tauri 2: Frontend Configuration](https://v2.tauri.app/start/frontend/) and [Vite](https://v2.tauri.app/start/frontend/vite/) — SPA/Vite guidance.
- [Tauri 2: Security](https://v2.tauri.app/security/) — trust boundaries and security model.
- [Tauri 2: Capabilities](https://v2.tauri.app/security/capabilities/) — window-scoped permission model.
- [Tauri 2: Content Security Policy](https://v2.tauri.app/security/csp/) — CSP configuration guidance.
- [Tauri releases](https://github.com/tauri-apps/tauri/releases) — current 2.x release line.
- [Vite releases](https://vite.dev/releases) and [Vite 8 announcement](https://vite.dev/blog/announcing-vite8) — supported versions and current toolchain.
- [Official Luau repository](https://github.com/luau-lang/luau) — CMake integration, compiler/VM API, safe environment recommendations, build and license details.
- [Monaco Editor](https://microsoft.github.io/monaco-editor/) — official editor package and release information.
- [Monaco Editor releases](https://github.com/microsoft/monaco-editor/releases) — current standalone editor release line.
- [React versions](https://react.dev/versions) — current React version guidance.
- [The Rust Programming Language](https://doc.rust-lang.org/book/) — current edition/toolchain baseline.
- [SQLite Write-Ahead Logging](https://www.sqlite.org/wal.html) — WAL behavior and operational notes.
