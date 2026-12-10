// SEH-guarded client-getter call with real structured-exception unwinding.
//
// This TU is compiled /EHs-c- (see CMakeLists.txt, same treatment as
// bootstrap.cpp), so __try/__except is legal here while the rest of the
// payload builds /EHsc. A fault inside a stale/wrong getter RVA unwinds
// through .pdata, restoring callee-saved registers before control returns
// to the caller.
//
// The previous vectored-handler approach rewrote RIP/RSP to the faulting
// frame's return slot. That abandons the call without restoring the
// registers the getter may already have clobbered, so the caller resumed
// with a violated ABI — a hang/crash far more often than a clean reject,
// and a prime suspect for warmup threads wedging mid-getter-trial.
#include <Windows.h>

#include <cstdint>

struct lua_State;

extern "C" lua_State* exeki_call_get_lua_state_guarded(uint64_t getter_addr, uint64_t script_context, bool* faulted) {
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
