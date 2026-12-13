#include "mapper.h"

#include <TlHelp32.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <string_view>
#include <thread>
#include <vector>

namespace exeki {
namespace {

constexpr uint32_t kStatusPending = static_cast<uint32_t>(PayloadStatus::Pending);
constexpr uint32_t kStatusRunning = static_cast<uint32_t>(PayloadStatus::Running);
// Control page must hold the full CONTEXT_ALL blob (1232B header + XSTATE)
// plus the status dword. Previously 0x1000 with status at +0x6F0 overlapped
// the tail of an XSTATE-sized context write from +0x80.
constexpr uint32_t kContextStorageSize = sizeof(CONTEXT) + 4096;
constexpr uint32_t kControlSize = 0x2000;
constexpr uint32_t kStackSize = 0x10000;
constexpr uint32_t kContextOffset = 0x80;
constexpr uint32_t kStatusOffset = kContextOffset + kContextStorageSize + 0x10;

void append_u32(std::vector<uint8_t>& buffer, uint32_t value) {
    for (int index = 0; index < 4; ++index) buffer.push_back(static_cast<uint8_t>((value >> (index * 8)) & 0xFF));
}

void append_u64(std::vector<uint8_t>& buffer, uint64_t value) {
    for (int index = 0; index < 8; ++index) buffer.push_back(static_cast<uint8_t>((value >> (index * 8)) & 0xFF));
}

bool query_page_protection(HANDLE process, uint64_t address, DWORD& protection) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQueryEx(process, reinterpret_cast<LPCVOID>(address), &info, sizeof(info))) {
        protection = 0;
        return false;
    }
    if (info.State != MEM_COMMIT) {
        protection = 0;
        return false;
    }
    protection = info.Protect;
    return true;
}

bool is_executable_protection(DWORD protection) {
    // Strip modifiers (PAGE_GUARD/PAGE_NOCACHE/...); the base protection is
    // the low byte. PAGE_NOACCESS (0x01) must never count as executable.
    const DWORD base = protection & 0xFF;
    return base == PAGE_EXECUTE || base == PAGE_EXECUTE_READ || base == PAGE_EXECUTE_READWRITE ||
           base == PAGE_EXECUTE_WRITECOPY;
}

// Locates a named section in a remote module by RVA range. Used to keep
// Hyperion (.byfron) code ranges out of hijack-candidate selection: in a
// live client the watchdog's own threads execute inside the player image,
// so "RIP inside RobloxPlayerBeta.exe" alone ranks them first.
bool remote_section_range(HANDLE process, uint64_t base, std::string_view name, uint64_t& begin, uint64_t& end) {
    begin = 0;
    end = 0;
    std::string error;
    IMAGE_DOS_HEADER dos{};
    if (!read_remote(process, base, &dos, sizeof(dos), error) || dos.e_magic != IMAGE_DOS_SIGNATURE) return false;
    IMAGE_NT_HEADERS64 nt{};
    if (!read_remote(process, base + static_cast<uint64_t>(dos.e_lfanew), &nt, sizeof(nt), error) ||
        nt.Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }
    const uint64_t table = base + static_cast<uint64_t>(dos.e_lfanew) + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
    const uint32_t count = std::min<uint32_t>(nt.FileHeader.NumberOfSections, 96);
    for (uint32_t index = 0; index < count; ++index) {
        IMAGE_SECTION_HEADER section{};
        if (!read_remote(process, table + index * sizeof(section), &section, sizeof(section), error)) return false;
        char raw[IMAGE_SIZEOF_SHORT_NAME + 1]{};
        memcpy(raw, section.Name, IMAGE_SIZEOF_SHORT_NAME);
        const std::string_view section_name(raw, strnlen(raw, IMAGE_SIZEOF_SHORT_NAME));
        if (section_name != name) continue;
        const uint32_t span = std::max(section.Misc.VirtualSize, section.SizeOfRawData);
        begin = base + section.VirtualAddress;
        end = begin + span;
        return span != 0;
    }
    return false;
}

std::string read_local_string(const pe::Image& image, uint32_t rva, size_t limit = 512) {
    uint32_t offset = 0;
    if (!pe::file_offset(image, rva, 1, offset)) return {};
    const size_t available = image.bytes.size() - offset;
    const size_t length = strnlen(reinterpret_cast<const char*>(image.bytes.data() + offset),
                                  std::min(available, limit));
    return std::string(reinterpret_cast<const char*>(image.bytes.data() + offset), length);
}

bool build_image(const pe::Image& source, uint64_t remote_base, std::vector<uint8_t>& output, std::string& error) {
    output.assign(source.size_of_image, 0);
    const size_t headers = std::min<size_t>(source.size_of_headers, source.bytes.size());
    if (headers > output.size()) {
        error = "Payload headers exceed the image size.";
        return false;
    }
    memcpy(output.data(), source.bytes.data(), headers);

    for (const pe::Section& section : source.sections) {
        if (section.virtual_address >= output.size()) {
            error = "Payload section starts outside the image.";
            return false;
        }
        const size_t span = std::min<size_t>(std::max<uint32_t>(section.virtual_size, section.raw_size),
                                             output.size() - section.virtual_address);
        const size_t raw = std::min<size_t>(section.raw_size, span);
        if (section.raw_offset > source.bytes.size() || raw > source.bytes.size() - section.raw_offset) {
            error = "Payload section data is truncated.";
            return false;
        }
        if (raw) memcpy(output.data() + section.virtual_address, source.bytes.data() + section.raw_offset, raw);
    }

    const uint64_t delta = remote_base - source.preferred_base;
    if (delta == 0 || source.reloc_rva == 0 || source.reloc_size == 0) return true;

    uint32_t cursor = source.reloc_rva;
    const uint32_t end = source.reloc_rva + source.reloc_size;
    while (cursor + sizeof(IMAGE_BASE_RELOCATION) <= end) {
        const auto* block = pe::at<IMAGE_BASE_RELOCATION>(source, cursor);
        if (!block || block->SizeOfBlock < sizeof(IMAGE_BASE_RELOCATION)) {
            error = "Payload relocation directory is malformed.";
            return false;
        }
        const uint32_t count = (block->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(uint16_t);
        for (uint32_t index = 0; index < count; ++index) {
            const auto* entry_ptr = pe::at<uint16_t>(source, cursor + sizeof(IMAGE_BASE_RELOCATION) + index * sizeof(uint16_t));
            if (!entry_ptr) break;
            const uint16_t entry = *entry_ptr;
            const uint16_t type = entry >> 12;
            const uint32_t target = block->VirtualAddress + (entry & 0x0FFF);
            if (target >= output.size()) continue;
            if (type == IMAGE_REL_BASED_DIR64 && target + 8 <= output.size()) {
                uint64_t value = 0;
                memcpy(&value, output.data() + target, sizeof(value));
                value += delta;
                memcpy(output.data() + target, &value, sizeof(value));
            } else if (type == IMAGE_REL_BASED_HIGHLOW && target + 4 <= output.size()) {
                uint32_t value = 0;
                memcpy(&value, output.data() + target, sizeof(value));
                value += static_cast<uint32_t>(delta);
                memcpy(output.data() + target, &value, sizeof(value));
            } else if (type != IMAGE_REL_BASED_ABSOLUTE) {
                error = "Payload uses an unsupported relocation type.";
                return false;
            }
        }
        cursor += block->SizeOfBlock;
    }
    return true;
}

bool resolve_one_import(HANDLE process, const std::vector<RemoteModule>& modules, const char* dll, const char* name,
                        uint16_t ordinal, uint64_t& address, std::string& error) {
    (void)process;
    HMODULE local = LoadLibraryA(dll);
    if (!local) {
        error = last_error((std::string("LoadLibrary(") + dll + ")").c_str());
        return false;
    }
    FARPROC function = name ? GetProcAddress(local, name) : GetProcAddress(local, MAKEINTRESOURCEA(ordinal));
    if (!function) {
        error = std::string("GetProcAddress failed for ") + dll + (name ? "!" : "!#") + (name ? name : std::to_string(ordinal));
        return false;
    }

    HMODULE containing = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(function), &containing)) {
        error = last_error("GetModuleHandleExW");
        return false;
    }
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(containing, path, MAX_PATH)) {
        error = last_error("GetModuleFileNameW");
        return false;
    }
    std::wstring file_name = path;
    const size_t slash = file_name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) file_name = file_name.substr(slash + 1);
    const RemoteModule* remote = find_module(modules, narrow(file_name));
    if (!remote) {
        error = "Import module " + narrow(file_name) + " is not loaded in the target.";
        return false;
    }
    address = remote->base + (reinterpret_cast<uint64_t>(function) - reinterpret_cast<uint64_t>(containing));
    return true;
}

bool resolve_imports(HANDLE process, const std::vector<RemoteModule>& modules, const pe::Image& image,
                     std::vector<uint8_t>& mapped, std::string& error) {
    if (image.import_rva == 0 || image.import_size == 0) return true;

    const uint32_t descriptor_count = image.import_size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    for (uint32_t index = 0; index < descriptor_count; ++index) {
        const auto* descriptor = pe::at<IMAGE_IMPORT_DESCRIPTOR>(
            image, image.import_rva + index * sizeof(IMAGE_IMPORT_DESCRIPTOR));
        if (!descriptor || descriptor->Name == 0) break;
        const std::string dll = read_local_string(image, descriptor->Name);
        if (dll.empty()) {
            error = "Payload import descriptor has no module name.";
            return false;
        }

        const uint32_t thunk_rva = descriptor->OriginalFirstThunk ? descriptor->OriginalFirstThunk : descriptor->FirstThunk;
        if (thunk_rva == 0) continue;
        for (uint32_t slot = 0;; ++slot) {
            const auto* thunk = pe::at<IMAGE_THUNK_DATA64>(image, thunk_rva + slot * sizeof(IMAGE_THUNK_DATA64));
            if (!thunk) break;
            const uint64_t value = thunk->u1.AddressOfData;
            if (value == 0) break;

            const bool by_ordinal = (value & IMAGE_ORDINAL_FLAG64) != 0;
            const uint16_t ordinal = static_cast<uint16_t>(value & 0xFFFF);
            std::string name;
            if (!by_ordinal) {
                const uint32_t hint_name_rva = static_cast<uint32_t>(value & 0x7FFFFFFF);
                name = read_local_string(image, hint_name_rva + 2);
            }

            uint64_t address = 0;
            if (!resolve_one_import(process, modules, dll.c_str(), by_ordinal ? nullptr : name.c_str(), ordinal,
                                    address, error)) {
                return false;
            }

            const uint32_t iat_rva = descriptor->FirstThunk + slot * sizeof(uint64_t);
            if (static_cast<uint64_t>(iat_rva) + sizeof(uint64_t) > mapped.size()) {
                error = "Payload import address table is outside the image.";
                return false;
            }
            memcpy(mapped.data() + iat_rva, &address, sizeof(address));
        }
    }
    return true;
}

const pe::Section* find_section(const pe::Image& image, std::string_view name) {
    for (const pe::Section& section : image.sections) {
        if (section.name == name) return &section;
    }
    return nullptr;
}

DWORD section_protection_wx(uint32_t characteristics) {
    const bool execute = (characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    const bool read = (characteristics & IMAGE_SCN_MEM_READ) != 0;
    const bool write = (characteristics & IMAGE_SCN_MEM_WRITE) != 0;
    // Uninitialized data (.bss) must be writable regardless of the READ flag:
    // payload/startup code writes zero-fill storage on first touch.
    const bool uninitialized = (characteristics & IMAGE_SCN_CNT_UNINITIALIZED_DATA) != 0;
    // Writable sections must stay writable even when the linker also marks
    // them executable (MSVC emits .data with MEM_WRITE|MEM_READ, and some
    // toolchains add EXECUTE). Mapping RW+X data as PAGE_EXECUTE_READ makes
    // CRT static initialization fault on the first global write.
    if (write || uninitialized) return execute ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    if (execute) return read ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    if (read) return PAGE_READONLY;
    return PAGE_READONLY;
}

struct ThreadInfo {
    DWORD id = 0;
    uint64_t start = 0;
    uint64_t created = 0;
};

std::vector<ThreadInfo> snapshot_threads(DWORD pid) {
    std::vector<ThreadInfo> threads;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return threads;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != pid) continue;
            ThreadInfo info;
            info.id = entry.th32ThreadID;
            HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, info.id);
            if (thread) {
                using NtQueryInformationThreadFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
                HMODULE ntdll = GetModuleHandleA("ntdll.dll");
                auto query = reinterpret_cast<NtQueryInformationThreadFn>(
                    ntdll ? GetProcAddress(ntdll, "NtQueryInformationThread") : nullptr);
                if (query) {
                    PVOID start = nullptr;
                    ULONG returned = 0;
                    if (query(thread, 9, &start, sizeof(start), &returned) == 0) {
                        info.start = reinterpret_cast<uint64_t>(start);
                    }
                }
                FILETIME creation{}, exit{}, kernel{}, user{};
                if (GetThreadTimes(thread, &creation, &exit, &kernel, &user)) {
                    ULARGE_INTEGER value{};
                    value.LowPart = creation.dwLowDateTime;
                    value.HighPart = creation.dwHighDateTime;
                    info.created = value.QuadPart;
                }
                CloseHandle(thread);
            }
            threads.push_back(info);
        } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return threads;
}

// Rank hijack candidates by *suspended RIP*, not thread start address.
// Research consensus: hijacking a thread parked in ntdll waits (NtWaitForSingleObject
// etc.) has a stack/register state unsuited to forced redirection and crashes/freezes;
// a thread currently executing inside RobloxPlayerBeta.exe is the viable candidate.
// Suspends each candidate briefly to read its RIP; state is restored before returning.
//
// Live-game refinement (AV at stub stage on PID 1756): "RIP inside the
// player image" also matches Hyperion's own threads, which execute in the
// image's .byfron section and self-monitor for exactly this kind of
// redirection -- hijacking one gets the client killed. In a live session
// those watchdog threads are hot (RIP in .byfron), so rank by section:
// game code in the player image/DLL first, Hyperion threads last.
std::vector<DWORD> select_threads(HANDLE process, DWORD pid, const std::vector<RemoteModule>& modules) {
    std::vector<ThreadInfo> threads = snapshot_threads(pid);
    if (threads.empty()) return {};

    std::sort(threads.begin(), threads.end(), [](const ThreadInfo& left, const ThreadInfo& right) {
        return left.created < right.created;
    });

    const RemoteModule* player_exe = find_module(modules, "robloxplayerbeta.exe");
    const RemoteModule* player_dll = find_module(modules, "robloxplayerbeta.dll");
    const RemoteModule* ntdll = find_module(modules, "ntdll.dll");

    struct Range {
        uint64_t begin = 0;
        uint64_t end = 0;
        bool contains(uint64_t address) const { return begin && address >= begin && address < end; }
    };
    Range byfron_exe;
    Range byfron_dll;
    if (player_exe) remote_section_range(process, player_exe->base, ".byfron", byfron_exe.begin, byfron_exe.end);
    if (player_dll) remote_section_range(process, player_dll->base, ".byfron", byfron_dll.begin, byfron_dll.end);

    auto in_module = [](const RemoteModule* module, uint64_t address) {
        return module && address >= module->base && address < module->base + module->size;
    };
    auto in_player = [&](uint64_t address) {
        return in_module(player_exe, address) || in_module(player_dll, address);
    };
    auto in_byfron = [&](uint64_t address) {
        return byfron_exe.contains(address) || byfron_dll.contains(address);
    };

    struct Scored {
        DWORD id = 0;
        uint64_t rip = 0;
        uint64_t start = 0;
        bool rip_in_player = false;
        bool start_in_player = false;
        bool rip_in_byfron = false;
        bool start_in_byfron = false;
        bool rip_in_ntdll = false;
        size_t order = 0;
    };
    std::vector<Scored> scored;
    scored.reserve(threads.size());

    for (size_t index = 0; index < threads.size(); ++index) {
        Scored entry;
        entry.id = threads[index].id;
        entry.order = index;
        entry.start = threads[index].start;
        entry.start_in_player = in_player(entry.start);
        entry.start_in_byfron = in_byfron(entry.start);
        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.id);
        if (thread) {
            if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_CONTROL;
                if (GetThreadContext(thread, &ctx)) {
                    entry.rip = ctx.Rip;
                    entry.rip_in_player = in_player(entry.rip);
                    entry.rip_in_byfron = in_byfron(entry.rip);
                    entry.rip_in_ntdll = in_module(ntdll, entry.rip);
                }
                ResumeThread(thread);
            }
            CloseHandle(thread);
        }
        scored.push_back(entry);
    }

    auto tier = [](const Scored& entry) {
        if (entry.rip_in_byfron || entry.start_in_byfron) return 4; // Hyperion-owned
        if (entry.rip_in_player && entry.start_in_player) return 0; // game thread in game code
        if (entry.rip_in_player) return 1;
        if (entry.rip && !entry.rip_in_ntdll) return 2; // other user modules
        if (entry.rip_in_ntdll) return 3; // parked in a wait/syscall stub
        return 2; // RIP probe failed; mid-rank fallback
    };
    std::sort(scored.begin(), scored.end(), [&](const Scored& a, const Scored& b) {
        const int tier_a = tier(a);
        const int tier_b = tier(b);
        if (tier_a != tier_b) return tier_a < tier_b;
        return a.order < b.order;
    });

    std::vector<DWORD> candidates;
    candidates.reserve(scored.size());
    for (const Scored& entry : scored) {
        // Keep every thread as a fallback (oldest included), best tier first.
        candidates.push_back(entry.id);
    }
    return candidates;
}

struct HandleGuard {
    HANDLE handle = nullptr;
    ~HandleGuard() {
        if (handle) CloseHandle(handle);
    }
};

struct RemoteAllocation {
    HANDLE process = nullptr;
    uint64_t address = 0;
    bool owned = true;
    ~RemoteAllocation() {
        if (owned && process && address) {
            std::string ignored;
            remote_free(process, address, ignored);
        }
    }
};

std::vector<uint8_t> build_stub(uint64_t image_base, uint64_t args_base, uint64_t bootstrap, uint64_t status,
                                uint64_t context, uint64_t nt_continue) {
    std::vector<uint8_t> stub;
    stub.reserve(0xA0);
    // sub rsp, 0x30 (0x20 shadow space + 0x10 pad). The hijack entry RSP is
    // 16-byte aligned with no return address, so the frame must be a multiple
    // of 16 for the callee entry (after the call push) to satisfy the x64 ABI.
    stub.insert(stub.end(), {0x48, 0x83, 0xEC, 0x30});
    // mov qword ptr [rsp], 0  (clear return slot)
    stub.insert(stub.end(), {0x48, 0xC7, 0x04, 0x24, 0x00, 0x00, 0x00, 0x00});

    // Signal that the stub started executing.
    // mov rax, status
    stub.insert(stub.end(), {0x48, 0xB8}); append_u64(stub, status);
    // mov dword ptr [rax], Running
    stub.insert(stub.end(), {0xC7, 0x00}); append_u32(stub, kStatusRunning);

    // Second sentinel immediately before the call: a crash observed at
    // StubCallingBootstrap faulted on `call bootstrap` itself (target page
    // not executable / bad address), whereas Running means it died in the
    // stub prologue above.
    // mov rax, status
    stub.insert(stub.end(), {0x48, 0xB8}); append_u64(stub, status);
    // mov dword ptr [rax], StubCallingBootstrap
    stub.insert(stub.end(), {0xC7, 0x00}); append_u32(stub, static_cast<uint32_t>(PayloadStatus::StubCallingBootstrap));

    // call ExekiBootstrap(image_base, args)
    stub.insert(stub.end(), {0x48, 0xB9}); append_u64(stub, image_base); // mov rcx, image_base
    stub.insert(stub.end(), {0x48, 0xBA}); append_u64(stub, args_base);  // mov rdx, args
    stub.insert(stub.end(), {0x48, 0xB8}); append_u64(stub, bootstrap);  // mov rax, bootstrap
    stub.insert(stub.end(), {0xFF, 0xD0});                               // call rax

    // If bootstrap left status as Running, mark failure so the injector does
    // not wait forever on a bootstrap that returned unexpectedly.
    stub.insert(stub.end(), {0x48, 0xB8}); append_u64(stub, status);     // mov rax, status
    stub.insert(stub.end(), {0x81, 0x38}); append_u32(stub, kStatusRunning); // cmp dword ptr [rax], Running
    stub.insert(stub.end(), {0x75, 0x06});                               // jne +6
    stub.insert(stub.end(), {0xC7, 0x00}); append_u32(stub, static_cast<uint32_t>(PayloadStatus::CrtFailure));

    // NtContinue(saved_context, FALSE)
    stub.insert(stub.end(), {0x48, 0xB9}); append_u64(stub, context);    // mov rcx, context
    stub.insert(stub.end(), {0x31, 0xD2});                               // xor edx, edx
    stub.insert(stub.end(), {0x48, 0xB8}); append_u64(stub, nt_continue); // mov rax, NtContinue
    stub.insert(stub.end(), {0xFF, 0xD0});                               // call rax
    stub.push_back(0xCC);
    return stub;
}

bool hijack_thread(HANDLE process, const std::vector<RemoteModule>& modules, LaunchArgs& args, bool suspend_all,
                   const uint8_t* expected_bootstrap, size_t expected_bootstrap_size, std::string& error) {
    const DWORD pid = GetProcessId(process);
    const std::vector<DWORD> candidates = select_threads(process, pid, modules);
    if (candidates.empty()) {
        error = "No suitable target thread was found.";
        return false;
    }

    std::string last_error_text;
    size_t attempts = 0;
    for (const DWORD thread_id : candidates) {
        if (attempts >= 8) break;
        ++attempts;

        HANDLE thread = OpenThread(
            THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_QUERY_INFORMATION,
            FALSE, thread_id);
        if (!thread) {
            last_error_text = last_error("OpenThread");
            continue;
        }
        HandleGuard thread_guard{thread};

        std::vector<HANDLE> suspended;
        if (suspend_all) {
            for (const ThreadInfo& info : snapshot_threads(pid)) {
                if (info.id == thread_id) continue;
                HANDLE other = OpenThread(THREAD_SUSPEND_RESUME, FALSE, info.id);
                if (!other) continue;
                if (SuspendThread(other) != static_cast<DWORD>(-1)) suspended.push_back(other);
                else CloseHandle(other);
            }
        }
        auto resume_others = [&]() {
            for (HANDLE other : suspended) {
                ResumeThread(other);
                CloseHandle(other);
            }
            suspended.clear();
        };

        if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
            last_error_text = last_error("SuspendThread");
            resume_others();
            continue;
        }

        // CONTEXT_ALL (incl. XSTATE/XMM/YMM): CONTEXT_FULL alone drops AVX
        // upper state; restoring it with NtContinue could corrupt the victim
        // thread. Capture/restore the full extended context.
        alignas(16) uint8_t context_storage[kContextStorageSize] = {};
        CONTEXT& context = *reinterpret_cast<CONTEXT*>(context_storage);
        std::memset(&context, 0, sizeof(context));
        context.ContextFlags = CONTEXT_ALL;
        if (!GetThreadContext(thread, &context)) {
            last_error_text = last_error("GetThreadContext");
            ResumeThread(thread);
            resume_others();
            continue;
        }

        RemoteAllocation control;
        control.process = process;
        control.address = remote_alloc(process, kControlSize, PAGE_READWRITE, last_error_text);
        if (!control.address) {
            ResumeThread(thread);
            resume_others();
            continue;
        }
        RemoteAllocation stack;
        stack.process = process;
        stack.address = remote_alloc(process, kStackSize, PAGE_READWRITE, last_error_text);
        if (!stack.address) {
            ResumeThread(thread);
            resume_others();
            continue;
        }
        RemoteAllocation stub_page;
        stub_page.process = process;
        stub_page.address = remote_alloc(process, kControlSize, PAGE_READWRITE, last_error_text);
        if (!stub_page.address) {
            ResumeThread(thread);
            resume_others();
            continue;
        }

        const uint64_t remote_context = control.address + kContextOffset;
        const uint64_t remote_status = control.address + kStatusOffset;
        const uint64_t remote_stub = stub_page.address;

        if (!write_remote(process, remote_context, context_storage, sizeof(context_storage), last_error_text)) {
            ResumeThread(thread);
            resume_others();
            continue;
        }
        const uint32_t pending = kStatusPending;
        if (!write_remote(process, remote_status, &pending, sizeof(pending), last_error_text)) {
            ResumeThread(thread);
            resume_others();
            continue;
        }

        args.saved_context = remote_context;
        args.stub_base = remote_stub;
        args.status = remote_status;
        if (!write_remote(process, args.args_base, &args, sizeof(args), last_error_text)) {
            ResumeThread(thread);
            resume_others();
            continue;
        }

        const std::vector<uint8_t> stub = build_stub(args.image_base, args.args_base, args.bootstrap, remote_status,
                                                     remote_context, args.nt_continue);
        if (!write_remote(process, remote_stub, stub.data(), stub.size(), last_error_text)) {
            ResumeThread(thread);
            resume_others();
            continue;
        }
        FlushInstructionCache(process, reinterpret_cast<LPCVOID>(remote_stub), stub.size());
        DWORD old_protect = 0;
        if (!VirtualProtectEx(process, reinterpret_cast<LPVOID>(remote_stub), 0x1000, PAGE_EXECUTE_READ, &old_protect)) {
            last_error_text = last_error("VirtualProtectEx(stub)");
            ResumeThread(thread);
            resume_others();
            continue;
        }

        const uint64_t stack_top = (stack.address + kStackSize - 0x20) & ~static_cast<uint64_t>(0xF);
        alignas(16) uint8_t redirected_storage[kContextStorageSize] = {};
        std::memcpy(redirected_storage, context_storage, sizeof(context_storage));
        CONTEXT& redirected = *reinterpret_cast<CONTEXT*>(redirected_storage);
        redirected.Rip = remote_stub;
        redirected.Rsp = stack_top;
        if (!SetThreadContext(thread, &redirected)) {
            last_error_text = last_error("SetThreadContext");
            ResumeThread(thread);
            resume_others();
            continue;
        }

        // Pre-flight, microseconds before the victim runs: verify the
        // bootstrap entry page is STILL executable and still holds the
        // bytes we mapped. In a live Hyperion client the section protects
        // applied during mapping may have failed or been reverted by the
        // watchdog between then and now; resuming the hijack anyway calls
        // into a non-executable/tampered page and AVs the whole client at
        // the stub's `call bootstrap` (observed: stage=Running,
        // exit_code=0xC0000005, fault fields zero). Aborting here restores
        // the victim untouched -- the client survives, the error says why.
        {
            DWORD bootstrap_protect = 0;
            DWORD stub_protect = 0;
            bool executable = query_page_protection(process, args.bootstrap, bootstrap_protect) &&
                              is_executable_protection(bootstrap_protect) &&
                              query_page_protection(process, remote_stub, stub_protect) &&
                              is_executable_protection(stub_protect);
            bool bytes_match = true;
            if (executable && expected_bootstrap && expected_bootstrap_size) {
                std::array<uint8_t, 64> seen{};
                const size_t check_size = std::min<size_t>(expected_bootstrap_size, seen.size());
                std::string ignored;
                bytes_match = read_remote(process, args.bootstrap, seen.data(), check_size, ignored) &&
                              std::memcmp(seen.data(), expected_bootstrap, check_size) == 0;
            }
            if (!executable || !bytes_match) {
                char detail[384]{};
                std::snprintf(detail, sizeof(detail),
                              "Refusing to resume hijacked thread: bootstrap at 0x%llX protect=0x%X stub protect=0x%X "
                              "bytes_match=%d. The mapped payload page is not executable as written or was reverted "
                              "(Hyperion tamper check?); aborting before the call so the client is not crashed.",
                              (unsigned long long)args.bootstrap, bootstrap_protect, stub_protect,
                              bytes_match ? 1 : 0);
                (void)SetThreadContext(thread, reinterpret_cast<CONTEXT*>(context_storage));
                ResumeThread(thread);
                resume_others();
                error = detail;
                return false;
            }
        }
        ResumeThread(thread);

        uint64_t cached_fault_code = 0, cached_fault_addr = 0, cached_fault_rva = 0, cached_fault_stage = 0;
        const auto deadline = GetTickCount64() + 2500;
        uint32_t observed = pending;
        // Last status successfully read. A failed ReadProcessMemory during
        // teardown previously overwrote `observed` with Pending, masking
        // the real stage; keep the last good value for exit diagnostics.
        uint32_t last_observed = pending;
        bool last_read_ok = false;
        for (;;) {
            uint32_t current = pending;
            if (ReadProcessMemory(process, reinterpret_cast<LPCVOID>(remote_status), &current, sizeof(current), nullptr)) {
                observed = current;
                last_observed = current;
                last_read_ok = true;
            } else {
                observed = last_observed;
                last_read_ok = false;
            }
            {
                // Cache fault fields while the target is still alive; after
                // an exit-crash the args block is unreadable (all zeros).
                std::string ignored;
                uint64_t fc = 0, fa = 0, fr = 0, fs = 0;
                if (read_remote(process, args.args_base + offsetof(LaunchArgs, fault_code), &fc, sizeof(fc), ignored) && fc) cached_fault_code = fc;
                if (read_remote(process, args.args_base + offsetof(LaunchArgs, fault_address), &fa, sizeof(fa), ignored) && fa) cached_fault_addr = fa;
                if (read_remote(process, args.args_base + offsetof(LaunchArgs, fault_rva), &fr, sizeof(fr), ignored) && fr) cached_fault_rva = fr;
                if (read_remote(process, args.args_base + offsetof(LaunchArgs, fault_stage), &fs, sizeof(fs), ignored) && fs) cached_fault_stage = fs;
            }
            const bool progress = (observed == kStatusPending || observed == kStatusRunning || (observed >= 7 && observed <= 64));
            if (!progress) break;
            DWORD exit_code = 0;
            if (GetExitCodeProcess(process, &exit_code) && exit_code != STILL_ACTIVE) {
                const char* stage = "unknown";
                switch (observed) {
                    case static_cast<uint32_t>(PayloadStatus::Pending): stage = "Pending"; break;
                    case static_cast<uint32_t>(PayloadStatus::Running): stage = "Running(stub entered, bootstrap not yet reported)"; break;
                    case static_cast<uint32_t>(PayloadStatus::StubCallingBootstrap): stage = "StubCallingBootstrap(call to ExekiBootstrap in flight)"; break;
                    case 7: stage = "BootstrapEntered"; break;
                    case 8: stage = "TlsReady"; break;
                    case 9: stage = "CrtInit"; break;
                    case 10: stage = "StartCalled(ExekiStart)"; break;
                    case 11: stage = "TlsAlloc"; break;
                    case 12: stage = "TlsBlockAlloc"; break;
                    case 13: stage = "TlsCopy"; break;
                    case 14: stage = "TlsSetValue"; break;
                    case 15: stage = "TlsCallbacks"; break;
                    case 16: stage = "CrtPreUnwind"; break;
                    case 17: stage = "CrtPreCookie"; break;
                    case 18: stage = "CookieUninitialized"; break;
                    case 19: stage = "CrtEntryCall"; break;
                    case 20: stage = "BootstrapEntryAlive"; break;
                    case 0: stage = "Ok"; break;
                    default: stage = "failure-code"; break;
                }
                uint64_t fault_code = cached_fault_code, fault_rva = cached_fault_rva, fault_addr = cached_fault_addr;
                uint64_t fault_stage = cached_fault_stage;
                // Best-effort final read (process may already be gone; the
                // payload also appends to %TEMP%\exeki-fault.log).
                std::string ignored;
                (void)read_remote(process, args.args_base + offsetof(LaunchArgs, fault_code), &fault_code, sizeof(fault_code), ignored);
                (void)read_remote(process, args.args_base + offsetof(LaunchArgs, fault_address), &fault_addr, sizeof(fault_addr), ignored);
                (void)read_remote(process, args.args_base + offsetof(LaunchArgs, fault_rva), &fault_rva, sizeof(fault_rva), ignored);
                (void)read_remote(process, args.args_base + offsetof(LaunchArgs, fault_stage), &fault_stage, sizeof(fault_stage), ignored);
                char faultbuf[320]{};
                std::snprintf(faultbuf, sizeof(faultbuf),
                              " fault_code=0x%llX fault_addr=0x%llX fault_rva=0x%llX fault_stage=%llu%s",
                              (unsigned long long)fault_code, (unsigned long long)fault_addr, (unsigned long long)fault_rva,
                              (unsigned long long)fault_stage, last_read_ok ? "" : " status_read_failed_at_exit=1");
                if (!fault_code && !fault_rva) {
                    const size_t used = std::strlen(faultbuf);
                    std::snprintf(faultbuf + used, sizeof(faultbuf) - used, "%s", " fault_log=%TEMP%\\exeki-fault.log");
                }
                last_error_text = "Target process exited during bootstrap (stage=" + std::string(stage) + ", status=" + std::to_string(observed) + ", exit_code=" + std::to_string(exit_code) + ")." + faultbuf;
                error = last_error_text;
                return false;
            }
            if (GetTickCount64() >= deadline) {
                SuspendThread(thread);
                SetThreadContext(thread, reinterpret_cast<CONTEXT*>(context_storage));
                ResumeThread(thread);
                resume_others();
                last_error_text = "Timed out while waiting for the payload bootstrap (status=" + std::to_string(observed) + ").";
                // Pending means the stub never executed; try another thread.
                // Running/StubCallingBootstrap means the stub executed but
                // bootstrap hung; no point trying more threads.
                if (observed == kStatusRunning ||
                    observed == static_cast<uint32_t>(PayloadStatus::StubCallingBootstrap)) {
                    error = last_error_text;
                    return false;
                }
                break;
            }
            // 2ms: bootstrap advances Running->...->CRT within a few ms;
            // a 10ms poll could miss every intermediate stage on a crash.
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        resume_others();

        if (observed == static_cast<uint32_t>(PayloadStatus::Ok)) {
            DWORD early_exit = 0;
            if (GetExitCodeProcess(process, &early_exit) && early_exit != STILL_ACTIVE) {
                error = "Target process exited shortly after bootstrap reported Ok (exit_code=" +
                        std::to_string(early_exit) + ").";
                return false;
            }
            // Stub/stack are dead once NtContinue restored the victim
            // (Ok observed + 500ms settle above); free them instead of
            // leaking an executable stub page for the whole session.
            // The args/control block stays: the payload fault recorder
            // and injector diagnostics reference it by address.
            {
                std::string ignored;
                remote_free(process, stub_page.address, ignored);
                remote_free(process, stack.address, ignored);
            }
            control.owned = false;
            stack.owned = false;
            stub_page.owned = false;
            return true;
        }

        if (observed == kStatusPending) {
            // Stub never executed on this thread; try another candidate.
            continue;
        }

        if (observed == kStatusRunning || (observed >= 7 && observed <= 64)) {
            error = "Payload bootstrap did not complete (status=" + std::to_string(observed) + ").";
            return false;
        }

        error = "Payload bootstrap failed with status " + std::to_string(observed) + ".";
        return false;
    }

    error = last_error_text.empty() ? "Payload bootstrap did not execute on any candidate thread." : last_error_text;
    return false;
}

bool erase_headers(HANDLE process, uint64_t image_base, std::string& error) {
    DWORD old = 0;
    if (!VirtualProtectEx(process, reinterpret_cast<LPVOID>(image_base), 0x1000, PAGE_READWRITE, &old)) {
        error = last_error("VirtualProtectEx(headers)");
        return false;
    }
    std::array<uint8_t, 0x1000> zeros{};
    if (!write_remote(process, image_base, zeros.data(), zeros.size(), error)) {
        VirtualProtectEx(process, reinterpret_cast<LPVOID>(image_base), 0x1000, old, &old);
        return false;
    }
    VirtualProtectEx(process, reinterpret_cast<LPVOID>(image_base), 0x1000, PAGE_READONLY, &old);
    return true;
}

}  // namespace

bool inject(HANDLE process, const std::vector<RemoteModule>& modules, const InjectOptions& options, std::string& error) {
    pe::Image image;
    if (!pe::load(options.payload_path, image, error)) return false;

    const uint32_t bootstrap_rva = pe::export_rva(image, "ExekiBootstrap");
    const uint32_t start_rva = pe::export_rva(image, "ExekiStart");
    if (!bootstrap_rva || !start_rva) {
        error = "Payload is missing the ExekiBootstrap/ExekiStart exports.";
        return false;
    }

    uint64_t nt_continue = remote_proc_address(process, modules, "ntdll.dll", "NtContinue", error);
    if (!nt_continue) return false;
    uint64_t rtl_add = remote_proc_address(process, modules, "ntdll.dll", "RtlAddFunctionTable", error);
    if (!rtl_add) return false;
    std::string optional_error;
    uint64_t rtl_delete = remote_proc_address(process, modules, "ntdll.dll", "RtlDeleteFunctionTable", optional_error);

    // Resolve ntdll!LdrpHandleTlsData by pattern (not exported). Pattern from
    // TheCruZ/Simple-Manual-Map-Injector: "44 8D ? 09 [5-24] B2 01 48 8B ? 30 E8"
    // in ntdll .text, then walk back over 0xCC padding to the function start.
    // Verified locally: exactly one hit on this machine's ntdll.
    uint64_t ldrp_handle_tls_data = 0;
    {
        HMODULE local_ntdll = GetModuleHandleW(L"ntdll.dll");
        if (local_ntdll) {
            const uint8_t* base_ptr = reinterpret_cast<const uint8_t*>(local_ntdll);
            // Scan first 4 MiB of ntdll .text region heuristically (module size unknown locally; bounded).
            const size_t scan_size = 0x400000;
            size_t read_len = 0;
            // Read via ReadProcessMemory on self handle for safety.
            std::vector<uint8_t> buf(scan_size);
            SIZE_T got = 0;
            if (ReadProcessMemory(GetCurrentProcess(), base_ptr, buf.data(), scan_size, &got)) {
                read_len = got;
                for (size_t i = 0; i + 16 < read_len; ++i) {
                    if (buf[i] != 0x44 || buf[i+1] != 0x8D || buf[i+3] != 0x09) continue;
                    for (size_t gap = 5; gap < 25; ++gap) {
                        size_t p = i + 4 + gap;
                        if (p + 4 >= read_len) break;
                        if (buf[p] == 0x48 && buf[p+1] == 0x8B && buf[p+3] == 0x30 && buf[p+4] == 0xE8) {
                            size_t pad = i;
                            while (pad > 0 && buf[pad-1] == 0xCC) --pad;
                            size_t func = pad;
                            while (func < read_len && buf[func] == 0xCC) ++func;
                            const uint64_t local_func = reinterpret_cast<uint64_t>(base_ptr) + func;
                            const RemoteModule* remote_ntdll = find_module(modules, "ntdll.dll");
                            if (remote_ntdll) {
                                ldrp_handle_tls_data = remote_ntdll->base + (local_func - reinterpret_cast<uint64_t>(base_ptr));
                            }
                            break;
                        }
                    }
                    if (ldrp_handle_tls_data) break;
                }
            }
        }
    }

    uint64_t fn_tls_alloc = remote_proc_address(process, modules, "kernel32.dll", "TlsAlloc", error);
    if (!fn_tls_alloc) return false;
    uint64_t fn_tls_set_value = remote_proc_address(process, modules, "kernel32.dll", "TlsSetValue", error);
    if (!fn_tls_set_value) return false;
    uint64_t fn_virtual_alloc = remote_proc_address(process, modules, "kernel32.dll", "VirtualAlloc", error);
    if (!fn_virtual_alloc) return false;

    void* allocated = VirtualAllocEx(process, reinterpret_cast<LPVOID>(image.preferred_base), image.size_of_image,
                                     MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!allocated) {
        allocated = VirtualAllocEx(process, nullptr, image.size_of_image, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    }
    if (!allocated) {
        error = last_error("VirtualAllocEx(payload)");
        return false;
    }
    const uint64_t image_base = reinterpret_cast<uint64_t>(allocated);

    std::vector<uint8_t> mapped;
    if (!build_image(image, image_base, mapped, error) ||
        !resolve_imports(process, modules, image, mapped, error)) {
        std::string ignored;
        remote_free(process, image_base, ignored);
        return false;
    }
    if (!write_remote(process, image_base, mapped.data(), mapped.size(), error)) {
        std::string ignored;
        remote_free(process, image_base, ignored);
        return false;
    }
    FlushInstructionCache(process, reinterpret_cast<LPCVOID>(image_base), mapped.size());

    // Capture the bootstrap entry bytes exactly as mapped (post-reloc /
    // post-IAT) for the hijack pre-flight read-back check.
    std::array<uint8_t, 64> expected_bootstrap{};
    size_t expected_bootstrap_size = 0;
    if (static_cast<uint64_t>(bootstrap_rva) + expected_bootstrap.size() <= mapped.size()) {
        memcpy(expected_bootstrap.data(), mapped.data() + bootstrap_rva, expected_bootstrap.size());
        expected_bootstrap_size = expected_bootstrap.size();
    }

    for (const pe::Section& section : image.sections) {
        if (section.virtual_size == 0 && section.raw_size == 0) continue;
        DWORD old = 0;
        // Checked: previously ignored. A failed protect left .text
        // PAGE_READWRITE (non-executable); the hijack stub then AV'd on
        // `call bootstrap` and took the whole live client down with
        // 0xC0000005 at stage=Running. Fail cleanly here instead.
        if (!VirtualProtectEx(process, reinterpret_cast<LPVOID>(image_base + section.virtual_address),
                              std::max<uint32_t>(section.virtual_size, section.raw_size),
                              section_protection_wx(section.characteristics), &old)) {
            error = last_error(("VirtualProtectEx(section " + section.name + ")").c_str());
            std::string ignored;
            remote_free(process, image_base, ignored);
            return false;
        }
        // Verify the requested protection actually took effect on the page
        // holding the section start (guards against silent reverts).
        DWORD actual = 0;
        const DWORD wanted = section_protection_wx(section.characteristics) & 0xFF;
        if (query_page_protection(process, image_base + section.virtual_address, actual) &&
            (actual & 0xFF) != wanted && !(wanted == PAGE_EXECUTE_READ && (actual & 0xFF) == PAGE_EXECUTE_READWRITE)) {
            char detail[256]{};
            std::snprintf(detail, sizeof(detail),
                          "Section %s protection reverted: wanted 0x%X, got 0x%X at 0x%llX (Hyperion?).",
                          section.name.c_str(), wanted, actual & 0xFF,
                          (unsigned long long)(image_base + section.virtual_address));
            error = detail;
            std::string ignored;
            remote_free(process, image_base, ignored);
            return false;
        }
    }

    {
        DWORD bootstrap_protect = 0;
        if (!query_page_protection(process, image_base + bootstrap_rva, bootstrap_protect) ||
            !is_executable_protection(bootstrap_protect)) {
            char detail[256]{};
            std::snprintf(detail, sizeof(detail),
                          "Mapped bootstrap page at 0x%llX is not executable (protect=0x%X); refusing to hijack.",
                          (unsigned long long)(image_base + bootstrap_rva), bootstrap_protect);
            error = detail;
            std::string ignored;
            remote_free(process, image_base, ignored);
            return false;
        }
    }

    const pe::Section* pdata = find_section(image, ".pdata");

    constexpr uint32_t kArgsSize = 0x1000;
    RemoteAllocation args_alloc;
    args_alloc.process = process;
    args_alloc.address = remote_alloc(process, kArgsSize, PAGE_READWRITE, error);
    if (!args_alloc.address) {
        std::string ignored;
        remote_free(process, image_base, ignored);
        return false;
    }

    LaunchArgs args = options.args;
    args.image_base = image_base;
    args.image_size = image.size_of_image;
    args.image_entry = image_base + image.entry_rva;
    args.bootstrap = image_base + bootstrap_rva;
    args.start = image_base + start_rva;
    args.nt_continue = nt_continue;
    args.rtl_add_function_table = rtl_add;
    args.rtl_delete_function_table = rtl_delete;
    args.ldrp_handle_tls_data = ldrp_handle_tls_data;
    args.security_cookie_addr = image.security_cookie_rva ? image_base + image.security_cookie_rva : 0;
    // Reseed a still-default security cookie before bootstrap: with the
    // loader bypassed, nobody initializes __security_cookie, and /GS code
    // in CRT startup faults or fails the cookie check. Randomize when the
    // slot still holds the link-time default (or zero).
    if (args.security_cookie_addr) {
        uint64_t current = 0;
        if (read_remote(process, args.security_cookie_addr, &current, sizeof(current), error)) {
            if (current == 0 || current == 0x00002B992DDFA232ull) {
                uint64_t seed = 0;
                // Cheap entropy: time + pid + stack-ish mix via GetTickCount64.
                seed = (static_cast<uint64_t>(GetTickCount64()) << 32) ^
                       static_cast<uint64_t>(GetProcessId(process)) ^ 0x9E3779B97F4A7C15ull;
                if ((seed & static_cast<uint64_t>(0xFFFF0000FFFF0000ull)) == 0) seed |= 0x00002B992DDFA232ull;
                seed &= ~static_cast<uint64_t>(0xFFFF000000000000ull);
                (void)write_remote(process, args.security_cookie_addr, &seed, sizeof(seed), error);
            }
        }
    }
    args.fn_tls_alloc = fn_tls_alloc;
    args.fn_tls_set_value = fn_tls_set_value;
    args.fn_virtual_alloc = fn_virtual_alloc;
    args.args_base = args_alloc.address;
    args.args_size = kArgsSize;
    args.tls_index_rva = image.tls.index_rva;
    args.tls_raw_start_rva = image.tls.raw_start_rva;
    args.tls_raw_end_rva = image.tls.raw_end_rva;
    args.tls_zero_fill = image.tls.zero_fill;
    args.tls_callbacks_rva = image.tls.callbacks_rva;
    args.pdata_rva = pdata ? pdata->virtual_address : 0;
    args.pdata_size = pdata ? pdata->virtual_size : 0;
    args.target_pid = GetProcessId(process);
    if (options.erase_headers) args.flags |= kFlagEraseHeaders;
    if (!options.pipe_name.empty()) wcsncpy_s(args.pipe_name, options.pipe_name.c_str(), _TRUNCATE);
    if (!args.client_version[0]) strncpy_s(args.client_version, "unknown", _TRUNCATE);

    if (!hijack_thread(process, modules, args, options.suspend_all, expected_bootstrap.data(),
                       expected_bootstrap_size, error)) {
        return false;
    }

    if (options.erase_headers) {
        std::string header_error;
        erase_headers(process, image_base, header_error);
    }
    return true;
}

}  // namespace exeki
