#pragma once

#include <cstdint>

namespace exeki {

// Shared layout between the injector and the manually mapped payload. All
// addresses are absolute addresses in the target process unless the field name
// explicitly contains "rva". The structure must stay POD and pointer aligned.
constexpr uint32_t kLaunchMagic = 0x4558454B;  // 'EXEK'
constexpr uint32_t kLaunchVersion = 5;
// kFlagWhitelist removed: page whitelisting was never implemented.
constexpr uint32_t kFlagEraseHeaders = 1u << 1;
constexpr uint32_t kFlagStealthThreads = 1u << 2;

enum class PayloadStatus : uint32_t {
    Ok = 0,
    TlsFailure = 1,
    CrtFailure = 2,
    MissingStart = 3,
    ThreadFailure = 4,
    PipeFailure = 5,
    LuauFailure = 6,
    BootstrapEntered = 7,
    TlsReady = 8,
    CrtDone = 9,
    StartCalled = 10,
    // Written by the hijack stub immediately before `call ExekiBootstrap`.
    // A crash observed at this status faults on the call itself (bootstrap
    // page not executable / wrong address), distinct from Running (stub
    // prologue) and BootstrapEntryAlive=20 (bootstrap body entered).
    StubCallingBootstrap = 21,
    Running = 0xFFFFFFFE,
    Pending = 0xFFFFFFFF,
};

struct LaunchArgs {
    uint32_t magic = kLaunchMagic;
    uint32_t version = kLaunchVersion;
    uint32_t target_pid = 0;
    uint32_t flags = 0;

    char client_version[64] = {};
    wchar_t pipe_name[260] = {};

    // Absolute base of the RobloxPlayerBeta.exe image in the target process.
    // Every offset below is an RVA into that image.
    uint64_t target_base = 0;

    uint64_t image_base = 0;
    uint64_t image_size = 0;
    uint64_t image_entry = 0;   // CRT entry point (absolute)
    uint64_t start = 0;         // ExekiStart (absolute)
    uint64_t bootstrap = 0;     // ExekiBootstrap (absolute)
    uint64_t nt_continue = 0;   // ntdll!NtContinue (absolute)
    uint64_t saved_context = 0; // CONTEXT copy used to restore the hijacked thread

    uint64_t stub_base = 0;
    uint32_t stub_size = 0;
    uint32_t tls_index_rva = 0;
    uint32_t tls_raw_start_rva = 0;
    uint32_t tls_raw_end_rva = 0;
    uint32_t tls_zero_fill = 0;
    uint32_t tls_callbacks_rva = 0;
    uint32_t pdata_rva = 0;
    uint32_t pdata_size = 0;
    uint32_t reserved = 0;

    uint64_t status = 0; // DWORD written by ExekiStart, read by the injector
    uint64_t rtl_add_function_table = 0;
    uint64_t rtl_delete_function_table = 0;

    // Runtime profile for the installed Roblox build. All values are RVAs into
    // RobloxPlayerBeta.exe. The Rust host fills these from the selected
    // profile; the payload refuses to run when they are clearly absent.
    uint64_t offset_nilobject = 0;
    uint64_t offset_dummynode = 0;
    uint64_t offset_get_lua_state = 0;
    uint64_t offset_opcode_table = 0;
    uint64_t offset_whjs_vtable = 0;
    uint64_t offset_task_scheduler = 0;
    uint64_t offset_luau_execute = 0;
    uint32_t offset_require_bypass = 0;
    uint32_t offset_to_resume = 0;
    uint32_t offset_job_script_context = 0;
    uint32_t offset_jobs_begin = 0;
    uint32_t offset_jobs_end = 0;
    uint32_t reserved2 = 0;

    // Reserved: formerly Hyperion page-whitelist fields (never populated;
    // injector/payload do not use page whitelisting. Kept for ABI stability.)
    uint64_t reserved_whitelist[3] = {};
    uint64_t page_mask = 0xFFFFFFFFFFFFF000ull;
    uint32_t page_shift = 12;
    uint32_t reserved3 = 0;
    uint64_t args_base = 0;
    uint32_t args_size = 0;
    uint32_t reserved4 = 0;

    // Critical bootstrap imports resolved by the injector. This avoids relying
    // on import-table resolution for the first calls inside the mapped image.
    uint64_t fn_tls_alloc = 0;
    uint64_t fn_tls_set_value = 0;
    uint64_t fn_virtual_alloc = 0;
    uint64_t security_cookie_addr = 0; // absolute __security_cookie in mapped image (0 = unknown)

    // Version-resilient discovery (appended; 0 = feature disabled).
    // FakeDataModel.Pointer RVA + RealDataModel offset let the payload find
    // ScriptContext via the DataModel children (class-name "ScriptContext")
    // when scheduler/job RVAs are stale after a client update.
    uint64_t offset_fake_datamodel = 0;
    uint32_t offset_real_datamodel = 0;
    uint32_t offset_dm_children_container = 0; // Instance children container field (e.g. 0x70)
    uint32_t offset_sc_lua_state = 0;           // ScriptContext -> holder/state field if known (0 = scan)

    // Bootstrap fault recorder (written by the VEH in payload/main.cpp at
    // ExekiStart entry; read back by the injector on crash). All zero = no
    // fault recorded this run.
    uint64_t ldrp_handle_tls_data = 0; // ntdll!LdrpHandleTlsData in target (0 = unresolved, manual TLS only)
    uint64_t fault_code = 0;       // EXCEPTION_CODE of the first fault
    uint64_t fault_address = 0;    // absolute faulting RIP (image-relative in injector message via image_base)
    uint64_t fault_rva = 0;        // fault RIP - preferred image base, when inside mapped image
    uint64_t fault_stage = 0;      // bootstrap status byte last observed path (diagnostic aid)
};

static_assert(sizeof(LaunchArgs) % 8 == 0, "LaunchArgs must stay pointer aligned");

// Exported by exeki-payload.dll. Invoked on the hijacked, already-suspended
// thread before the CRT exists. It prepares the image's TLS, registers unwind
// data, calls the CRT entry point, and finally calls ExekiStart.
extern "C" __declspec(dllexport) void __stdcall ExekiBootstrap(void* image_base, LaunchArgs* args);

// Exported by exeki-payload.dll. Runs after CRT initialization, starts the
// named-pipe service, and returns. The injector resolves this export and
// stores its absolute address in LaunchArgs::start.
extern "C" __declspec(dllexport) int __stdcall ExekiStart(LaunchArgs* args);

}  // namespace exeki
