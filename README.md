# Exeki External

Exeki is a Windows desktop Luau workspace. It can run scripts in a local sandboxed Luau worker, or attach to a running `RobloxPlayerBeta.exe` client and execute scripts through an injected executor.

## Modes

### Local sandbox

- Each run starts a fresh Luau VM in a separate worker process.
- Scripts get `print`, `warn`, `loadstring`/`load` (compile-from-string only), and a bounded standard library (`table`, `string`, `math`, `utf8`, `bit32`).
- No host filesystem, process, network, or game-client APIs are exposed. `HttpGet`/`httpget` are present as explicit stubs that return an error in this mode.
- Source is limited to 1 MiB, output to 1 MiB / 2,000 events, execution to 5 seconds, and the worker runs under a 256 MB Windows Job Object.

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
- The bundled runtime profile targets `RobloxPlayerBeta.exe` `version-a6be0dc9d0dd480e` (`0.749.0.7491426`). After Roblox updates, refresh `src-tauri/executor/profiles/roblox-0.749.json`.

## Requirements

- Windows 11 x64 with WebView2 Runtime.
- For local builds: Node.js 22.12+, Rust 1.94+ (MSVC target), Visual Studio C++ Build Tools, CMake 3.21+, Git.
- This repo is configured to build/package in GitHub Actions (`.github/workflows/windows.yml`).

## Build

Local (requires toolchain):

```powershell
cmake -S src-tauri/worker -B src-tauri/worker/build -A x64 -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build src-tauri/worker/build --config Release --parallel
cmake -S src-tauri/executor -B src-tauri/executor/build -A x64 -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build src-tauri/executor/build --config Release --parallel
ctest --test-dir src-tauri/executor/build -C Release --output-on-failure
npm ci
npm run build
npm run tauri -- build
```

CI: push to `main` or run the Windows workflow manually. The NSIS installer is uploaded as the `exeki-windows-nsis` artifact.

## Runtime limits

- Source: 1 MiB max.
- Output: 1 MiB / 2,000 events max.
- Local sandbox: 5 second wall-clock limit, 256 MB worker memory limit.
- Roblox attach: remote execution has no local 5-second worker kill; cancellation is cooperative (the payload sets a cancel flag observed by run wrappers).

## License

Exeki is available under the MIT License. Luau is used under its upstream license; see `LICENSES/Luau-LICENSE.txt`.

