# External bridge (no DLL injection)

## What it is
- `exeki-external-host.exe` attaches to a live `RobloxPlayerBeta.exe` from outside the process.
- It never maps a DLL/PE into Roblox. It uses Win32 process memory APIs and a small remote-call stub.
- Luau is compiled in the host using the vendored Roblox-patched Luau compiler, then loaded through Roblox's own `luau_load` / `lua_resume`.
- Run output is observed by polling a global `__EXEKI_STATE` table written by a wrapped Luau chunk.

## Supported target
- Profile: `src-tauri/executor/profiles/roblox-0.749.json`
- Expected client: `version-a6be0dc9d0dd480e` (Roblox 0.749.*)

The app refuses to attach when the selected process version does not match the profile.

## Per-Roblox-update actions
1. Capture the new `RobloxPlayerBeta.exe` version (`version-...`).
2. Refresh offsets in a new profile: `task_scheduler`, `whjs_vtable`, `get_lua_state`, `opcode_table`, `jobs_begin/end`, `job_script_context`, `require_bypass`, `to_resume`, `luau_execute`, `nilobject/dummynode` as needed.
3. Revalidate signatures in `src-tauri/executor/external_host/main.cpp` (`luaE_newthread`, `Luau::luau_load`, `Luau::lua_resume`).
4. Rebuild and run the live test matrix on that exact client.
5. Commit the new profile; do not silently reuse an old profile.

## Live test matrix
- Attach -> `ready`.
- `print("hello")` produces output.
- Compile error is reported.
- Runtime error is reported.
- Cooperative stop: script printing in a loop stops after Stop.
- Silent infinite loop: timeout fires; message states script may still be running in-game; detach abandons bridge.
- Detach / reattach after joining a game.

## Known limits
- **Version-specific:** offsets/signatures must match the Roblox client.
- **Not undetectable:** thread hijack / remote VM calls are inherently unstable and may be detected or killed by Hyperion.
- **Cooperative stop:** stop sets a cancel flag checked at wrapper print/warn checkpoints. Tight loops with no output are not force-killed safely; detach abandons the bridge.
- **External only:** no DLL/PE injection, no in-client named pipe.
