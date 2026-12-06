// Bootstrap that runs before the loader has initialized this manually mapped
// image. It must not use the C runtime, C++ exceptions, static initializers, or
// stack cookies. The injector calls it on a hijacked client thread.
#include <Windows.h>

#include <cstdint>

#include "exeki_launch.h"

namespace {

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
    set_status(args, exeki::PayloadStatus::BootstrapEntered);

    // ------------------------------------------------------------------
    // TLS. The PE loader normally allocates a TLS slot, copies the template,
    // and stores the slot's value in the TEB. A manually mapped image gets
    // none of that, so do it explicitly before the CRT touches errno or any
    // other thread-local state.
    // ------------------------------------------------------------------
    if (args->tls_index_rva) {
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

        if (args->tls_callbacks_rva) {
            auto** callbacks = *reinterpret_cast<PIMAGE_TLS_CALLBACK**>(base + args->tls_callbacks_rva);
            if (callbacks) {
                for (size_t index_callback = 0; callbacks[index_callback]; ++index_callback) {
                    set_status(args, static_cast<exeki::PayloadStatus>(15));
                    callbacks[index_callback](reinterpret_cast<PVOID>(base), DLL_PROCESS_ATTACH, nullptr);
                }
            }
        }
    }

    set_status(args, exeki::PayloadStatus::TlsReady);

    // ------------------------------------------------------------------
    // Unwind metadata. The image was linked with /guard:cf- so there is no
    // CFG bitmap to register, but x64 exceptions need the .pdata table.
    // ------------------------------------------------------------------
    if (args->pdata_rva && args->pdata_size && args->rtl_add_function_table) {
        using AddFunctionTable = BOOLEAN(NTAPI*)(PRUNTIME_FUNCTION, DWORD, ULONG_PTR);
        auto add = reinterpret_cast<AddFunctionTable>(args->rtl_add_function_table);
        add(reinterpret_cast<PRUNTIME_FUNCTION>(base + args->pdata_rva),
            args->pdata_size / sizeof(RUNTIME_FUNCTION), static_cast<ULONG_PTR>(base));
    }

    // ------------------------------------------------------------------
    // CRT initialization. _DllMainCRTStartup runs static initializers and the
    // payload's DllMain. ExekiStart is a separate export so the bootstrap does
    // not depend on DllMain's loader-lock context.
    // ------------------------------------------------------------------
    if (!args->image_entry) {
        set_status(args, exeki::PayloadStatus::CrtFailure);
        return;
    }
    using EntryPoint = BOOL(WINAPI*)(HINSTANCE, DWORD, LPVOID);
    auto entry = reinterpret_cast<EntryPoint>(args->image_entry);
    set_status(args, exeki::PayloadStatus::CrtDone);
    if (!entry(reinterpret_cast<HINSTANCE>(base), DLL_PROCESS_ATTACH, nullptr)) {
        set_status(args, exeki::PayloadStatus::CrtFailure);
        return;
    }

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
