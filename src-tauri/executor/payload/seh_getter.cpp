// SEH-only translation unit (.c semantics via /TC): __try/__except cannot
// coexist with C++ exception handling in the same TU (MSVC C2712), so this
// file uses only C-style POD code and is compiled as C with /EHs-c-.
#include <Windows.h>

#include <stdint.h>
#include <stdbool.h>

struct lua_State;

typedef struct lua_State* (__fastcall *ExekiGetterFn)(uint64_t, uint64_t*, uint64_t*);

/* Intentionally no C++ objects, no templates, no exceptions in this TU. */
__declspec(noinline) struct lua_State* exeki_call_get_lua_state_guarded(
    uint64_t getter_addr, uint64_t script_context, bool* faulted) {
    *faulted = false;
    ExekiGetterFn getter = (ExekiGetterFn)(uintptr_t)getter_addr;
    uint64_t null_identity = 0;
    uint64_t null_script = 0;
    struct lua_State* result = (struct lua_State*)0;
    __try {
        result = getter(script_context, &null_identity, &null_script);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *faulted = true;
        result = (struct lua_State*)0;
    }
    return result;
}
