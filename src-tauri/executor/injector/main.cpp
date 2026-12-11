#include <Windows.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "exeki_launch.h"
#include "json.h"
#include "mapper.h"
#include "process.h"

namespace {

struct Profile {
    uint64_t nilobject = 0x6859078;
    uint64_t dummynode = 0x6858F30;
    uint64_t get_lua_state = 0x1EE7C00;
    uint64_t opcode_table = 0x740D660;
    uint64_t whjs_vtable = 0x71A05F0;
    uint64_t task_scheduler = 0x8F17A58;
    uint64_t luau_execute = 0x23AB400;
    uint32_t require_bypass = 0xA30;
    uint32_t to_resume = 0x9F8;
    uint32_t job_script_context = 0x1C0;
    uint32_t jobs_begin = 0xC8;
    uint32_t jobs_end = 0xD0;
    uint64_t fake_datamodel = 0;
    uint32_t real_datamodel = 0;
    uint32_t dm_children_container = 0;
    uint32_t sc_lua_state = 0;
};

void print_usage() {
    std::fputs(
        "exeki-injector --pid <pid> --dll <payload.dll> --pipe <name> [options]\n"
        "  --version <client>       Client version recorded for diagnostics\n"
        "  --profile <file.json>    Load runtime offsets from a profile\n"
        "  --nilobject <hex>        LuaO_NilObject RVA\n"
        "  --dummynode <hex>        LuaH_DummyNode RVA\n"
        "  --getlua <hex>           GetLuaStateForInstance RVA\n"
        "  --opcode <hex>           Opcode lookup table RVA\n"
        "  --whjs-vtable <hex>      WaitingHybridScriptsJob vtable RVA\n"
        "  --task-scheduler <hex>   TaskScheduler global RVA\n"
        "  --luau-execute <hex>     Roblox Luau_Execute RVA\n"
        "  --require-bypass <hex>   ScriptContext require bypass offset\n"
        "  --to-resume <hex>        ScriptContext ToResume offset\n"
        "  --job-script-context <hex> Job -> ScriptContext offset\n"
        "  --jobs-begin <hex>       TaskScheduler jobs vector begin offset\n"
        "  --jobs-end <hex>         TaskScheduler jobs vector end offset\n"
        "  --suspend-all            Suspend other client threads during mapping\n"
        "  --no-erase               Keep the mapped PE headers\n",
        stderr);
}

bool parse_u64(const char* text, uint64_t& value) {
    if (!text || !*text) return false;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, 0);
    if (end == text || *end != '\0') return false;
    value = static_cast<uint64_t>(parsed);
    return true;
}

bool read_profile(const std::wstring& path, Profile& profile, std::string& error) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = "Could not open profile.";
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    std::map<std::string, exeki::json::Value> values;
    if (!exeki::json::parse_object(text, values, error)) return false;

    auto number = [&](const char* key, uint64_t& target) {
        const auto it = values.find(key);
        if (it != values.end() && it->second.is_number) target = it->second.number;
    };
    number("nilobject", profile.nilobject);
    number("dummynode", profile.dummynode);
    number("get_lua_state", profile.get_lua_state);
    number("opcode_table", profile.opcode_table);
    number("whjs_vtable", profile.whjs_vtable);
    number("task_scheduler", profile.task_scheduler);
    number("luau_execute", profile.luau_execute);
    uint64_t temporary = 0;
    number("require_bypass", temporary);
    if (temporary) profile.require_bypass = static_cast<uint32_t>(temporary);
    temporary = 0;
    number("to_resume", temporary);
    if (temporary) profile.to_resume = static_cast<uint32_t>(temporary);
    temporary = 0;
    number("job_script_context", temporary);
    if (temporary) profile.job_script_context = static_cast<uint32_t>(temporary);
    temporary = 0;
    number("jobs_begin", temporary);
    if (temporary) profile.jobs_begin = static_cast<uint32_t>(temporary);
    temporary = 0;
    number("jobs_end", temporary);
    if (temporary) profile.jobs_end = static_cast<uint32_t>(temporary);
    number("fake_datamodel", profile.fake_datamodel);
    temporary = 0;
    number("real_datamodel", temporary);
    if (temporary) profile.real_datamodel = static_cast<uint32_t>(temporary);
    temporary = 0;
    number("dm_children_container", temporary);
    if (temporary) profile.dm_children_container = static_cast<uint32_t>(temporary);
    temporary = 0;
    number("sc_lua_state", temporary);
    if (temporary) profile.sc_lua_state = static_cast<uint32_t>(temporary);
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    uint32_t pid = 0;
    std::wstring payload_path;
    std::wstring pipe_name;
    std::wstring profile_path;
    std::string client_version = "unknown";
    Profile profile;
    bool suspend_all = false;
    bool erase_headers = true;

    for (int index = 1; index < argc; ++index) {
        const std::wstring argument = argv[index];
        auto next = [&](const wchar_t* name) -> const wchar_t* {
            if (index + 1 >= argc) {
                std::fwprintf(stderr, L"Missing value for %s\n", name);
                return nullptr;
            }
            return argv[++index];
        };
        if (argument == L"--help" || argument == L"-h") {
            print_usage();
            return 0;
        }
        if (argument == L"--pid") {
            const wchar_t* value = next(L"--pid");
            if (!value) return 2;
            uint64_t parsed = 0;
            if (!parse_u64(exeki::narrow(value).c_str(), parsed) || parsed > 0xFFFFFFFFull) {
                std::fputs("Invalid --pid.\n", stderr);
                return 2;
            }
            pid = static_cast<uint32_t>(parsed);
        } else if (argument == L"--dll") {
            const wchar_t* value = next(L"--dll");
            if (!value) return 2;
            payload_path = value;
        } else if (argument == L"--pipe") {
            const wchar_t* value = next(L"--pipe");
            if (!value) return 2;
            pipe_name = value;
        } else if (argument == L"--version") {
            if (!next(L"--version")) return 2;
            client_version = exeki::narrow(argv[index]);
        } else if (argument == L"--profile") {
            if (!next(L"--profile")) return 2;
            profile_path = argv[index];
        } else if (argument == L"--nilobject") {
            if (!next(L"--nilobject") || !parse_u64(exeki::narrow(argv[index]).c_str(), profile.nilobject)) return 2;
        } else if (argument == L"--dummynode") {
            if (!next(L"--dummynode") || !parse_u64(exeki::narrow(argv[index]).c_str(), profile.dummynode)) return 2;
        } else if (argument == L"--getlua") {
            if (!next(L"--getlua") || !parse_u64(exeki::narrow(argv[index]).c_str(), profile.get_lua_state)) return 2;
        } else if (argument == L"--opcode") {
            if (!next(L"--opcode") || !parse_u64(exeki::narrow(argv[index]).c_str(), profile.opcode_table)) return 2;
        } else if (argument == L"--whjs-vtable") {
            if (!next(L"--whjs-vtable") || !parse_u64(exeki::narrow(argv[index]).c_str(), profile.whjs_vtable)) return 2;
        } else if (argument == L"--task-scheduler") {
            if (!next(L"--task-scheduler") || !parse_u64(exeki::narrow(argv[index]).c_str(), profile.task_scheduler)) return 2;
        } else if (argument == L"--luau-execute") {
            if (!next(L"--luau-execute") || !parse_u64(exeki::narrow(argv[index]).c_str(), profile.luau_execute)) return 2;
        } else if (argument == L"--require-bypass") {
            uint64_t value = 0;
            if (!next(L"--require-bypass") || !parse_u64(exeki::narrow(argv[index]).c_str(), value)) return 2;
            profile.require_bypass = static_cast<uint32_t>(value);
        } else if (argument == L"--to-resume") {
            uint64_t value = 0;
            if (!next(L"--to-resume") || !parse_u64(exeki::narrow(argv[index]).c_str(), value)) return 2;
            profile.to_resume = static_cast<uint32_t>(value);
        } else if (argument == L"--job-script-context") {
            uint64_t value = 0;
            if (!next(L"--job-script-context") || !parse_u64(exeki::narrow(argv[index]).c_str(), value)) return 2;
            profile.job_script_context = static_cast<uint32_t>(value);
        } else if (argument == L"--jobs-begin") {
            uint64_t value = 0;
            if (!next(L"--jobs-begin") || !parse_u64(exeki::narrow(argv[index]).c_str(), value)) return 2;
            profile.jobs_begin = static_cast<uint32_t>(value);
        } else if (argument == L"--jobs-end") {
            uint64_t value = 0;
            if (!next(L"--jobs-end") || !parse_u64(exeki::narrow(argv[index]).c_str(), value)) return 2;
            profile.jobs_end = static_cast<uint32_t>(value);
        } else if (argument == L"--suspend-all") {
            suspend_all = true;
        } else if (argument == L"--no-erase") {
            erase_headers = false;
        } else {
            std::fwprintf(stderr, L"Unknown argument: %s\n", argument.c_str());
            print_usage();
            return 2;
        }
    }

    if (!pid || payload_path.empty() || pipe_name.empty()) {
        print_usage();
        return 2;
    }

    std::string error;
    if (!profile_path.empty() && !read_profile(profile_path, profile, error)) {
        std::fprintf(stderr, "Profile error: %s\n", error.c_str());
        return 2;
    }

    wchar_t full_payload[MAX_PATH]{};
    if (!GetFullPathNameW(payload_path.c_str(), MAX_PATH, full_payload, nullptr)) {
        std::fprintf(stderr, "Invalid payload path: %s\n", exeki::last_error("GetFullPathName").c_str());
        return 2;
    }
    const DWORD attributes = GetFileAttributesW(full_payload);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        std::fprintf(stderr, "Payload DLL does not exist: %s\n", exeki::narrow(full_payload).c_str());
        return 2;
    }

    std::wstring full_pipe = pipe_name;
    if (full_pipe.rfind(L"\\\\.\\pipe\\", 0) != 0) full_pipe = L"\\\\.\\pipe\\" + full_pipe;

    {
        // Re-injection guard: a payload from an earlier attach in this
        // process still owns the pipe; mapping a second copy crashes the
        // target inside bootstrap (observed PID 28276 third try,
        // stage=Pending AV). Fail cleanly instead. Probe the passed
        // name and the deterministic exeki-<pid> name (older hosts used
        // a per-attach timestamp suffix).
        const std::wstring deterministic = L"\\\\.\\pipe\\exeki-" + std::to_wstring(pid);
        const std::wstring* probes[2] = {&full_pipe, &deterministic};
        for (const std::wstring* probe : probes) {
            HANDLE existing = CreateFileW(probe->c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (existing != INVALID_HANDLE_VALUE) {
                CloseHandle(existing);
                std::fprintf(stderr, "Exeki is already injected into PID %lu; detach first or restart Roblox.\n",
                             static_cast<unsigned long>(pid));
                return 4;
            }
            const DWORD pipe_error = GetLastError();
            if (pipe_error != ERROR_FILE_NOT_FOUND && pipe_error != ERROR_PATH_NOT_FOUND) {
                std::fprintf(stderr, "Exeki pipe already exists for PID %lu (error %lu); detach first or restart Roblox.\n",
                             static_cast<unsigned long>(pid), static_cast<unsigned long>(pipe_error));
                return 4;
            }
        }
    }

    if (!exeki::enable_debug_privilege(error)) {
        std::fprintf(stderr, "Privilege note: %s\n", error.c_str());
    }

    HANDLE process = exeki::open_process(pid, error);
    if (!process) {
        std::fprintf(stderr, "OpenProcess failed: %s\n", error.c_str());
        return 3;
    }

    std::vector<exeki::RemoteModule> modules = exeki::snapshot_modules(pid, error);
    if (modules.empty()) {
        std::fprintf(stderr, "Module snapshot failed: %s\n", error.c_str());
        CloseHandle(process);
        return 3;
    }
    const exeki::RemoteModule* executable = exeki::find_module(modules, "robloxplayerbeta.exe");
    if (!executable) {
        std::fputs("The target is not RobloxPlayerBeta.exe.\n", stderr);
        CloseHandle(process);
        return 3;
    }

    bool hyperion = false;
    std::string hyperion_error;
    exeki::is_hyperion_protected(process, modules, hyperion, hyperion_error);

    exeki::InjectOptions options;
    options.payload_path = full_payload;
    options.pipe_name = full_pipe;
    options.suspend_all = suspend_all;
    options.erase_headers = erase_headers;
    options.args.pipe_name[0] = 0;
    options.args.magic = exeki::kLaunchMagic;
    options.args.version = exeki::kLaunchVersion;
    options.args.flags = 0;
    options.args.offset_nilobject = profile.nilobject;
    options.args.offset_dummynode = profile.dummynode;
    options.args.offset_get_lua_state = profile.get_lua_state;
    options.args.offset_opcode_table = profile.opcode_table;
    options.args.offset_whjs_vtable = profile.whjs_vtable;
    options.args.offset_task_scheduler = profile.task_scheduler;
    options.args.offset_luau_execute = profile.luau_execute;
    options.args.offset_require_bypass = profile.require_bypass;
    options.args.offset_to_resume = profile.to_resume;
    options.args.offset_job_script_context = profile.job_script_context;
    options.args.offset_jobs_begin = profile.jobs_begin;
    options.args.offset_jobs_end = profile.jobs_end;
    options.args.offset_fake_datamodel = profile.fake_datamodel;
    options.args.offset_real_datamodel = profile.real_datamodel;
    options.args.offset_dm_children_container = profile.dm_children_container;
    options.args.offset_sc_lua_state = profile.sc_lua_state;
    options.args.target_base = executable->base;
    strncpy_s(options.args.client_version, client_version.c_str(), _TRUNCATE);

    std::fprintf(stderr, "Injecting into PID %u (client %s, Hyperion=%s)...\n", pid, client_version.c_str(),
                 hyperion ? "yes" : "no");

    const bool ok = exeki::inject(process, modules, options, error);
    CloseHandle(process);
    if (!ok) {
        std::fprintf(stderr, "Injection failed: %s\n", error.c_str());
        return 4;
    }

    std::printf("OK\n");
    return 0;
}
