// Runtime-configurable replacements for the offsets that YuB-X hardcodes.
//
// The injected payload lives inside RobloxPlayerBeta.exe, so the Luau VM must
// use Roblox's own sentinel objects (the empty hash node used by tables and the
// nil TValue returned by API calls). Using this module's own sentinels would
// make Roblox's table resize/free paths write through memory it did not
// allocate. The payload sets these pointers before it touches the VM.
#pragma once

#include <cstdint>

struct lua_State;

namespace Offsets::Luau {
inline uintptr_t LuaO_NilObject = 0;
inline uintptr_t LuaH_DummyNode = 0;
inline uintptr_t OpcodeLookupTable = 0;
}  // namespace Offsets::Luau

namespace Roblox {
// Roblox's own Luau interpreter entry point. The vendored VM is used only for
// parsing, object allocation, and dispatch into the client; the actual opcode
// loop must run through the client's Luau_Execute implementation.
inline void (*Luau_Execute)(lua_State* L) = nullptr;
}  // namespace Roblox

namespace ExekiLuau {
inline void SetRuntimeOffsets(uintptr_t nil_object, uintptr_t dummy_node, uintptr_t opcode_table,
                              uintptr_t luau_execute) {
    Offsets::Luau::LuaO_NilObject = nil_object;
    Offsets::Luau::LuaH_DummyNode = dummy_node;
    Offsets::Luau::OpcodeLookupTable = opcode_table;
    Roblox::Luau_Execute = reinterpret_cast<void (*)(lua_State*)>(luau_execute);
}
}  // namespace ExekiLuau
