# Exeki External — UI/UX Audit & Improvement Plan

**Audit date:** 2026-12-06  
**Scope:** `src/App.tsx`, `src/styles.css`, `index.html`, `src-tauri/tauri.conf.json`, runtime copy surfaced by `src-tauri/src/executor.rs` and `runtime.rs`  
**Reviewed at:** 1180×780 (default window) and 760×500 (configured minimum), plus source-level state and keyboard review.  
**Status:** Audit complete. Four mojibake strings were corrected during the audit; every other item below is an open recommendation.

---

## 0. Design read

Exeki External is not a marketing page and should not be designed like one. It is a **Windows desktop instrument for power users**: open a workspace, edit Luau, run it locally or in an attached Roblox client, read output, recover from errors. The correct reference frame is a compact IDE/terminal hybrid (VS Code, Linear, Raycast, Zed), not a SaaS dashboard or an Awwwards landing page.

- **Audience:** technical operator who knows what a PID, a Luau runtime, and a compile error are.
- **Desired feel:** precise, quiet, trustworthy, fast, keyboard-first.
- **Density:** high. This is a cockpit, not an art gallery.
- **Motion:** low. Motion should confirm state changes, not entertain.
- **Brand role:** the product should feel authored, not like a Tauri starter with a teal accent.
- **Governing rule:** every pixel of chrome should either orient the user, expose state, or get out of the editor's way.

The current shell has a promising starting point: a restrained charcoal palette, one cool accent, Monaco, a compact three-pane layout, and an honest dark aesthetic. The problem is not the direction. The problem is that the shell is still a **demo-quality pass**: branding is missing, labels are microscopic, several controls are dead or invalid, safety copy is factually wrong, and the minimum window size visibly clips primary actions.

---

## 1. Executive verdict

### Scorecard

| Area | Score / 5 | Verdict |
|---|---:|---|
| Brand identity | 2 | Product name is effectively absent from the app chrome; generic icon used instead of the existing brand mark. |
| Visual hierarchy | 3 | Editor correctly dominates, but chrome is a flat field of 9–11 px labels with weak grouping. |
| Typography | 2 | UI text bottoms out at 9 px; five sizes total, no real scale; broken glyphs were visible. |
| Color & contrast | 4 | Palette is coherent and most text passes AA; several 9 px labels fail or barely pass. |
| Layout & responsiveness | 2 | Fixed sidebars; no adaptive collapse; primary actions clipped at the configured minimum window. |
| Interaction feedback | 2 | Hover-only affordances, no pressed states, no loading states, no undo, `window.confirm` for destructive flows. |
| Keyboard & accessibility | 2 | Invalid nested button, non-focusable tab close, missing tab/tree semantics, sub-24 px targets. |
| Core workflows | 3 | Open/edit/run works, but attach failure, save feedback, and tab lifecycle have dead ends. |
| Console & diagnostics | 2 | No auto-scroll, no copy/filter, Problems tab does not list problems, error line numbers are discarded. |
| State coverage | 2 | Loading/error/empty states are incomplete; attach errors can trap the user. |
| Content accuracy | 1 | At least four user-facing claims contradict the product's actual behavior. |
| Design-system consistency | 2 | 150 unique hardcoded hex colors, nine radii, 41 hardcoded heights, no component layer. |
| Platform fit | 2 | macOS-style 10 px traffic-light controls on Windows; custom decorations hide the native title. |
| Performance hygiene | 3 | Global listeners re-register every render; every keystroke re-renders the whole app. |
| **Overall** | **2.4** | **A credible prototype with a broken product surface. Phase 0 can make it feel intentional in days, not weeks.** |

### The ten things that matter most

1. **Put “Exeki External” in the titlebar.** The app currently says `exeki | Luau studio`; the actual product name is only in a 9 px footer. Native decorations are off, so the OS never supplies it either.
2. **Tell the truth in runtime copy.** The help text says the app does not connect to Roblox, the attach panel says no DLL/PE is injected, the status bar claims a 30-second timeout that does not exist, and the footer claims no network access while attached scripts expose `HttpGet`.
3. **Fix the minimum window layout.** At 760×500 the explorer’s “Choose folder” action and the console’s shortcut hint are clipped by fixed rows and the footer.
4. **Raise the typography floor.** Nine-pixel UI labels are not a premium desktop tool; they are a legibility tax. The entire shell needs a 12/13 px baseline and a real scale.
5. **Repair the invalid interaction markup.** `<button>` inside `<button>` in the explorer root produces a React DOM warning; tab close is a non-focusable `<span>` inside a tab button.
6. **Give the console the behaviors users expect.** Auto-scroll with pause-on-scroll, copy, filter, clear-with-undo, and a Problems view that actually lists errors with line numbers.
7. **Make attach a real flow, not an inline bar.** It should be a dialog/sheet with process discovery, loading, progress, error, retry, cancel, and a ready state. Today a failed attach removes the attach action and leaves only Detach.
8. **Make the branding system coherent.** Use the existing `src-tauri/icons/exeki.svg` mark, add an About dialog, add a favicon for browser preview, and decide whether the wordmark is `exeki` or `Exeki`.
9. **Replace the Windows chrome.** Three 10 px circles are not Windows caption buttons. They are hard to hit, hard to identify, and they discard Snap Layouts behavior unless explicitly rebuilt.
10. **Stop duplicating runtime status.** The same state is repeated in the title center, the safety pill, the run button, the editor status, the output status, and the footer—with different words and, in one case, different facts.

---

## 2. Method and standards applied

This audit combined:

- **Source review** of every UI string, state branch, CSS rule, and relevant Tauri configuration.
- **Rendered review** at the default 1180×780 window and the configured 760×500 minimum.
- **Contrast measurement** of the actual foreground/background pairs using WCAG relative luminance.
- **Runtime check** of the Vite/React console, which surfaced the nested-button warning.
- **Encoding scan** of first-party source, docs, config, and executor/worker files for CP1252-decoded UTF-8 sequences and replacement characters.
- **Design lenses:** WCAG 2.2 AA, Windows/Fluent desktop conventions, IDE interaction conventions, design-token architecture, information architecture, state-machine completeness, and motion/feedback principles.

Context-appropriate synthesis of the available design skills:

- **Design-system discipline:** three-layer tokens, component state specs, no raw hex in components.
- **UX accessibility baseline:** contrast, target size, focus visibility, keyboard reachability, loading/error/empty states.
- **Anti-generic frontend review:** no decorative gradients, no glassmorphism, no marketing-style whitespace, no fake-precision copy, no emoji iconography.
- **Premium visual craft:** material hierarchy through surfaces and hairlines, coherent icon language, deliberate micro-interaction, not visual noise.
- **Explicitly rejected as wrong for this product:** landing-page hero rules, “double-bezel” card nesting, serif display type, oversized marketing whitespace, scroll choreography. A desktop IDE should feel dense and immediate, not staged.

---

## 3. What is working

These should be preserved and built around, not replaced:

- **Monaco as the center of gravity.** The editor is the one surface with correct hierarchy, proper density, and a coherent dark syntax theme.
- **Restrained dark palette.** Charcoal/navy surfaces with a single cool accent is the right direction. The problem is token discipline, not taste.
- **Compact shell structure.** Rail → explorer → editor → output is the correct IDE topology.
- **Reduced-motion media query already exists.** A good baseline; it needs an in-app setting and actual transitions to govern.
- **Empty console state has a clear next action.** It is one of the few places that explains what will happen and how to start.
- **Dirty dot, focus ring, and aria-labels exist.** The foundations are present; they need to be systematic.
- **Monaco theme is locally defined.** No remote editor dependency; good for a desktop tool.
- **Mode-aware run button label exists.** “Run in Roblox” vs “Run” is the right idea; it needs accurate state gating.
- **Custom dark scrollbars are themed.** Small detail, but it shows the shell can carry a consistent surface language.

---

## 4. Critical findings (P0)

### P0-01 — Product branding is missing from the app chrome

**Evidence:** `src/App.tsx:362` renders `exeki` + `Luau studio`; `Exeki External` appears only in the 9 px footer at `src/App.tsx:412`. The custom titlebar is enabled by `decorations: false` in `src-tauri/tauri.conf.json:22`, so Windows does not render the native title. `src-tauri/icons/exeki.svg` exists but is not used in the React shell; the titlebar uses Lucide `Braces` instead. `index.html` has no favicon link.

**Impact:** Users cannot see the product name in the primary window. The app reads like an internal prototype. The brand mark is inconsistent between the taskbar icon and the in-app mark.

**Recommendation:** A deliberate brand lockup in the titlebar:

```text
[exeki mark 18px]  Exeki  EXTERNAL        [runtime status]
```

- Use the actual bracket-and-dot mark from `exeki.svg` (or an inline React version of it).
- Keep `exeki` as the wordmark, show `EXTERNAL` as a small muted badge or secondary weight.
- Move `Luau studio` to the About dialog or an empty-state subtitle; it is a descriptor, not the product name.
- Add `Exeki External` to the window title, About dialog, installer, and empty states.
- Add `<link rel="icon" ...>` for the browser preview.

**Acceptance:** A first-time user can identify “Exeki External” within two seconds without opening a menu; the window/taskbar/About/icon all use the same mark and name.

---

### P0-02 — User-facing safety and runtime copy is factually wrong

**Evidence and contradictions:**

| Location | Current copy | Reality |
|---|---|---|
| `src/App.tsx:364` | “It does not connect to Roblox or other game clients.” | The app has a full Roblox attach mode. |
| `src/App.tsx:368` | “no DLL/PE injection” | `README.md:17` says the injector manually maps `exeki-payload.dll`; `executor.rs:353` repeats the same false claim. |
| `src/App.tsx:387` | “No filesystem or network access” | Attached scripts expose `HttpGet`/`httpget` (`README.md:22`). |
| `src/App.tsx:406` | “30s timeout” | `README.md:59` says remote execution has no local timeout; stop is cooperative. |
| `src/App.tsx:412` | “Your code stays on this device” | In attached mode scripts run in the Roblox client and can make network requests; “no cloud sync” is the defensible claim, not “stays on device.” |

**Impact:** This is the most serious trust defect in the product. A user deciding whether to attach to a live game client is being given incorrect safety information in the same window that asks them to attach.

**Recommendation:** Centralize runtime copy in a single `runtimeCopy` model keyed by mode (`local`, `attaching`, `ready`, `failed`, `detached`) and use it everywhere. Write copy that is specific and boring:

- Help: “Local sandbox runs Luau on this device. Attach mode connects to a Roblox client you select.”
- Attach detail: “External injector; manual mapping; no LoadLibrary. May be unstable under Hyperion.”
- Local status: “5 s limit · 256 MB cap · no filesystem/network access.”
- Attached status: “Cooperative stop · no local timeout · HttpGet available.”
- Privacy: “No cloud sync. Attached scripts can make network requests.”

**Acceptance:** Every mode-dependent claim is generated from one source of truth; no screen claims an API, timeout, or isolation property that the current mode does not have.

---

### P0-03 — Encoding defects were visible in the shipped UI

**Evidence:** Four CP1252-decoded UTF-8 sequences were present in `src/App.tsx`:

| Line | Rendered text | Intended text | Status |
|---:|---|---|---|
| 375 | `Aâˆ’` | `A-` (or `A−`) | Fixed in this audit |
| 394 | `âŒƒ â†µ` | `Ctrl+Enter` (was `⌃ ↵`) | Fixed in this audit |
| 396 | `Î»` | `λ` | Fixed in this audit |
| 398 | `Aâˆ’` | `A-` | Fixed in this audit |

The scan also found UTF-8 BOMs in `src/App.tsx`, `src/vite-env.d.ts`, `docs/external-bridge.md`, `index.html`, `README.md`, and `package.json`. BOMs are not mojibake, but they are encoding noise and can break strict JSON tooling.

**Impact:** The broken glyphs made the run button, font-size controls, and Luau badge look corrupted. This is exactly the kind of defect that makes an otherwise careful UI feel unfinished.

**Recommendation:** Keep the fixes; add an encoding gate to CI; strip BOMs; prefer ASCII for shortcut labels (`Ctrl+Enter`) and icon components for minus/plus controls so the bug cannot silently recur.

**Acceptance:** A repository scan returns zero known mojibake sequences and zero BOMs; the status bar and run button render correctly at 100%, 125%, and 150% scaling.

---

### P0-04 — Invalid nested button markup

**Evidence:** `src/App.tsx:380` renders a `<button className="tree-root">` containing `<button className="tree-tool">`. The dev console reports:

```text
In HTML, <button> cannot be a descendant of <button>.
```

**Impact:** Invalid DOM, unpredictable focus/click behavior, and a React warning in development. The open-workspace icon inside the root row is not independently keyboard-operable in a predictable way.

**Recommendation:** Make the root row a `div` or a `role="treeitem"` container with two sibling controls: a label/toggle button and a separate icon button. If the row must be one click target, move the folder action to a context menu or a trailing action outside the button.

**Acceptance:** No nested interactive elements; React console is clean; keyboard users can toggle the tree and open a workspace independently.

---

### P0-05 — Tab close is not keyboard accessible

**Evidence:** `src/App.tsx:392` uses `<span className="tab-close" onClick=...>` inside the tab button. It is not focusable, has no role, no accessible name, and exists only on hover/active (`styles.css:114-116`).

**Impact:** Keyboard and screen-reader users cannot close tabs. Pointer users must hit a 17×17 px target, below the 24×24 CSS px WCAG 2.2 target-size minimum.

**Recommendation:** Use a real close `<button aria-label={"Close " + tab.name}>` as a sibling of the tab activation target, not nested inside a button. Add `Ctrl+W`, middle-click, and a tab context menu. Increase the hit area to at least 24×24 while keeping the glyph 12–14 px.

**Acceptance:** Tabs can be closed by keyboard, pointer, and middle-click; the close control is announced correctly; target dimensions pass.

---

### P0-06 — A failed attach can leave no way to retry

**Evidence:** `src/App.tsx:368` renders the attach action only when `attachStatus` is falsy. An `attach-status` event with `state: "error"` sets `attachStatus`, so the panel shows only “Detach.” `attachToRoblox()` does not clear the failed status. The result is a dead end unless the user detaches first.

**Impact:** The highest-risk workflow in the app can strand the user after a failure.

**Recommendation:** Model attach as an explicit state machine: `idle → scanning → selected → attaching → ready | failed | detached`. Render `Retry attach` and `Detach` in the failed state. Keep the panel open during attaching and show a progress timeline.

**Acceptance:** Every attach error exposes Retry, Cancel, and Detach, and the user can return to a clean idle state without restarting the app.

---

### P0-07 — Run is allowed when it cannot succeed

**Evidence:** `src/App.tsx:394` disables the run button only while `running`. `runActive()` returns silently when there is no active tab (`src/App.tsx:258`), and while attaching it can call the backend before the session is ready (the backend returns “Executor is not ready”).

**Impact:** Silent no-ops and avoidable errors erode trust in the primary action.

**Recommendation:** Derive a single `canRun` value from `activeTab` and mode (`local` or `ready`). Disable the button with a tooltip explaining why (“Open a file”, “Waiting for Roblox”), and show a clear inline error if a run is rejected. Keep a visible `Attaching…` state with the run button disabled.

**Acceptance:** The run button never silently does nothing; its label, disabled state, and tooltip always match the current mode and file state.

---

### P0-08 — The Problems tab does not show problems

**Evidence:** `src/App.tsx:404` renders only a count sentence for the Problems tab. The actual error lines remain in the Console. `RuntimeEvent` includes an optional `line` (`src-tauri/src/runtime.rs:25`), but `OutputLine` drops it (`src/App.tsx:21`, `addLine` at `src/App.tsx:72`).

**Impact:** The tab promises diagnostic navigation and delivers a summary. Compile and runtime errors cannot be located in the editor.

**Recommendation:** Store `line?: number`, `kind`, `text`, and `runId` on output entries. Render a real Problems list grouped by run, with `line:column`, source label, and a click-to-reveal action. Add Monaco markers for compile/runtime errors.

**Acceptance:** A failing script produces a Problems list whose rows focus the corresponding editor line; no error is only a console string.

---

### P0-09 — The console does not follow new output

**Evidence:** `src/App.tsx:401-405` renders output lines but has no ref, scroll effect, or stick-to-bottom logic.

**Impact:** Long runs can finish with the newest output below the fold. Users may think the script produced nothing.

**Recommendation:** Implement a `stickToBottom` state: auto-scroll while the user is at the bottom; pause when they scroll up; show a “Jump to latest” pill with a count. Add copy, filter by level, clear-with-undo, and run separators.

**Acceptance:** Running a 200-line script leaves the newest line visible; scrolling up pauses auto-scroll; the jump control returns to the newest line.

---

### P0-10 — The configured minimum window clips primary actions

**Evidence:** At 760×500 (the Tauri minimum in `tauri.conf.json:19-20`), the rendered shell clips the explorer empty state and the console hint. The CSS grid uses fixed `44px 190px minmax(240px, 1fr)` columns at ≤900 px and fixed minimum rows (`styles.css:67-69`, `styles.css:183-192`). The app root is `overflow: hidden` (`styles.css:28`), so there is no scroll fallback.

Specific failures observed:

- Explorer root text truncates to “OPEN A WORKSPA…”.
- The “Choose folder” action falls below the visible explorer area at 500 px height.
- The console’s “Press Ctrl + Enter to run” hint is clipped by the output status bar.
- The inline attach bar adds variable height above a grid whose rows already have a hard minimum; opening it at 500 px height can force content out of the window.
- Fixed 190/226 px panes consume 25–30% of the minimum width and leave the editor cramped.

**Impact:** The app is not usable at the size it explicitly claims to support.

**Recommendation:** Treat 760×500 as a first-class test target. Collapse the explorer to an overlay below ~900 px, collapse the output panel by default below ~600 px height, reduce the attach bar to a dialog/sheet, and remove hard minimum rows in favor of `minmax(0, 1fr)`. Raise the window minimum to 820×560 only if 760×500 cannot be made clean; do not leave a broken supported size.

**Acceptance:** At 760×500, every primary action is reachable without horizontal scrolling or hidden controls; opening attach does not push the footer or editor off-screen.

---

### P0-11 — Nine-pixel typography is used for core UI

**Evidence:** `styles.css` defines only five font sizes: 9, 10, 11, 14, and 16 px (plus a 95% media override). Nine-pixel text is used for title-center status, tree root, footer labels, API notes, run-button shortcut, editor status, font controls, console timestamps, output status, and the entire bottom bar (`styles.css:42, 79, 98-100, 122, 132, 136, 159, 166, 174`).

**Impact:** The shell is visually miniature at 100% scaling and unreadable at a normal viewing distance. This is the single biggest reason the UI feels like a prototype rather than a tool.

**Recommendation:** Set a UI baseline of 13 px, secondary text 12 px, metadata 11 px, and reserve 10 px for timestamps/kbd glyphs only. Keep the editor at 14 px. Introduce a documented type scale and stop using 9 px for labels that carry meaning.

**Acceptance:** No meaningful UI label is below 11 px; the smallest text is limited to non-essential metadata; the full shell is legible at 100% scaling.

---

### P0-12 — Dead and inert controls

**Evidence:**

- Explorer rail button (`src/App.tsx:372`) is always selected and has no handler.
- Search (`src/App.tsx:373`) shows “Search across workspace is coming soon.”
- Settings (`src/App.tsx:375`) shows a toast about font size instead of opening settings.
- Workspace crumb ends in a chevron (`src/App.tsx:367`) that implies a dropdown but is not interactive.
- Preferences expose only font size (`src/App.tsx:120-131`), despite the spec asking for reduced-motion and more controls.

**Impact:** Every dead control teaches the user that the interface cannot be trusted. The chevron is especially costly because it looks like the workspace switcher.

**Recommendation:** Either implement the control or remove/disable it with an explicit, styled “not available” state. Priority: make the explorer rail toggle the explorer, make Settings real, and implement Quick Open or hide Search until it exists.

**Acceptance:** No visible control is a no-op; every icon with a chevron opens something; “coming soon” is not a substitute for a feature.

---

### P0-13 — Window controls are the wrong platform idiom

**Evidence:** `src/styles.css:50` renders 10×10 px circular controls with no glyphs; `src/App.tsx:364` uses `minimize`, `toggleMaximize`, and `close`. `decorations: false` removes the native Windows caption. The controls are three tiny outlined circles, visually closer to macOS traffic lights than Windows caption buttons.

**Impact:** Closing/minimizing is harder than it should be; users may not recognize the controls; Windows Snap Layouts and system menu behavior are lost or unverified.

**Recommendation:** Choose one:

1. **Native decorations** (most reliable), or
2. **A Windows caption cluster**: 46×32 px targets, minimize/maximize/close glyphs, hover fills, a red close hover, right-click system menu, double-click maximize, and a documented Snap Layouts strategy.

Do not keep decorative 10 px circles as the only window controls.

**Acceptance:** Window controls meet 24×24 minimum targets, have recognizable glyphs/tooltips, and preserve expected Windows behavior.

---

### P0-14 — Runtime status is duplicated and inconsistent

**Evidence:** Runtime state is surfaced in at least six places:

1. Title center (`src/App.tsx:363`)
2. Safety pill (`src/App.tsx:367`)
3. Run button label (`src/App.tsx:394`)
4. Editor status (`src/App.tsx:398`)
5. Output status (`src/App.tsx:406`)
6. Bottom bar (`src/App.tsx:412`)

The vocabulary varies: “Local sandbox,” “Ready,” “Ready (External),” “Roblox executor,” “Attached to Roblox,” “No run history saved.”

**Impact:** Repetition creates noise and contradictions; the user has to reconcile six status surfaces.

**Recommendation:** One canonical runtime chip in the workspace header plus one run-state indicator near the run controls. The output status should describe the current run only. The bottom bar should describe file/encoding/cursor, not repeat the runtime.

**Acceptance:** Runtime mode appears once in the chrome; the run lifecycle appears once; no two surfaces disagree.

---

## 5. High-priority findings (P1)

### Branding

- **P1-B1 — The brand mark is generic.** Use the `exeki.svg` bracket-and-dot mark, not Lucide `Braces`. Standardize 16/20/24/32 px variants.
- **P1-B2 — Naming is inconsistent.** `exeki`, `Exeki External`, `Luau studio`, `Local session`, and `UI preview` compete. Define a naming table and apply it everywhere.
- **P1-B3 — No About surface.** Add a dialog with mark, version (`0.1.0`), build/runtime profile, license, and truthful safety notes.
- **P1-B4 — No favicon for browser preview.** `index.html` has no `<link rel="icon">`; add the SVG mark or a PNG fallback.
- **P1-B5 — Empty states use generic icons.** Replace `</>` with the brand mark or a purposeful empty-state illustration.
- **P1-B6 — The amber dot motif is underused.** The logo’s amber dot already matches the dirty dot (`#d8b77c`); formalize it as the “unsaved/attention” accent, not a second random color.

### Information architecture

- **P1-IA1 — Attach is an inline bar that shifts the layout.** Move it to a modal/sheet or an anchored popover. The current bar appears between header and main grid and changes available height (`src/App.tsx:368`).
- **P1-IA2 — Status and actions are split across three rows.** Titlebar (mode), workspace header (safe pill + attach + open), editor (run), output (runtime), footer (privacy/history). Create one mode/actions zone.
- **P1-IA3 — Workspace switching is split.** “Open workspace” appears in the header, the tree root, and the empty state. Keep one primary entry point and make the workspace crumb the switcher.
- **P1-IA4 — Recent workspaces are buried.** `recentWorkspaces` is stored and only the first is shown when no workspace is open (`src/App.tsx:385`). Add a recent list in the workspace switcher and a “Continue” action on launch.
- **P1-IA5 — Search has no home.** Either implement workspace search or remove the rail button. If deferred, use a disabled state with an explicit tooltip, not a toast.
- **P1-IA6 — Settings has no home.** The settings rail item should open a real panel, not a toast. Settings is also the natural place for reduced motion, tab size, word wrap, and output preferences.
- **P1-IA7 — The explorer rail is inert.** Clicking Explorer should toggle/collapse the pane and expose `aria-pressed`/`aria-expanded`.
- **P1-IA8 — The workspace crumb chevron is inert.** Make it a menu or remove the chevron.
- **P1-IA9 — No command surface.** A professional editor needs `Ctrl+K`/`Ctrl+P`; without it, every action is a mouse trip.
- **P1-IA10 — “Roblox session” is an ambiguous trigger.** It opens the attach bar, but the label changes based on `attachStatus`; use a stable “Roblox” status button with a clear state.

### Layout and responsiveness

- **P1-L1 — Fixed pane widths.** Explorer 226 px / 190 px at ≤900 px; no resizer. Use CSS variables and split-pane resizing with min/max constraints.
- **P1-L2 — Fixed output height.** 190 px / 145 px; no resizer. Add a drag handle and persist the height.
- **P1-L3 — No adaptive collapse.** The spec says the explorer is hidden on narrow windows, but CSS never hides it automatically. Add a container-query or media-query collapse below 900 px.
- **P1-L4 — 760–900 px is not designed.** The titlebar drops the safe pill but keeps a 160 px brand and 160 px actions; the workspace header still shows three actions; the explorer still consumes a quarter of the width.
- **P1-L5 — Height breakpoints are insufficient.** The 590 px height query reduces rows but does not account for the attach bar, toast, or large fonts. Add a vertical overflow strategy and test 125%/150% scaling.
- **P1-L6 — The tab strip hides overflow.** `.tabs-scroll` has a hidden scrollbar (`styles.css:105-106`); with many tabs there is no scroll affordance or overflow menu.
- **P1-L7 — The explorer tree has no horizontal strategy.** Deep paths truncate with no tooltip or scroll; folder rows are flat and non-collapsible (`src/App.tsx:382-384`).
- **P1-L8 — Window geometry is not persisted.** The app always opens 1180×780; users expect their size/position to be remembered (`tauri.conf.json:17-23`).
- **P1-L9 — The root shell cannot scroll.** `overflow: hidden` on `html, body, #root` means any content overflow is clipped, not recoverable (`styles.css:28`).
- **P1-L10 — The resize handle is absent from the spec's later list but necessary now.** A resizable output/explorer is a baseline expectation for an IDE.

### Typography and readability

- **P1-T1 — No display hierarchy.** Everything is 9–11 px except the brand (14) and λ (16). Dialog titles, pane headings, and status labels need distinct roles.
- **P1-T2 — Mixed casing.** All-caps labels (“OPEN A WORKSPACE”, “RUNTIME APIS”) sit beside sentence case (“Your workspace starts here”, “No files yet”). Pick one rule: sentence case for headings, uppercase only for micro-labels.
- **P1-T3 — No tabular figures.** Timestamps, PIDs, line counts, and version numbers should use `font-variant-numeric: tabular-nums` or a mono font to avoid jitter.
- **P1-T4 — Monospace is used inconsistently.** API chips use Consolas, console uses Cascadia Code, editor uses Cascadia Code with fallbacks, and status uses Segoe UI. Standardize `--font-mono`.
- **P1-T5 — Text measure is uncontrolled in dialogs/empty states.** Add max widths and `text-wrap: pretty`/`balance` where appropriate.
- **P1-T6 — The λ glyph is decorative and redundant.** The editor meta already says “Luau.” Either use the official Luau mark or remove the glyph; if kept, ensure it renders in the chosen font at all sizes.

### Color, contrast, and semantics

- **P1-C1 — Several 9 px labels fail AA.** Measured pairs:

| Pair | Ratio | Result |
|---|---:|---|
| `#687483` on `#131820` (footer label/API note) | **3.74:1** | Fails 4.5:1 normal text |
| `#64707d` on `#12171e` (console timestamp) | **3.56:1** | Fails |
| `#6f7b88` on `#12171e` (output status right) | **4.17:1** | Fails |
| `#6f7b88` on `#151a21` (tab close) | **4.05:1** | Fails |
| `#778391` on `#141a22` (editor status) | **4.53:1** | Passes barely at 9 px |
| `#778391` on `#131820` (bottom bar) | **4.61:1** | Passes barely at 9 px |
| `#56606d` on `#0c0f14` (`--dim`, unused) | **3.01:1** | Fails |

- **P1-C2 — The accent is overloaded.** Teal represents brand, active tab, run action, “safe,” focus, success, and links. Split roles: brand/interactive = mint; success = green; warning = amber; danger = salmon; info = blue.
- **P1-C3 — Status relies on color alone in places.** The environment dot, safe pill, and console kinds need icons/labels, not just hue.
- **P1-C4 — `color-scheme` is not set.** Native select popups, scrollbars in OS dialogs, and form controls may render light. Add `color-scheme: dark` to `:root`.
- **P1-C5 — No forced-colors/high-contrast treatment.** Add `@media (forced-colors: active)` overrides for borders, focus, and status icons.
- **P1-C6 — 150 unique hex colors.** See the design-system section; this is both a consistency and maintainability problem.

### Icons, controls, and target size

- **P1-I1 — Inconsistent icon sizes and strokes.** Sizes 12–24 px and stroke widths 2/2.4/2.5 are mixed. Standardize 14/16/20 px and stroke 1.75 or 2.
- **P1-I2 — Sub-24 px targets.** `window-control` 10×10, `tab-close` 17×17, `tree-tool` ~20×20, font controls ~15×15, toast dismiss ~14×14.
- **P1-I3 — No tooltips on icon-only controls.** Add labels and shortcuts; use a custom tooltip or `title` as a fallback.
- **P1-I4 — Hover-only affordances.** Tab close is invisible until hover/active; tree actions and status details have no hover/focus disclosure.
- **P1-I5 — The clear-output icon is semantically wrong.** `Activity` (EKG) means activity, not clear. Use `Trash2`/`Eraser` with a tooltip and undo.
- **P1-I6 — Window controls have no glyphs.** See P0-13.

### Interaction and state coverage

- **P1-S1 — No pressed state.** Buttons change on hover but not on `:active`; add a 1 px translate or 0.98 scale.
- **P1-S2 — No transition tokens.** Hover changes are instant; panel open/close snaps. Add 120–180 ms ease-out transitions for color, border, opacity, and transform.
- **P1-S3 — Toast has no severity or auto-dismiss.** `role="status"` on the wrapper, but all notices look the same and persist until dismissed (`src/App.tsx:411`). Add info/success/warning/error variants, icon, 4 s auto-dismiss (pause on focus/hover), queue, and a 24 px dismiss target.
- **P1-S4 — Errors are relegated to toasts.** Many operations call `setNotice(String(error))`, which is transient and non-actionable. Use inline error banners with Retry/Details.
- **P1-S5 — Clear output has no undo or confirmation.** Add an undo toast or a confirm for long output.
- **P1-S6 — Close tab has no undo.** Offer “Reopen closed tab” (`Ctrl+Shift+T`) and a toast action.
- **P1-S7 — Save feedback is hidden in the console.** `addLine("system", "Saved …")` is easy to miss. Show a transient “Saved” in the status bar and clear the dirty dot.
- **P1-S8 — Process refresh has no loading state.** `refreshProcesses()` jumps from empty to populated; show “Scanning…” and disable Attach until complete.
- **P1-S9 — Attach bar has no cancel.** While `attaching`, the only enabled action is nothing; add Cancel.
- **P1-S10 — No confirm/undo for closing all tabs.** Closing the final tab leaves an empty editor with a text hint but no button (`src/App.tsx:397`).
- **P1-S11 — No draft recovery.** An untitled tab is lost if the app closes without saving, despite a confirm; add local draft recovery or a “Restore unsaved buffer” flow.
- **P1-S12 — No loading skeleton for the workspace tree.** The empty state is shown while files load, which can briefly imply “no files.”
- **P1-S13 — No error recovery for workspace load.** `setNotice` is the only feedback; the tree may remain stale.
- **P1-S14 — No disabled styling for unavailable actions.** Run with no tab, Attach with no process, Detach when idle all need explicit disabled states and reasons.

### Keyboard and accessibility

- **P1-A1 — No complete keyboard model.** Current shortcuts: Ctrl+S, Ctrl+Enter, Shift+F5. Missing: Ctrl+W, Ctrl+Shift+T, Ctrl+N, Ctrl+K, Ctrl+P, Ctrl+B, Ctrl+J, Ctrl+, , Ctrl+Tab, F1/?.
- **P1-A2 — Focus is not moved to the editor on launch or new tab.** `newTab()` only sets state (`src/App.tsx:291-295`); typing does nothing until the user clicks Monaco.
- **P1-A3 — Tabs lack roles and selection semantics.** `role="tablist"`, `role="tab"`, `aria-selected`, and arrow-key navigation are absent (`src/App.tsx:392`).
- **P1-A4 — Output tabs lack the same semantics.** `Console`/`Problems` are plain buttons (`src/App.tsx:402`).
- **P1-A5 — The file tree lacks tree semantics.** Folder rows are `div`s; no `role="tree"`, `treeitem`, `aria-expanded`, `aria-level`, or arrow-key navigation (`src/App.tsx:381-384`).
- **P1-A6 — Attach bar lacks dialog/popover semantics.** If it becomes a sheet, use `role="dialog"`, `aria-modal`, focus trap, Escape, and focus return.
- **P1-A7 — No live announcement for run state.** Starting/stopping/completion should be announced once, not per output line. Add a concise `aria-live="polite"` status.
- **P1-A8 — Focus ring is 1 px.** Increase to 2 px with offset; ensure 3:1 contrast against adjacent surfaces.
- **P1-A9 — No skip-to-editor link.** Add a visible-on-focus link at the top of the shell for keyboard users.
- **P1-A10 — Reduced motion has no in-app control.** The CSS media query is good; the spec also asks for an exposed control. Add a Settings toggle with system/default/forced options.
- **P1-A11 — Native `window.confirm` is used for unsaved changes.** Replace with a themed, accessible dialog that lists dirty files and offers Save / Discard / Cancel (`src/App.tsx:137, 153`).
- **P1-A12 — No screen-reader label on the dirty indicator.** The dot is visual only; include “unsaved” in the tab’s accessible name.

### Console and diagnostics

- **P1-CN1 — No auto-scroll.** See P0-09.
- **P1-CN2 — No copy/export.** Users cannot copy a stack trace, filter output, or save a log.
- **P1-CN3 — No run separators.** Clearing output on every run removes context; add run headers with time, mode, source file, and duration.
- **P1-CN4 — No line/column metadata.** `RuntimeEvent.line` is discarded; errors are text-only.
- **P1-CN5 — No Monaco markers.** Compile/runtime errors do not appear in the gutter or Problems.
- **P1-CN6 — Problems tab is a count.** See P0-08.
- **P1-CN7 — No level filter.** Output/warning/system/error are visually distinct but not filterable.
- **P1-CN8 — No “clear” undo.** See P1-S5.
- **P1-CN9 — Silent 400-line truncation.** `addLine` caps at 400 with no indicator (`src/App.tsx:74-75`). Tell the user or keep a scrollback count.
- **P1-CN10 — No output virtualization/history policy.** 400 lines is fine now; document the policy before adding history.

### Content and microcopy

- **P1-CT1 — “No run history saved” is a negative non-feature.** Replace with a useful status (“History off”, “Local session”) or remove it.
- **P1-CT2 — “No filesystem or network access” is mode-blind.** See P0-02.
- **P1-CT3 — “30s timeout” is fabricated.** See P0-02.
- **P1-CT4 — “No DLL/PE injection” is contradicted by the implementation.** See P0-02.
- **P1-CT5 — “Does not connect to Roblox” is contradicted by the product.** See P0-02.
- **P1-CT6 — Raw backend state strings leak into the UI.** `ready`, `attached`, `initializing`, `detached`, and raw `detail` should map to human labels (`src/App.tsx:368`).
- **P1-CT7 — `String(error)` exposes raw backend text.** Keep details, but lead with a human summary and a recovery action.
- **P1-CT8 — PID-first process labels are not human.** “1234 - 0.749.0” should be “Roblox 0.749 (PID 1234)” with version/profile details.
- **P1-CT9 — “Your code stays on this device” is overbroad.** See P0-02.
- **P1-CT10 — “Untitled workspace” vs “OPEN A WORKSPACE” vs “scratch” are three empty-state vocabularies.** Standardize.

### Performance and architecture

- **P1-P1 — Global key listener re-registers every render.** The `useEffect` at `src/App.tsx:142-150` has no dependency array; every state change (including every keystroke) removes and adds the listener. Use a stable handler and explicit deps.
- **P1-P2 — Close-request listener re-registers on every tab change.** `src/App.tsx:133-140` depends on `tabs`, so it is torn down and re-added per keystroke. Use `tabsRef`.
- **P1-P3 — Every keystroke re-renders the whole app.** `updateActive()` maps the full tabs array (`src/App.tsx:152`), re-rendering the tree, output, titlebar, and footer. Isolate editor state or use a tab store.
- **P1-P4 — 415-line monolith.** The spec calls for `components/` and feature-organized state; the actual UI is one component and one 237-line CSS file. Extract primitives and feature components before adding more features.
- **P1-P5 — No ErrorBoundary.** A Monaco or render error can white-screen the app.
- **P1-P6 — No tests.** No unit, component, or E2E coverage for tab lifecycle, attach states, or console behavior.
- **P1-P7 — No listener cleanup audit for timers/promises.** Preferences debounce is cleaned up; confirm the rest.
- **P1-P8 — No bundle budget.** Monaco is large; ensure local loading is intentional and add a size check if the app ships more UI.

### Platform fit

- **P1-PL1 — Custom decorations hide native title and Snap Layouts.** See P0-13.
- **P1-PL2 — Window minimum is 760×500 but the layout is not designed for it.** See P0-10.
- **P1-PL3 — Window title is static.** Set `Exeki External — {workspace} — {file}{dirty}` and reflect dirty state.
- **P1-PL4 — Window geometry is not persisted.** See P1-L8.
- **P1-PL5 — No high-DPI/scale review.** Test at 100/125/150/200% and 760×500 equivalent.
- **P1-PL6 — Native select styling is inconsistent with the dark shell.** Set `color-scheme: dark` and style the control; consider a custom listbox for process selection.

### Encoding and hygiene

- **P1-E1 — BOMs in six files.** Remove them and enforce UTF-8 without BOM.
- **P1-E2 — No encoding gate.** Add a CI script that fails on CP1252-decoded UTF-8 sequences, U+FFFD, and BOMs.
- **P1-E3 — Shortcut glyphs are fragile.** Prefer ASCII `Ctrl+Enter` and icon components for A−/A+; if using ⌃/↵/λ, ensure the font and encoding are explicit.

---

## 6. Medium-priority findings (P2)

### Design system

- **P2-D1 — 150 unique hex colors.** `styles.css` contains 178 hex occurrences and 150 unique values, with only 14 CSS custom properties (`styles.css:3-25`). Many values are near-duplicates (#10141a/#10141b, #151a21/#151a22, #131820/#141820). Replace with a 25–35 token semantic palette.
- **P2-D2 — Nine radius values.** 2, 3, 4, 5, 6, 7, 8 px, 50%, 999 px. Choose 4 px for controls, 6–8 px for panels, 999 px only for badges/pills.
- **P2-D3 — 41 hardcoded heights.** Controls use 24–44 px arbitrarily. Define compact/default/tall control heights and row heights.
- **P2-D4 — No spacing scale.** Padding/gaps use 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 26, 27, 28, 29, 32, 33, 35, 38, 40, 41, 42, 44. Move to a 4/8 scale with documented exceptions.
- **P2-D5 — No z-index scale.** Only `z-index: 5` on the toast (`styles.css:172`). Define base/rail/header/overlay/toast/dialog/tooltip layers.
- **P2-D6 — No elevation scale.** Shadows are ad hoc; use 0/1/2/3 levels, tinted to the background hue.
- **P2-D7 — No component layer.** Buttons, tabs, chips, rows, dialogs, and inputs are styled by page-specific class names. Extract a small primitive library.
- **P2-D8 — No dark/light/high-contrast theme strategy.** Dark-first is fine; make it an explicit theme token set and leave room for a dim/high-contrast variant.

### Workflow depth

- **P2-W1 — No word-wrap/minimap/tab-size/line-number settings.** The Monaco options are hardcoded (`src/App.tsx:305-314`); expose the useful ones.
- **P2-W2 — No cursor line/column indicator.** Add to the status bar.
- **P2-W3 — Static “UTF-8 LF” label.** Derive from the loaded file or remove it (`src/App.tsx:398`).
- **P2-W4 — No “Save As” behavior.** Every untitled tab uses `pick_save_path`; add `Ctrl+Shift+S` and a default filename based on tab name.
- **P2-W5 — No recent files.** Only recent workspaces are stored; add recent files per workspace.
- **P2-W6 — No folder collapse/refresh.** Folder rows are inert `div`s; add chevrons, collapse state, and refresh.
- **P2-W7 — No file context menu.** Rename, delete, reveal in Explorer, copy path are absent.
- **P2-W8 — No drag/drop or multi-select.** Not required for MVP, but document it as later.
- **P2-W9 — No workspace switch behavior.** Changing workspace leaves old tabs open; either close them with confirmation or show roots.
- **P2-W10 — Duplicate untitled tab names.** All new tabs are `untitled.luau` (`src/App.tsx:293`); use `untitled-1.luau`, `untitled-2.luau`, etc.
- **P2-W11 — No dirty summary.** Window title and tab strip do not summarize unsaved work.
- **P2-W12 — No tab reorder.** Drag-to-reorder and keyboard move are absent.
- **P2-W13 — No split editor.** Later enhancement; document as out of scope.
- **P2-W14 — No run history.** Spec says later; plan a bounded session list when the console model is stable.
- **P2-W15 — No import/export of output.** Add “Copy” first, then “Save log” if needed.
- **P2-W16 — No workspace search.** Implement or remove the rail entry.
- **P2-W17 — No command palette.** Add after the core settings/shortcut model exists.
- **P2-W18 — No quick open.** Add with fuzzy file matching over the existing tree.

### Interaction polish

- **P2-P1 — No tooltips.** Add for all icon buttons, status chips, and truncated labels.
- **P2-P2 — No keyboard shortcut overlay.** Add `F1` or `?` with the complete map.
- **P2-P3 — No context menus.** Tabs, files, and output need right-click actions.
- **P2-P4 — No drag handles.** Pane resizing should have a 4–6 px hit area and a keyboard-operable separator.
- **P2-P5 — No double-click-to-reset for panes.** Add for split sizes.
- **P2-P6 — No “Restore defaults” in settings.** Add with confirmation.
- **P2-P7 — No toast queue.** Multiple errors overwrite each other; queue or aggregate.
- **P2-P8 — No success affordance for copy.** Show “Copied.”
- **P2-P9 — No focus return after dialogs.** Add.
- **P2-P10 — No idle/empty state for Problems.** The current “No problems detected” is fine, but add a hint when there are no runs yet.

### Content and product detail

- **P2-C1 — “Luau studio” descriptor is vague.** Use “Luau workspace” or remove.
- **P2-C2 — “External” is unexplained.** Add a one-line explanation in About: local sandbox vs external attach.
- **P2-C3 — Attach risk copy is buried in a paragraph.** Put the risk in the dialog’s confirmation area, with a link to docs.
- **P2-C4 — Version/profile are invisible.** Show the target client profile version in About/Attach details.
- **P2-C5 — No link to docs/license.** Add README, license, and safety notes to About.
- **P2-C6 — “Desktop preview” is a dev state exposed in the UI.** Hide it in production or label it as a preview mode intentionally.
- **P2-C7 — Error copy lacks recovery.** Every error should answer “what do I do now?”
- **P2-C8 — File sizes/timestamps absent.** Later; useful for workspace context.

### Platform and reliability

- **P2-R1 — No window state persistence.** Size, position, maximized state.
- **P2-R2 — No single-instance handling.** Opening a second instance may be confusing; consider a single-instance plugin.
- **P2-R3 — No crash/error boundary UI.** Add a recoverable “Reload UI” screen with diagnostics.
- **P2-R4 — No offline/dev-mode messaging.** Browser preview disables real actions with toasts; make the mode explicit.
- **P2-R5 — No update-channel UI.** Later; keep it out of the core shell for now.

---

## 7. Target design direction

### 7.1 Principles

1. **Truth before reassurance.** Never claim isolation, safety, or performance the mode does not provide.
2. **The editor is the hero.** Chrome should recede; the code and output should dominate.
3. **One state, one place.** A mode is shown once. A run state is shown once. A file state is shown once.
4. **Keyboard first, pointer always.** Everything essential has a shortcut; everything clickable has a focus state.
5. **Density with air.** High information density, but 12–13 px labels and consistent 4/8 rhythm, not 9 px soup.
6. **Brand as signal, not decoration.** The mark, wordmark, and amber dot are used consistently; no gradients or glow.
7. **Errors are first-class UI.** Inline, specific, recoverable, and linkable to the offending line.
8. **No dead controls.** If it is visible, it works; if it does not work, it is absent or explicitly disabled.

### 7.2 Brand lockup

```text
┌──────────────────────────────────────────────────────────────┐
│ [mark] Exeki  EXTERNAL      [Local sandbox ▾]      [— □ ×]  │
└──────────────────────────────────────────────────────────────┘
```

- Mark: `exeki.svg` bracket-and-dot, 18–20 px.
- Wordmark: `Exeki` at 13–14 px, weight 600, tracking 0.01em.
- Qualifier: `EXTERNAL` at 10–11 px, uppercase, letter-spacing 0.08em, muted.
- Descriptor: move `Luau workspace` to About or the welcome state.
- Runtime chip: one button with a state icon and popover details; do not repeat it elsewhere.
- Window controls: native or a proper Windows cluster.
- About: mark, product name, version, build, target profile, license, docs, safety notes.

### 7.3 Layout blueprint

```text
┌──────────────────────────────────────────────────────────────┐
│ Titlebar: brand · runtime chip · window controls             │
├──────────────────────────────────────────────────────────────┤
│ Workspace bar: crumb switcher · open/save · search · layout   │
├──────┬────────────────┬──────────────────────────────────────┤
│ Rail │ Explorer       │ Editor                                │
│      │ (resizable)    │ tab strip                             │
│      │                │ breadcrumbs                           │
│      │                │ Monaco                                │
│      │                │ status: cursor · encoding · Luau      │
├──────┴────────────────┴──────────────────────────────────────┤
│ Output panel: Console / Problems · run header · controls     │
│ (resizable, collapsible, auto-scroll)                        │
├──────────────────────────────────────────────────────────────┤
│ Status bar: run state · workspace · file · line/col · privacy│
└──────────────────────────────────────────────────────────────┘
```

- Explorer collapses to an overlay drawer below 900 px.
- Output panel defaults open at ≥600 px height, collapsed below.
- Attach is a modal/sheet, never an inline bar.
- Panes have drag handles and persisted sizes.

### 7.4 Responsive matrix

| Viewport | Rail | Explorer | Output | Titlebar | Rules |
|---|---|---|---|---|---|
| ≥1280×800 | 48 | 240 | 220 | Full lockup | All metadata visible |
| 1024–1279 | 44 | 220 | 180 | Full lockup | Hide tagline, keep brand |
| 900–1023 | 44 | Overlay/collapsed | 160 | Compact | Explorer toggle prominent |
| 760–899 | 40 | Overlay/collapsed | 140 or collapsed | Minimal | Hide safe pill, breadcrumb subtype, run kbd; icon run with tooltip |
| <760 | Not supported | — | — | — | Show min-size notice or raise minimum |
| Height <600 | — | — | Collapsed by default | Compact | Attach as dialog; no fixed row minimums |

**Hard acceptance:** at 760×500, no primary action is clipped, no horizontal scroll appears, and the attach flow fits entirely within the window.

### 7.5 Mode and status vocabulary

| State | Chip label | Run button | Output status |
|---|---|---|---|
| Local idle | `Local sandbox` | `Run` | `Local VM · 5s · 256MB` |
| Local running | `Local sandbox · running` | `Stop` | `Running locally` |
| Attaching | `Attaching…` (spinner) | disabled, `Waiting` | `Connecting to Roblox` |
| Attached ready | `Roblox ready` | `Run in Roblox` | `Roblox · cooperative stop` |
| Attach failed | `Attach failed` | disabled | `Attach failed` with Retry |
| Detached | `Local sandbox` | `Run` | `Local VM · 5s · 256MB` |

Use one set of words. Never surface raw backend state IDs.

---

## 8. Proposed design system

### 8.1 Token architecture

Three layers:

```text
primitive      → raw values        → --mint-400: #86d7d4
semantic       → purpose aliases   → --color-accent: var(--mint-400)
component      → local decisions   → --button-primary-bg: var(--color-accent)
```

No raw hex in components. No page-specific color names.

### 8.2 Color tokens (tested pairs)

| Token | Value | Use | Contrast vs app bg |
|---|---|---:|---:|
| `--color-bg-app` | `#0b0e13` | Window canvas | — |
| `--color-bg-surface` | `#11161e` | Panels | — |
| `--color-bg-raised` | `#171e28` | Hover/raised rows | — |
| `--color-bg-editor` | `#0f141b` | Editor | — |
| `--color-border-subtle` | `#202733` | Dividers | — |
| `--color-border-strong` | `#2d3744` | Controls | — |
| `--color-text-primary` | `#e7ecf3` | Main text | 16.28:1 |
| `--color-text-secondary` | `#a9b4c2` | Secondary text | 9.20:1 |
| `--color-text-tertiary` | `#8592a3` | Metadata | 6.11:1 |
| `--color-text-muted` | `#7c8998` | Disabled/tertiary | 5.42:1 |
| `--color-accent` | `#86d7d4` | Brand/interactive | 11.68:1 |
| `--color-success` | `#84d3a3` | Success/connected | 10.89:1 |
| `--color-warning` | `#e6bd78` | Warning/unsaved | 10.97:1 |
| `--color-danger` | `#ef9a90` | Errors/destructive | 8.92:1 |
| `--color-info` | `#8fc3f0` | Information | 10.34:1 |

All values verified against `#0b0e13`; secondary contrast against `#171e28` remains ≥7.98:1. Use the accent for interaction and brand, not for success. Use the amber dot for unsaved/attention, matching the brand mark.

### 8.3 Type scale

| Role | Size | Weight | Line height | Use |
|---|---:|---:|---:|---|
| Display | 20 | 600 | 1.2 | Dialog title |
| Title | 16 | 600 | 1.3 | Section/dialog heading |
| Body | 13 | 400 | 1.45 | Default UI text |
| Label | 12 | 500 | 1.35 | Buttons, tabs, field labels |
| Meta | 11 | 400/500 | 1.4 | Status, breadcrumbs, counts |
| Micro | 10 | 500 | 1.3 | Kbd, timestamps only |
| Code | 14 (11–22) | 400 | 23 px | Monaco |
| Mono meta | 11 | 400 | 1.4 | PID, line/col, durations |

Fonts: `Segoe UI Variable Text` for UI, `Cascadia Code` for code/mono; `font-variant-numeric: tabular-nums` for all counts, times, PIDs, and line numbers. Avoid a second display font unless it is part of a proper brand system.

### 8.4 Spacing, radius, elevation, motion

- **Spacing:** 4, 8, 12, 16, 20, 24, 32, 40. Use 2/6 only for optical corrections documented in the component.
- **Radius:** 4 px controls, 6 px panels/menus, 10 px dialogs, 999 px status pills only.
- **Elevation:** 0 flat panels, 1 raised rows/menus, 2 dialogs/popovers, 3 tooltips. Tint shadows toward the app background, not pure black.
- **Motion:**

| Token | Value | Use |
|---|---|---|
| `--motion-fast` | 120 ms | Hover, focus, press |
| `--motion-base` | 180 ms | Tabs, toasts, status changes |
| `--motion-slow` | 240 ms | Dialog/sheet entrance |
| `--ease-out` | `cubic-bezier(.2,.8,.2,1)` | Entering |
| `--ease-in` | `cubic-bezier(.4,0,1,1)` | Exiting |

Animate only `opacity` and `transform`. Never animate pane widths or editor layout. Respect reduced motion with 0 ms.

### 8.5 Component inventory and states

Build these primitives before adding another feature page:

| Component | Required states |
|---|---|
| Button (`primary`, `secondary`, `ghost`, `danger`) | default, hover, active, focus, disabled, loading |
| IconButton (24/28/32) | default, hover, active, focus, disabled, tooltip |
| Tabs (editor/panel) | default, hover, active, focus, dirty, closable |
| Tree row | default, hover, selected, focused, expanded, loading |
| Status chip | local, attaching, ready, failed, detached, running |
| Dialog/Sheet | open, closing, error, loading, focus trap, Escape |
| Toast/Banner | info, success, warning, error, action, dismiss |
| Select/Listbox | default, open, hover, selected, disabled, error |
| Split pane | default, hover, dragging, keyboard focus |
| Tooltip | hidden, visible, delayed, keyboard-triggered |
| Field | label, hint, error, disabled, focus |
| Kbd | default, on-dark |

State specs should live in CSS or component tokens, not be re-invented per screen.

---

## 9. Screen-by-screen recommendations

### 9.1 Titlebar

- Brand lockup with the real mark and `Exeki External`.
- One runtime status chip with popover details.
- Proper window controls or native decorations.
- Help/About opens a dialog, not a toast.
- Remove the duplicate center status.
- Add a dirty-state window title: `Exeki External — {workspace} — {file} •`.

### 9.2 Workspace bar

- Workspace crumb is a real switcher with recent workspaces; remove the inert chevron.
- Primary “Open workspace” remains; remove duplicate entries from the tree root/empty state or make them contextual.
- Add Save/Save As with clear disabled states.
- Add a layout menu (toggle explorer, output, word wrap) rather than scattering these.

### 9.3 Explorer

- Real folder tree with expand/collapse, indentation, refresh, and keyboard navigation.
- Root row is not a nested button; use a treeitem + separate actions.
- Empty state fits at 500 px height and keeps the primary CTA visible.
- API list is mode-aware: local `print`, `warn`; attached adds `loadstring`, `HttpGet`.
- Footer note is truthful per mode.
- Add a subtle loading skeleton, error banner with Retry, and a recent-workspace list.

### 9.4 Tabs

- Proper tablist semantics and arrow-key navigation.
- Close button is a real 24×24 control, always visible on active/focus, keyboard accessible.
- Overflow menu and scroll buttons; no hidden-scrollbar trap.
- Unique untitled names; dirty dot plus accessible “unsaved” label.
- Middle-click close, `Ctrl+W`, `Ctrl+Shift+T`, context menu (Close, Close Others, Copy Path, Reveal).
- Focus editor after new tab/open.

### 9.5 Editor

- Add cursor line/column, selection count, encoding/line endings derived from the file, and language.
- Add word-wrap/tab-size/line-number settings.
- Add compile/runtime markers and click-to-line.
- Add find/replace shortcuts and a command palette.
- Keep the existing Monaco theme; extract its colors from the same token source.

### 9.6 Run controls

- One button with explicit states: `Run`, `Running`, `Stop`, `Waiting for Roblox`, `Open a file`.
- Disable and explain when no tab or not ready.
- Show run mode and limits next to the button, not in three other places.
- Add a run-duration indicator and a stop-pending state.

### 9.7 Attach flow

Replace the inline bar with a dialog/sheet:

1. **Select client:** process list with version, PID, path, last seen; Refresh; empty/loading/error states.
2. **Attach:** progress timeline (`Launching injector → Mapping payload → Connecting pipe → Resolving ScriptContext → Ready`), Cancel.
3. **Ready:** client/version/profile, Detach, “Run in Roblox” enabled.
4. **Failed:** human summary, expandable detail, Retry, Detach, link to troubleshooting.

Truthful copy, no “no DLL/PE” claim. Keep the panel open while attaching.

### 9.8 Output panel

- Header: Console / Problems, filter, copy, clear, hide.
- Run header: start time, mode, source file, duration, status.
- Console: auto-scroll, pause-on-scroll, jump-to-latest, timestamps, level glyphs, search.
- Problems: grouped list with line/column, message, click-to-reveal; empty state with “Run a script to see diagnostics.”
- Clear with undo; 400-line cap surfaced as “Showing last 400 lines.”
- Resizable height; persisted.
- Add a bounded run history later, not in the first pass.

### 9.9 Settings

- Editor: font size, font family (system/mono), tab size, word wrap, line numbers, minimap.
- Output: timestamps, auto-scroll, max lines, clear on run.
- Appearance: reduced motion (system/on/off), density (comfortable/compact), theme (dark/dim; light later).
- Workspace: restore last session, recent list, default save location.
- About: version, build, profile, license, docs, reset defaults.
- Persist via the existing preferences command; add schema versioning.

### 9.10 Toast/banner system

- Severity + icon + message + optional action + dismiss.
- 4 s auto-dismiss for success/info; persistent for errors until dismissed or retried.
- Queue, do not overwrite.
- `aria-live="polite"` for status; `role="alert"` for errors.
- 24×24 dismiss target; pause timers on hover/focus.

---

## 10. Responsive implementation plan

1. Replace fixed grid columns with tokens:
   `grid-template-columns: var(--rail-width) var(--explorer-width) minmax(0, 1fr);`
   `grid-template-rows: minmax(0, 1fr) var(--output-height);`
2. Remove `minmax(180px, 1fr)`/`minmax(150px, 1fr)` hard floors; use `minmax(0, 1fr)` and let children scroll.
3. Add a real split-pane component with pointer and keyboard resizing; persist via preferences.
4. Add media/container breakpoints:
   - ≤1080: explorer 200, output 170, hide tagline.
   - ≤900: explorer overlay/collapsed, hide safe pill, compact titlebar, output 150.
   - ≤800 or height ≤540: output collapsed by default, hide breadcrumb subtype, icon-only run with tooltip, hide `kbd` hints.
   - Test at 760×500, 820×560, 900×600, 1180×780, 1440×900, 1920×1080, and 125/150% scaling.
5. Convert the attach bar to a dialog/sheet so it cannot alter the main grid height.
6. Ensure every panel has `min-height: 0`, `overflow: auto`, and a visible scrollbar when needed.
7. Add a min-size guard: if the window is below 760×500, show a “Window too small” panel rather than clipping controls.
8. Persist window size/position/maximized state and pane sizes.

---

## 11. Accessibility implementation plan

- **Semantics:** tablist/tab/tabpanel for editor and output; tree/treeitem for explorer; dialog/sheet for attach; log/status for console; proper headings.
- **Focus:** visible 2 px ring; focus editor on launch/new tab; focus first field in dialogs; return focus on close; focus trap in dialogs; `Escape` closes overlays.
- **Targets:** every interactive element ≥24×24 CSS px; primary actions ≥32×32; window controls ≥32 px tall; tab close ≥24 px.
- **Keyboard:** complete map (see §12); arrow keys in tabs/tree; `Home`/`End`; `Ctrl+Tab`; `Ctrl+W`; `Ctrl+Shift+T`; `F6` cycles panes; `F1/?` shortcut sheet.
- **Screen reader:** accessible names for all icon-only controls; “unsaved” in tab names; announce run state once; announce errors via `role="alert"`; do not announce every console line.
- **Contrast:** AA for all meaningful text; use 7:1 target for 11 px metadata; verify disabled text is still legible (3:1 against adjacent colors for UI components).
- **Motion:** honor `prefers-reduced-motion`; add an in-app toggle; no essential information conveyed only by animation.
- **High contrast/forced colors:** test Windows High Contrast; ensure borders and focus remain visible; use system colors where possible.
- **Text scaling:** test 125/150/200%; no clipped labels; allow wrapping in status rows.
- **Dialogs:** replace `window.confirm` with a themed modal; list dirty files; offer Save All / Discard / Cancel.

---

## 12. Keyboard map (target)

| Shortcut | Action |
|---|---|
| `Ctrl+S` | Save active file |
| `Ctrl+Shift+S` | Save As |
| `Ctrl+N` | New file |
| `Ctrl+O` | Open file |
| `Ctrl+Shift+O` | Open workspace |
| `Ctrl+Enter` | Run |
| `Shift+F5` | Stop |
| `Ctrl+W` | Close tab |
| `Ctrl+Shift+T` | Reopen closed tab |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | Next/previous tab |
| `Alt+1…9` | Jump to tab |
| `Ctrl+B` | Toggle explorer |
| `Ctrl+J` | Toggle output panel |
| `Ctrl+K` | Command palette |
| `Ctrl+P` | Quick open |
| `Ctrl+,` | Settings |
| `Ctrl+F` | Find in editor |
| `Ctrl+H` | Replace in editor |
| `F6` | Cycle panes |
| `F1` or `?` | Shortcut reference |
| `Escape` | Close overlay / cancel attach |

Global shortcuts must not fire while typing inside Monaco unless intended; the current global `keydown` listener should check `event.defaultPrevented` and target context.

---

## 13. Workflow fixes

### Open workspace

- One primary entry point.
- Recent workspaces in the switcher, with timestamps.
- Loading skeleton; error banner with Retry.
- If tabs are open and dirty, prompt before switching or keep tabs and show roots.
- Persist last workspace and restore on launch (opt-in).

### Open/save file

- Open file dialog starts in the workspace root.
- Save uses a default filename and remembers the last directory.
- Surface save success in the status bar.
- Add Save As and “Reveal in Explorer.”
- Derive encoding/line endings; do not hardcode UTF-8/LF.

### Run

- Snapshot source at run start and display “snapshot” in the run header.
- Disable run when no file or not ready; show why.
- Show clear running/stopping states.
- Associate output with the run and file.
- Stop failures are inline errors with a retry.

### Attach

- State machine + dialog/sheet.
- Process discovery with loading/empty/error.
- Progress timeline and cancel.
- Retry on failure.
- Ready state with client/version/profile.
- Detach with a note that in-game scripts may continue.

### Close/discard

- Themed dialog; list dirty tabs.
- Save All / Discard All / Cancel.
- Per-tab undo for close.
- Draft recovery for untitled tabs.

---

## 14. Content source of truth

Create a single module, e.g. `src/content/runtimeCopy.ts`:

```ts
type Mode = "local" | "attaching" | "ready" | "failed" | "detached";

export const runtimeCopy: Record<Mode, {
  label: string;
  status: string;
  limits: string;
  apis: string[];
  privacy: string;
  help: string;
}> = { ... };
```

Rules:

- No runtime claim is written inline in JSX.
- Every mode has `label`, `status`, `limits`, `apis`, `privacy`, `help`.
- Tests snapshot the copy for each mode.
- The README and UI share the same vocabulary.
- When a backend capability changes, one file changes.

---

## 15. Motion and micro-interaction plan

1. Add motion tokens and a reduced-motion toggle.
2. Hover: background/border/foreground transition 120 ms ease-out.
3. Press: `transform: translateY(1px)` or `scale(.98)` for buttons; do not shift layout.
4. Tabs: active indicator grows from the center or fades in; keep 150–180 ms.
5. Panels: fade/slide 180 ms; do not animate the editor width.
6. Toast: 4 px rise + fade 180 ms in, 120 ms out.
7. Dialog/sheet: scale 0.98 + fade 180–240 ms; backdrop fade.
8. Status chip: crossfade label/icon 150 ms; no bouncing.
9. Scroll-to-latest: smooth only if reduced motion is off.
10. No perpetual animation, no glow, no gradient sheen.

---

## 16. Performance and architecture plan

### Immediate

- Fix listener churn: stable `keydown` handler with refs; `tabsRef` for close-request.
- Isolate editor state: keep Monaco content in a tab store or editor-local state; avoid re-rendering the tree/output on every keystroke.
- Memoize `FileRow`, `Tab`, `OutputLine`, and tree sections.
- Add `React.memo` only where measurement shows a win; avoid blanket memoization.

### Structural

- Split `App.tsx` into:
  - `components/primitives/*` (Button, IconButton, Tabs, Dialog, Toast, Tooltip, Kbd, StatusChip, SplitPane)
  - `features/workspace/*` (Explorer, TabStrip, EditorPane)
  - `features/runtime/*` (RunControls, OutputPanel, Problems, AttachDialog)
  - `features/settings/*`
  - `hooks/*` (usePreferences, useRuntimeStatus, useAttachFlow, useConsole)
  - `content/runtimeCopy.ts`
  - `styles/tokens.css`, `styles/base.css`, `styles/components.css`
- Add an ErrorBoundary with a “Reload UI” action and diagnostics.
- Add a small state machine for attach/run (`idle/running/stopping/...`).
- Add a preferences schema version and migration.
- Add a test stack: Vitest + React Testing Library + axe-core; Playwright or Tauri WebDriver for E2E.
- Add visual snapshots at the target viewports.

### Budgets

- Editor typing: no visible lag at 60 fps on the target machine.
- Run output: 400 lines renders in under 100 ms; auto-scroll does not jank.
- Startup: shell interactive before Monaco finishes; Monaco skeleton already exists.
- Bundle: keep Monaco local; lazy-load settings/dialogs; check bundle size in CI.
- No console errors/warnings in production paths.

---

## 17. Phased roadmap

### Phase 0 — Trust and correctness (1–2 days)

| # | Task | Files | Acceptance |
|---|---|---|---|
| 0.1 | Fix mojibake and encoding labels | `App.tsx` | Scan clean; glyphs render |
| 0.2 | Correct all runtime/safety copy | `App.tsx`, `executor.rs` strings | No claim contradicts behavior |
| 0.3 | Brand lockup in titlebar + About stub | `App.tsx`, CSS, SVG | “Exeki External” visible |
| 0.4 | Fix nested button and tab close semantics | `App.tsx` | No React warning; close works by keyboard |
| 0.5 | Attach retry + run gating | `App.tsx` | Failed attach can retry; run disabled when invalid |
| 0.6 | Console auto-scroll + clear undo | `App.tsx` | Newest line visible; clear recoverable |
| 0.7 | New-tab/launch focus | `App.tsx` | Typing works immediately |
| 0.8 | Min-size clipping hotfix | CSS | 760×500 primary actions reachable |

**Exit:** no console errors, no false copy, branding visible, no clipped primary actions at 760×500.

### Phase 1 — Shell and system (4–6 days)

| # | Task | Acceptance |
|---|---|---|
| 1.1 | Tokenize color/type/spacing/radius/motion/z-index | ≥90% of CSS uses tokens; no raw hex in components |
| 1.2 | Raise type floor and fix contrast | No meaningful label <11 px; AA pass |
| 1.3 | Windows-correct titlebar/window controls | Targets ≥32 px; predictable behavior |
| 1.4 | One runtime status chip + vocabulary | No duplicate/conflicting status |
| 1.5 | Attach dialog/sheet with states | Select/attach/progress/error/retry/ready |
| 1.6 | Responsive grid + collapse + resizable panes | 760×500 and 1440×900 pass |
| 1.7 | Window title + geometry persistence | Restores size/position; dirty title |

**Exit:** The shell feels authored and stable at all supported sizes; no layout shift from attach.

### Phase 2 — Core workflows (7–10 days)

| # | Task | Acceptance |
|---|---|---|
| 2.1 | Console run headers, auto-scroll, copy, filter, clear undo | 200-line run behaves correctly |
| 2.2 | Problems list + Monaco markers + click-to-line | Error navigates to exact line |
| 2.3 | Tab UX: overflow, close, reopen, context menu, unique names | Keyboard/pointer complete |
| 2.4 | Settings panel + persistence | All settings survive restart |
| 2.5 | Command palette + quick open | `Ctrl+K`/`Ctrl+P` work |
| 2.6 | Toast/banner severity system | Errors persist; success auto-dismisses |
| 2.7 | File tree folders, refresh, keyboard nav | Folders collapse/expand; arrows work |
| 2.8 | Empty/loading/error states for all async flows | No dead ends |

**Exit:** Core tasks are keyboard-completable; errors are actionable; settings are real.

### Phase 3 — Accessibility and depth (4–6 days)

| # | Task | Acceptance |
|---|---|---|
| 3.1 | Tab/tree/dialog/live-region semantics | Axe clean; manual SR pass |
| 3.2 | Target size + focus ring + tooltips | All targets ≥24 px; focus visible |
| 3.3 | High contrast + forced colors | Windows HC pass |
| 3.4 | Reduced-motion setting | System/on/off, all motion gated |
| 3.5 | Draft recovery + close undo | Untitled work recoverable |
| 3.6 | Recent workspaces/files picker | Recent list works and orders correctly |

**Exit:** WCAG 2.2 AA baseline; keyboard-only path to run/attach/save.

### Phase 4 — Architecture and QA (6–10 days)

| # | Task | Acceptance |
|---|---|---|
| 4.1 | Split monolith into components/features/hooks | No 400-line component |
| 4.2 | Remove listener churn and keystroke-wide rerenders | Profiler confirms |
| 4.3 | Add ErrorBoundary + reload UI | No white screen |
| 4.4 | Unit/component/E2E/visual tests | Critical flows covered |
| 4.5 | Encoding/BOM/lint CI checks | CI fails on regressions |
| 4.6 | Bundle/build checks | No avoidable size regressions |

**Exit:** Tested, modular, and safe to extend.

### Phase 5 — Polish (2–3 days)

| # | Task | Acceptance |
|---|---|---|
| 5.1 | Motion tokens and micro-interactions | Feels responsive; reduced motion clean |
| 5.2 | Final brand pass (About, empty states, favicon) | Brand consistent |
| 5.3 | Visual regression snapshots | 760/900/1180/1440 baselines |
| 5.4 | Release checklist + docs screenshots | Ready to ship |

**Total estimate:** ~24–37 engineer-days, parallelizable between design-system and workflow work.

---

## 18. QA and release gate

### Functional matrix

| Flow | Local | Attached | Failure |
|---|---|---|---|
| Open workspace | ✓ | ✓ | invalid/permission |
| Open file | ✓ | ✓ | unreadable |
| Edit/save | ✓ | ✓ | read-only |
| Run | ✓ | ✓ | compile/runtime/limit |
| Stop | ✓ | ✓ | cooperative failure |
| Attach | — | ✓ | no process/error/retry |
| Detach | — | ✓ | in-game script continues |
| Close with dirty tabs | ✓ | ✓ | Save/Discard/Cancel |

### Visual matrix

- 760×500, 820×560, 900×600, 1180×780, 1440×900, 1920×1080.
- 100%, 125%, 150%, 200% Windows scaling.
- Attach dialog open, console full, Problems populated, settings open, toast stack, empty states.
- Both maximized and restored.

### Accessibility checks

- Keyboard-only run, save, close, attach, settings.
- Screen reader: tabs, tree, dialog, status announcements.
- Contrast: body, meta, disabled, focus, error, success.
- Target sizes: all interactive elements.
- Reduced motion: no transitions, no auto-scroll animation.
- Windows High Contrast.

### Content truth checklist

- Every mode's API list matches runtime.
- Every timeout/limit matches implementation.
- Privacy statement is conditional and accurate.
- No “no DLL/PE” or “does not connect” claims.
- Error copy includes a recovery path.

### Performance checks

- Typing at 60 fps with a 500-line file.
- 400 output lines render quickly.
- Resizing panes does not reflow the editor.
- No listener leaks after opening/closing 50 tabs.
- Startup shell appears before Monaco finishes.

### Release gate

- Zero mojibake/BOM findings.
- Zero React console warnings/errors.
- No dead controls.
- 760×500 pass.
- AA contrast pass.
- Keyboard-complete core flows.
- Attach retry works.
- All runtime copy truthful.

---

## 19. Risks and decisions

| Decision | Recommendation | Why |
|---|---|---|
| Native vs custom titlebar | Native first; custom only with Windows controls + Snap Layouts plan | Reliability and platform trust |
| Minimum window | Keep 760×500 if adaptive collapse is implemented; otherwise raise to 840×560 | A supported size must work |
| Brand casing | Wordmark `exeki`, product `Exeki External`, qualifier `EXTERNAL` | Preserves identity while making the product name visible |
| Attach placement | Modal/sheet | No layout shift; room for states and copy |
| Search scope | Quick open first; workspace search later | Quick open is the higher-value workflow |
| Theme scope | Dark-first; dim/high-contrast before light | Matches product and avoids scope creep |
| Run history | After console model is stable | Avoid premature data model |
| Autosave | Draft recovery, not silent file writes | Respect explicit-save semantics |
| Font | System UI + Cascadia Code; no licensed display font yet | Zero licensing risk and native feel |
| Component library | Build 10 primitives; do not adopt a full design system that fights the dark shell | Keep visual control while gaining consistency |

---

## 20. Backlog after launch

- Workspace-wide search and replace.
- Bounded run history with per-run output.
- Split editor and multi-root workspaces.
- LSP/type checking, go-to-definition, formatter.
- Debugger hooks.
- Import/export workspace bundles.
- Theme variants and localization.
- Update channel UI and signed auto-update.
- Optional crash reporting with informed opt-in.

---

## Appendix A — Findings register

| ID | Severity | Finding | Evidence | Status |
|---|---|---|---|---|
| BR-01 | P0 | Product name absent from titlebar | `App.tsx:362`, `tauri.conf.json:22` | Open |
| BR-02 | P0 | Generic Lucide mark instead of brand SVG | `App.tsx:362`; unused `icons/exeki.svg` | Open |
| BR-03 | P1 | No About dialog | — | Open |
| BR-04 | P1 | No favicon | `index.html` | Open |
| BR-05 | P1 | Naming inconsistency | `exeki` / `Exeki External` / `Luau studio` | Open |
| CP-01 | P0 | Help claims no Roblox connection | `App.tsx:364` | Open |
| CP-02 | P0 | “No DLL/PE injection” contradicts README | `App.tsx:368`, `executor.rs:353` | Open |
| CP-03 | P0 | “No filesystem or network access” false when attached | `App.tsx:387` | Open |
| CP-04 | P0 | “30s timeout” false | `App.tsx:406` | Open |
| CP-05 | P0 | Privacy claim overbroad | `App.tsx:412` | Open |
| CP-06 | P1 | Raw backend state strings | `App.tsx:368` | Open |
| CP-07 | P1 | Raw `String(error)` toasts | multiple | Open |
| CP-08 | P1 | PID-first process labels | `App.tsx:368` | Open |
| ENC-01 | P0 | Four mojibake strings | `App.tsx:375,394,396,398` | Fixed |
| ENC-02 | P1 | Six BOMs | source/config/docs | Open |
| ENC-03 | P1 | No encoding gate | — | Open |
| IA-01 | P0 | Dead Search/Settings/Explorer/chevron | `App.tsx:367,372-375` | Open |
| IA-02 | P0 | Status duplicated six ways | multiple | Open |
| IA-03 | P1 | Attach inline bar shifts layout | `App.tsx:368` | Open |
| IA-04 | P1 | Workspace switching split | header/tree/empty | Open |
| IA-05 | P1 | Recent workspaces buried | `App.tsx:385` | Open |
| IA-06 | P1 | No command palette/quick open | — | Open |
| LAY-01 | P0 | 760×500 clips actions | CSS grid + `tauri.conf.json:19-20` | Open |
| LAY-02 | P1 | Fixed explorer/output sizes | `styles.css:67-69` | Open |
| LAY-03 | P1 | No adaptive collapse | `styles.css:183-188` | Open |
| LAY-04 | P1 | Hidden tab overflow | `styles.css:105-106` | Open |
| LAY-05 | P1 | No window geometry persistence | `tauri.conf.json:17-23` | Open |
| TY-01 | P0 | 9 px core labels | `styles.css` multiple | Open |
| TY-02 | P1 | No type scale | 9/10/11/14/16 only | Open |
| TY-03 | P1 | Mixed casing | multiple | Open |
| TY-04 | P1 | No tabular figures | status/console | Open |
| CLR-01 | P1 | Four contrast failures | measured pairs | Open |
| CLR-02 | P1 | Accent overload | teal everywhere | Open |
| CLR-03 | P1 | No `color-scheme` | `:root` | Open |
| CLR-04 | P2 | 150 unique hex colors | `styles.css` | Open |
| ICO-01 | P1 | Window controls 10 px/no glyphs | `styles.css:50` | Open |
| ICO-02 | P1 | Sub-24 px targets | tab close, tree tool, font controls | Open |
| ICO-03 | P1 | Inconsistent icon sizes/strokes | `App.tsx` | Open |
| ICO-04 | P1 | Clear icon is `Activity` | `App.tsx:402` | Open |
| A11Y-01 | P0 | Nested button | `App.tsx:380` | Open |
| A11Y-02 | P0 | Tab close inaccessible | `App.tsx:392` | Open |
| A11Y-03 | P1 | Tabs lack roles/aria-selected | `App.tsx:392,402` | Open |
| A11Y-04 | P1 | Tree lacks roles/keyboard | `App.tsx:381-384` | Open |
| A11Y-05 | P1 | No live run announcements | — | Open |
| A11Y-06 | P1 | 1 px focus ring | `styles.css:31` | Open |
| A11Y-07 | P1 | No skip link | — | Open |
| A11Y-08 | P1 | No reduced-motion setting | `App.tsx:120-131` | Open |
| A11Y-09 | P1 | `window.confirm` for discard | `App.tsx:137,153` | Open |
| WF-01 | P0 | Attach failure dead end | `App.tsx:368` | Open |
| WF-02 | P0 | Run allowed when invalid | `App.tsx:394` | Open |
| WF-03 | P0 | Problems tab doesn't list problems | `App.tsx:404` | Open |
| WF-04 | P0 | Console no auto-scroll | `App.tsx:401-405` | Open |
| WF-05 | P1 | New tab doesn't focus editor | `App.tsx:291-295` | Open |
| WF-06 | P1 | Duplicate untitled names | `App.tsx:293` | Open |
| WF-07 | P1 | Clear output no undo | `App.tsx:402` | Open |
| WF-08 | P1 | Save feedback hidden in console | `App.tsx:210` | Open |
| WF-09 | P1 | No draft recovery | — | Open |
| CON-01 | P1 | No copy/filter/export | output panel | Open |
| CON-02 | P1 | No run separators/duration | output panel | Open |
| CON-03 | P1 | `RuntimeEvent.line` dropped | `App.tsx:21,72` | Open |
| CON-04 | P1 | No Monaco markers | `App.tsx:316-358` | Open |
| CON-05 | P1 | Silent 400-line truncation | `App.tsx:74-75` | Open |
| MOT-01 | P1 | No transitions/pressed states | CSS | Open |
| MOT-02 | P1 | No motion tokens | CSS | Open |
| PERF-01 | P1 | Global listener re-registers each render | `App.tsx:142-150` | Open |
| PERF-02 | P1 | Close listener re-registers per keystroke | `App.tsx:133-140` | Open |
| PERF-03 | P1 | Whole app re-renders per keystroke | `App.tsx:152` | Open |
| PERF-04 | P1 | No ErrorBoundary | — | Open |
| PERF-05 | P1 | No tests | — | Open |
| PLAT-01 | P1 | Custom chrome/platform mismatch | `tauri.conf.json:22` | Open |
| PLAT-02 | P1 | Static window title | — | Open |
| DS-01 | P2 | 150 colors / no tokens | `styles.css` | Open |
| DS-02 | P2 | 9 radii / 41 heights / no spacing scale | `styles.css` | Open |
| DS-03 | P2 | No component layer | `App.tsx` monolith | Open |
| DS-04 | P2 | No z-index/elevation scale | `styles.css:172` | Open |

---

## Appendix B — Encoding scan result

Command run against first-party source, docs, config, and executor/worker files (excluding `vendor/`):

```text
src/App.tsx:375  A-minus mojibake  → fixed to A-
src/App.tsx:394  Ctrl/Enter mojibake → fixed to Ctrl+Enter
src/App.tsx:396  lambda mojibake → fixed to λ
src/App.tsx:398  A-minus mojibake → fixed to A-
BOMs: src/App.tsx, src/vite-env.d.ts, docs/external-bridge.md,
      index.html, README.md, package.json
```

Post-fix scan: **0 known mojibake sequences**. Remaining non-ASCII is intentional: `λ`, `·`, and typographic punctuation in docs.

Recommended CI check:

```text
- fail on bytes EF BB BF (BOM)
- fail on U+FFFD
- fail on known sequences: âˆ’, âŒƒ, â†µ, Î», Ã©, â€™, â€œ, â€”, ðŸ
- fail on raw C1 control characters
```

Preferred prevention:

- `.editorconfig` with `charset = utf-8`, `end_of_line = lf` (or the project's chosen convention), `insert_final_newline = true`.
- ASCII for shortcut labels (`Ctrl+Enter`, `A-`, `A+`).
- Icons for minus/plus instead of text glyphs.
- No BOM in any source/config/docs file.

---

## Appendix C — Quick wins vs. structural work

**Same-day wins**

- Brand lockup + product name.
- Truthful copy.
- Mojibake fixes (done).
- Nested button fix.
- Tab close button.
- Run gating + attach retry.
- Console auto-scroll.
- 760×500 hotfix.
- Window control hit areas.
- Font-size floor for key labels.

**One-week wins**

- Token layer.
- Type scale/contrast.
- Status consolidation.
- Attach dialog.
- Responsive collapse/resizers.
- Problems list + line markers.
- Toast system.
- Settings panel skeleton.
- Keyboard map.

**Structural**

- Component library and App split.
- Command palette/quick open.
- Search.
- Run history.
- Draft recovery.
- Test/visual regression suite.
- Native/custom chrome decision.

---

*End of audit. The fastest path to a product that feels intentional is Phase 0 plus the Phase 1 shell work: brand, truth, type, status, attach, and the 760×500 layout.*
