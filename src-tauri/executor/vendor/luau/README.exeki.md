# Vendored Luau (Roblox-patched)

This directory vendors the Luau source used by Exeki's Roblox executor payload.

Source basis: YuB-X public Luau tree (Roblox-compatible VM/compiler layout), copied into this repository so GitHub Actions builds are reproducible.

Local Exeki patches:

- `Roblox/Offsets.hpp`: runtime offset pointers (`LuaO_NilObject`, `LuaH_DummyNode`, `OpcodeLookupTable`, `Luau_Execute`) set by the payload before VM use.
- `VM/src/lobject.h`: `luaO_nilobject` resolves through the runtime nil-object pointer instead of a hardcoded module-local sentinel.
- `VM/src/ltable.cpp`: `dummynode` resolves through the runtime dummy-node pointer instead of a hardcoded module-local sentinel.
- `VM/src/lvmexecute.cpp`: dispatches `luau_execute` through the runtime `Roblox::Luau_Execute` pointer (Roblox client implementation) instead of a hardcoded address.

The payload validates offsets and sentinel bytes before execution. Refresh offsets when the Roblox client version changes.
