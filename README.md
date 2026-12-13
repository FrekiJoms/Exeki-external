# Exeki External

Exeki is a Windows desktop Luau workspace. Scripts run by attaching to a running `RobloxPlayerBeta.exe` client and executing through an injected executor.

## Modes

### Local sandbox (not wired in the current build)

- A standalone sandboxed Luau worker exists in `src-tauri/worker/`, but the desktop host does not invoke it: every run in the current build goes through the Roblox attach path below. The limits previously enforced by that worker (fresh VM per run, bounded standard library, no host filesystem/process/network APIs) apply only if it is rewired.

### Roblox attach

- Select a running `RobloxPlayerBeta.exe` process from the desktop app.
- Exeki launches `exeki-injector.exe`, which manually maps `exeki-payload.dll` into the target process (no LoadLibrary loader entry).
- The injector uses thread hijack for bootstrap (`CreateRemoteThread` is not used). The payload initializes its own TLS/CRT, registers unwind metadata, erases PE headers after startup, and keeps executable memory as RX (no RWX image mapping).
- The payload connects back to Exeki over a local named pipe (`\\.\pipe\exeki-<pid>`). Commands and events are line-delimited JSON.
- Inside Roblox, the payload locates `ScriptContext` via `TaskScheduler`/`WaitingHybridScriptsJob`, resolves the client Luau state (`GetLuaStateForInstance`), and schedules execution on Roblox's task scheduler.
- Scripts are compiled with the vendored Roblox-patched Luau compiler/encoder, loaded into a sandboxed thread with elevated capabilities for the executor thread, and deferred via `task.defer`.
- Executor globals exposed to attached scripts include `print`/`warn`, `loadstring`/`load` (compile-from-source), and `HttpGet`/`httpget` (synchronous WinHTTP GET; http/https only, 15s timeout, 4 MiB response limit). Use `loadstring(HttpGet(url))()` for remote-script loaders; the Roblox `game:HttpGet` userdata method is not shimmed.
- Detach closes the pipe and stops new commands. The mapped module is left idle (safe detach does not attempt to forcibly unmap code that the client may still reference).

## Safety / risk notes

- This mode is for use on clients you control. Using script executors/modification tools may violate Roblox Terms of Use and can result in account or client enforcement.
- The anti-detection measures are best-effort engineering controls (manual map, header erase, no RWX, thread hijack bootstrap, static CRT, pipe-only IPC). They do not guarantee invisibility or safety against Hyperion or future client updates.
- Bundled runtime profiles target `RobloxPlayerBeta.exe` `version-70bb79661b974de9` (`0.750.0.7502041`) and `version-a6be0dc9d0dd480e` (`0.749.0.7491426`); attach selects the profile whose pinned client version matches the selected process and fails on mismatch. After Roblox updates, refresh the profile JSON files under `src-tauri/executor/profiles/`.

## Requirements

- Windows 11 x64 with WebView2 Runtime.
- For local builds: Node.js 22.12+, Rust 1.94+ (MSVC target), Visual Studio C++ Build Tools, CMake 3.21+, Git.
- This repo is configured to build/package in GitHub Actions (`.github/workflows/windows.yml`).

## Build

Local (requires toolchain):

```powershell
cmake -S src-tauri/executor -B src-tauri/executor/build -A x64 -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build src-tauri/executor/build --config Release --parallel
ctest --test-dir src-tauri/executor/build -C Release --output-on-failure
Copy-Item src-tauri/executor/build/Release/exeki-injector.exe src-tauri/executor/exeki-injector.exe -Force
Copy-Item src-tauri/executor/build/Release/exeki-payload.dll src-tauri/executor/exeki-payload.dll -Force
Copy-Item src-tauri/executor/profiles/roblox-0.749.json src-tauri/executor/roblox-0.749.json -Force
Copy-Item src-tauri/executor/profiles/roblox-0.750.json src-tauri/executor/roblox-0.750.json -Force
npm ci
npm run build
npm run tauri -- build
```

Equivalently, run `scripts/build-windows.ps1`, which performs the executor
build, self-test, artifact copies, and packaging above.

CI: push to `main` or run the Windows workflow manually. The NSIS installer is uploaded as the `exeki-windows-nsis` artifact.

## Runtime limits

- Source: 1 MiB max.
- Output: 1 MiB / 2,000 events max.
- Roblox attach: remote execution has no local 5-second worker kill; cancellation is cooperative (the payload sets a cancel flag observed by run wrappers). There is no local-sandbox execution in the current build (see Modes).

## License

Exeki is available under the MIT License. Luau is used under its upstream license; see `LICENSES/Luau-LICENSE.txt`.

