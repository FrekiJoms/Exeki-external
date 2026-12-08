// SEH-only translation unit: __try/__except cannot coexist with C++ EH
// unwinding in the same function (MSVC C2712). This file is compiled
// /EHs-c- and contains no C++ objects, so the guarded client call is safe.
#include <Windows.h>

#include <cstdint>

struct lua_State;

extern "C" __declspec(noinline) lua_State* exeki_call_get_lua_state_guarded(
    uint64_t getter_addr, uint64_t script_context, bool* faulted) {
    *faulted = false;
    using Getter = lua_State*(__fastcall*)(uint64_t, uint64_t*, uint64_t*);
    const auto getter = reinterpret_cast<Getter>(getter_addr);
    uint64_t null_identity = 0;
    uint64_t null_script = 0;
    lua_State* result = nullptr;
    __try {
        result = getter(script_context, &null_identity, &null_script);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *faulted = true;
        result = nullptr;
    }
    return result;
}
