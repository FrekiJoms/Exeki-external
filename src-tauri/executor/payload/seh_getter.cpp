// Guarded client-getter call via a vectored exception handler.
// MSVC forbids __try in any TU built with C++ EH (/EHsc), and the payload
// is built /EHsc throughout. A one-shot VEH that rewrites RIP to the call
// return address contains faults from a stale getter RVA without any SEH
// syntax, so this file compiles cleanly alongside the /EHsc payload.
#include <Windows.h>

#include <cstdint>

struct lua_State;

namespace {

struct GuardState {
    volatile bool active = false;
    volatile bool faulted = false;
};

GuardState g_guard;

LONG CALLBACK guarded_handler(EXCEPTION_POINTERS* info) {
    if (!g_guard.active || !info || !info->ContextRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    CONTEXT* ctx = info->ContextRecord;
    // Abandon the faulting call: return null (RAX=0) to the caller return
    // address currently on the stack, restoring RSP past the return slot.
    if (ctx->Rsp == 0) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t return_address = *reinterpret_cast<const uint64_t*>(ctx->Rsp);
    if (return_address == 0) return EXCEPTION_CONTINUE_SEARCH;
    ctx->Rax = 0;
    ctx->Rip = return_address;
    ctx->Rsp += sizeof(uint64_t);
    g_guard.faulted = true;
    return EXCEPTION_CONTINUE_EXECUTION;
}

}  // namespace

extern "C" lua_State* exeki_call_get_lua_state_guarded(uint64_t getter_addr, uint64_t script_context, bool* faulted) {
    *faulted = false;
    using Getter = lua_State*(__fastcall*)(uint64_t, uint64_t*, uint64_t*);
    const auto getter = reinterpret_cast<Getter>(getter_addr);
    uint64_t null_identity = 0;
    uint64_t null_script = 0;
    g_guard.active = true;
    g_guard.faulted = false;
    PVOID handle = AddVectoredExceptionHandler(1, guarded_handler);
    if (!handle) {
        g_guard.active = false;
        *faulted = true;
        return nullptr;
    }
    lua_State* result = getter(script_context, &null_identity, &null_script);
    RemoveVectoredExceptionHandler(handle);
    g_guard.active = false;
    if (g_guard.faulted) {
        *faulted = true;
        return nullptr;
    }
    return result;
}
