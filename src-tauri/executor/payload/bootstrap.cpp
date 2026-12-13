// Bootstrap that runs before the loader has initialized this manually mapped
// image. It must not use the C runtime, C++ exceptions, static initializers, or
// stack cookies. The injector calls it on a hijacked client thread.
#include <Windows.h>

#include <cstdint>

#include "exeki_launch.h"

namespace {

// One-shot fault recorder: captures first exception during CRT entry so the
// injector can report code + faulting RVA instead of a bare exit code.
struct FaultRecorder {
    exeki::LaunchArgs* args = nullptr;
    uintptr_t image_base = 0;
    volatile bool active = false;
};

FaultRecorder g_fault;

void append_hex(char*& out, uint64_t value) {
    char rev[16];
    int count = 0;
    if (value == 0) {
        *out++ = '0';
        return;
    }
    while (value) {
        rev[count++] = "0123456789abcdef"[value & 0xF];
        value >>= 4;
    }
    while (count) *out++ = rev[--count];
}

void append_dec(char*& out, uint64_t value) {
    char rev[20];
    int count = 0;
    if (value == 0) {
        *out++ = '0';
        return;
    }
    while (value) {
        rev[count++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    }
    while (count) *out++ = rev[--count];
}

void append_str(char*& out, const char* text) {
    while (*text) *out++ = *text++;
}

LONG CALLBACK fault_handler(EXCEPTION_POINTERS* info) {
    if (!g_fault.active || !info || !info->ExceptionRecord || !info->ContextRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const uint64_t code = info->ExceptionRecord->ExceptionCode;
    const uintptr_t rip = static_cast<uintptr_t>(info->ContextRecord->Rip);
    const uintptr_t rsp = static_cast<uintptr_t>(info->ContextRecord->Rsp);
    const uintptr_t rva = (rip >= g_fault.image_base) ? (rip - g_fault.image_base) : 0;
    if (g_fault.args) {
        g_fault.args->fault_code = code;
        g_fault.args->fault_address = rip;
        g_fault.args->fault_rva = rva;
        // Record the bootstrap status actually in effect at the fault
        // (handler now installs at entry, stages 7..19 all reachable).
        g_fault.args->fault_stage = (g_fault.args->status)
            ? *reinterpret_cast<volatile uint32_t*>(g_fault.args->status)
            : 19;
    }
    g_fault.active = false;
    // Durable record: the args block dies with the process (injector reads
    // zeros post-exit), so also append to %TEMP%\exeki-fault.log. Kernel32
    // file IO needs no CRT; TLS is already provisioned at this stage.
    __try {
        char path[280] = {};
        char* cursor = path;
        const DWORD copied = GetEnvironmentVariableA("TEMP", path, 240);
        if (copied == 0 || copied >= 240) {
            cursor = path;
            append_str(cursor, "C:\\Windows\\Temp");
        } else {
            cursor = path + copied;
        }
        append_str(cursor, "\\exeki-fault.log");
        *cursor = '\0';
        HANDLE file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            char line[448] = {};
            char* out = line;
            append_str(out, "pid=");
            append_dec(out, GetCurrentProcessId());
            append_str(out, " tid=");
            append_dec(out, GetCurrentThreadId());
            append_str(out, " code=0x");
            append_hex(out, code);
            append_str(out, " rip=0x");
            append_hex(out, rip);
            append_str(out, " rva=0x");
            append_hex(out, rva);
            append_str(out, " rsp=0x");
            append_hex(out, rsp);
            append_str(out, " status=");
            append_dec(out, (g_fault.args && g_fault.args->status)
                                ? *reinterpret_cast<volatile uint32_t*>(g_fault.args->status)
                                : 0);
            append_str(out, "\r\n");
            *out = '\0';
            DWORD written = 0;
            WriteFile(file, line, static_cast<DWORD>(out - line), &written, nullptr);
            CloseHandle(file);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// Removes the vectored handler on every return path after early
// installation (TLS failure, cookie check, CRT failure, success). Local
// destructor runs on ordinary returns even under /EHs-c-.
struct VehGuard {
    PVOID handle = nullptr;
    ~VehGuard() {
        if (handle) RemoveVectoredExceptionHandler(handle);
    }
};

void set_status(exeki::LaunchArgs* args, exeki::PayloadStatus status) {
    if (!args || !args->status) return;
    InterlockedExchange(reinterpret_cast<volatile LONG*>(args->status), static_cast<LONG>(status));
}

void copy_bytes(void* destination, const void* source, size_t count) {
    auto* out = static_cast<uint8_t*>(destination);
    const auto* in = static_cast<const uint8_t*>(source);
    for (size_t index = 0; index < count; ++index) out[index] = in[index];
}

void zero_bytes(void* destination, size_t count) {
    auto* out = static_cast<uint8_t*>(destination);
    for (size_t index = 0; index < count; ++index) out[index] = 0;
}

}  // namespace

extern "C" __declspec(dllexport) void __stdcall ExekiBootstrap(void* image_base, exeki::LaunchArgs* args) {
    if (!image_base || !args) return;

    const uintptr_t base = reinterpret_cast<uintptr_t>(image_base);
    if (args->magic != exeki::kLaunchMagic || args->version != exeki::kLaunchVersion) {
        set_status(args, exeki::PayloadStatus::TlsFailure);
        return;
    }
    set_status(args, static_cast<exeki::PayloadStatus>(20)); // BootstrapEntryAlive
    set_status(args, exeki::PayloadStatus::BootstrapEntered);

    // Install the fault recorder NOW, not at CRT entry: a crash during TLS
    // provisioning, unwind registration, or the cookie check previously
    // left fault_code/fault_rva at zero with no %TEMP% log line (the
    // injector could only report a bare AV exit code). The handler needs
    // no CRT/TLS of this image: it uses plain globals and kernel32 file
    // IO, and the victim thread already owns kernel32's loader TLS.
    g_fault.args = args;
    g_fault.image_base = base;
    g_fault.active = true;
    VehGuard veh_guard;
    veh_guard.handle = AddVectoredExceptionHandler(1, fault_handler);

    // ------------------------------------------------------------------
    // TLS. The PE loader normally allocates a TLS slot, copies the template,
    // and stores the slot's value in the TEB. A manually mapped image gets
    // none of that, so do it explicitly before the CRT touches errno or any
    // other thread-local state.
    // ------------------------------------------------------------------
    // Loader-TLS (preferred): register with ntdll so EVERY thread gets a TLS
    // block, not just this hijacked one. Mirrors Simple-Manual-Map-Injector:
    // fake LDR_DATA_TABLE_ENTRY with DllBase at +0x30, SizeOfImage at +0x40.
    // Falls back to manual per-thread provisioning below when unresolved.
    bool loader_tls_done = false;
    if (args->tls_index_rva && args->ldrp_handle_tls_data) {
        using FnHandleTls = void(__fastcall*)(void*, uint32_t);
        auto handle_tls = reinterpret_cast<FnHandleTls>(args->ldrp_handle_tls_data);
        alignas(16) uint8_t fake_entry[0x200] = {};
        *reinterpret_cast<uintptr_t*>(fake_entry + 0x30) = base;              // DllBase
        *reinterpret_cast<uint32_t*>(fake_entry + 0x40) =
            static_cast<uint32_t>(args->image_size);                          // SizeOfImage
        handle_tls(fake_entry, 1);
        loader_tls_done = true;
        // ntdll wrote the allocated index into *(_tls_index) via AddressOfIndex.
        if (*reinterpret_cast<DWORD*>(base + args->tls_index_rva) == 0xFFFFFFFFu) {
            loader_tls_done = false; // registration failed; use manual path
        }
    }

    if (args->tls_index_rva && !loader_tls_done) {
        using FnTlsAlloc = DWORD(WINAPI*)();
        using FnTlsSetValue = BOOL(WINAPI*)(DWORD, LPVOID);
        using FnVirtualAlloc = LPVOID(WINAPI*)(LPVOID, SIZE_T, DWORD, DWORD);
        auto fn_tls_alloc = reinterpret_cast<FnTlsAlloc>(args->fn_tls_alloc);
        auto fn_tls_set_value = reinterpret_cast<FnTlsSetValue>(args->fn_tls_set_value);
        auto fn_virtual_alloc = reinterpret_cast<FnVirtualAlloc>(args->fn_virtual_alloc);
        if (!fn_tls_alloc || !fn_tls_set_value || !fn_virtual_alloc) {
            set_status(args, exeki::PayloadStatus::TlsFailure);
            return;
        }

        set_status(args, static_cast<exeki::PayloadStatus>(11));
        const DWORD index = fn_tls_alloc();
        if (index == TLS_OUT_OF_INDEXES) {
            set_status(args, exeki::PayloadStatus::TlsFailure);
            return;
        }
        const size_t raw_size = args->tls_raw_end_rva > args->tls_raw_start_rva
            ? static_cast<size_t>(args->tls_raw_end_rva - args->tls_raw_start_rva)
            : 0;
        const size_t total = raw_size + static_cast<size_t>(args->tls_zero_fill);
        set_status(args, static_cast<exeki::PayloadStatus>(12));
        void* block = fn_virtual_alloc(nullptr, total ? total : 1, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!block) {
            set_status(args, exeki::PayloadStatus::TlsFailure);
            return;
        }
        set_status(args, static_cast<exeki::PayloadStatus>(13));
        if (raw_size) copy_bytes(block, reinterpret_cast<const void*>(base + args->tls_raw_start_rva), raw_size);
        if (total > raw_size) zero_bytes(static_cast<uint8_t*>(block) + raw_size, total - raw_size);
        *reinterpret_cast<DWORD*>(base + args->tls_index_rva) = index;
        set_status(args, static_cast<exeki::PayloadStatus>(14));
        if (!fn_tls_set_value(index, block)) {
            set_status(args, exeki::PayloadStatus::TlsFailure);
            return;
        }

    }

    // Fire TLS callbacks regardless of which TLS path provisioned blocks.
    if (args->tls_callbacks_rva) {
        auto** callbacks = *reinterpret_cast<PIMAGE_TLS_CALLBACK**>(base + args->tls_callbacks_rva);
        if (callbacks) {
            for (size_t index_callback = 0; callbacks[index_callback]; ++index_callback) {
                set_status(args, static_cast<exeki::PayloadStatus>(15));
                callbacks[index_callback](reinterpret_cast<PVOID>(base), DLL_PROCESS_ATTACH, nullptr);
            }
        }
    }

    set_status(args, exeki::PayloadStatus::TlsReady);

    // ------------------------------------------------------------------
    // Unwind metadata: register BEFORE any CRT code runs so C++ exceptions
    // during static init can unwind. Registering here (not on the hijacked
    // suspend path) matches manual-map practice; the earlier deferral to
    // ExekiStart left CRT init itself unprotected (CrtInit crash).
    // ------------------------------------------------------------------
    set_status(args, static_cast<exeki::PayloadStatus>(16)); // CrtPre: unwind register
    if (args->pdata_rva && args->pdata_size && args->rtl_add_function_table) {
        using AddFunctionTable = BOOLEAN(NTAPI*)(PRUNTIME_FUNCTION, DWORD, ULONG_PTR);
        auto add = reinterpret_cast<AddFunctionTable>(args->rtl_add_function_table);
        add(reinterpret_cast<PRUNTIME_FUNCTION>(base + args->pdata_rva),
            args->pdata_size / sizeof(RUNTIME_FUNCTION), static_cast<ULONG_PTR>(base));
    }
    set_status(args, static_cast<exeki::PayloadStatus>(17)); // CrtPre: security cookie check
    {
        // /GS cookie lives in .data (__security_cookie). With /GS- on this TU
        // only bootstrap is exempt; the rest of the payload is /GS. If the
        // cookie slot is still the default (uninitialized) value, CRT startup
        // corrupts it. Detect and fail closed with a distinct status instead
        // of crashing inside _DllMainCRTStartup. The injector reseeds it.
        const uint64_t cookie_slot = args->security_cookie_addr;
        if (cookie_slot && (*reinterpret_cast<const uint64_t*>(cookie_slot) == 0 ||
                            *reinterpret_cast<const uint64_t*>(cookie_slot) == 0x00002B992DDFA232ull)) {
            set_status(args, static_cast<exeki::PayloadStatus>(18));
            return;
        }
    }

    // ------------------------------------------------------------------
    // CRT initialization. _DllMainCRTStartup runs static initializers and the
    // payload's DllMain. ExekiStart is a separate export so the bootstrap does
    // not depend on DllMain's loader-lock context.
    // ------------------------------------------------------------------
    set_status(args, static_cast<exeki::PayloadStatus>(19)); // CrtPre: entry call
    if (!args->image_entry) {
        set_status(args, exeki::PayloadStatus::CrtFailure);
        return;
    }
    using EntryPoint = BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID);
    auto entry = reinterpret_cast<EntryPoint>(args->image_entry);
    // VEH installed at bootstrap entry (veh_guard) covers this call and
    // remains active through ExekiStart; its destructor removes it on
    // every return path below.
    const BOOL entry_ok = entry(reinterpret_cast<HINSTANCE>(base), DLL_PROCESS_ATTACH, nullptr);
    if (!entry_ok) {
        set_status(args, exeki::PayloadStatus::CrtFailure);
        return;
    }
    set_status(args, exeki::PayloadStatus::CrtDone);

    if (!args->start) {
        set_status(args, exeki::PayloadStatus::MissingStart);
        return;
    }
    using StartPoint = int(__stdcall*)(exeki::LaunchArgs*);
    set_status(args, exeki::PayloadStatus::StartCalled);
    const int result = reinterpret_cast<StartPoint>(args->start)(args);
    if (result != 0) {
        set_status(args, static_cast<exeki::PayloadStatus>(result));
        return;
    }
    set_status(args, exeki::PayloadStatus::Ok);
}
