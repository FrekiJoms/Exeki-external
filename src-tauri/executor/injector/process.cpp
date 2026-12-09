#include "process.h"

#include <TlHelp32.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <thread>

namespace exeki {
namespace {

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

bool has_byfron_section(HANDLE process, uint64_t base, bool& found) {
    found = false;
    IMAGE_DOS_HEADER dos{};
    if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(base), &dos, sizeof(dos), nullptr)) return false;
    if (dos.e_magic != IMAGE_DOS_SIGNATURE) return false;
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(base + static_cast<uint64_t>(dos.e_lfanew)), &nt, sizeof(nt), nullptr)) return false;
    if (nt.Signature != IMAGE_NT_SIGNATURE) return false;

    const uint64_t section_address = base + static_cast<uint64_t>(dos.e_lfanew) + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
    const uint32_t count = std::min<uint32_t>(nt.FileHeader.NumberOfSections, 96);
    for (uint32_t index = 0; index < count; ++index) {
        IMAGE_SECTION_HEADER section{};
        if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(section_address + index * sizeof(IMAGE_SECTION_HEADER)), &section, sizeof(section), nullptr)) {
            return false;
        }
        char name[9]{};
        memcpy(name, section.Name, 8);
        if (lower_ascii(name) == ".byfron") {
            found = true;
            return true;
        }
    }
    return true;
}

}  // namespace

std::string narrow(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring widen(const std::string& value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring result(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), result.data(), size);
    return result;
}

std::string win32_error(DWORD code) {
    return std::system_category().message(static_cast<int>(code));
}

std::string last_error(const char* prefix) {
    return std::string(prefix) + ": " + win32_error(GetLastError());
}

bool enable_debug_privilege(std::string& error) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        error = last_error("OpenProcessToken");
        return false;
    }
    LUID luid{};
    if (!LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &luid)) {
        error = last_error("LookupPrivilegeValue");
        CloseHandle(token);
        return false;
    }
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Luid = luid;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);
    const BOOL adjusted = AdjustTokenPrivileges(token, FALSE, &privileges, sizeof(privileges), nullptr, nullptr);
    const DWORD adjust_error = GetLastError();
    CloseHandle(token);
    if (!adjusted || adjust_error == ERROR_NOT_ALL_ASSIGNED) {
        error = "SeDebugPrivilege is not available; continuing with the caller's existing access.";
        return false;
    }
    return true;
}

HANDLE open_process(uint32_t pid, std::string& error) {
    constexpr DWORD rights = PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION;
    HANDLE process = OpenProcess(rights, FALSE, pid);
    if (!process) {
        process = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    }
    if (!process) {
        error = last_error("OpenProcess");
        return nullptr;
    }
    return process;
}

std::vector<RemoteModule> snapshot_modules(uint32_t pid, std::string& error) {
    std::vector<RemoteModule> modules;
    HANDLE snapshot = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 20; ++attempt) {
        snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snapshot != INVALID_HANDLE_VALUE) break;
        const DWORD code = GetLastError();
        if (code != ERROR_BAD_LENGTH) break;
        Sleep(50);
    }
    if (snapshot == INVALID_HANDLE_VALUE) {
        error = last_error("CreateToolhelp32Snapshot(modules)");
        return modules;
    }

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Module32FirstW(snapshot, &entry)) {
        do {
            RemoteModule module;
            module.name = lower_ascii(narrow(entry.szModule));
            module.path = entry.szExePath;
            module.base = reinterpret_cast<uint64_t>(entry.modBaseAddr);
            module.size = entry.modBaseSize;
            if (!module.name.empty()) modules.push_back(std::move(module));
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    if (modules.empty()) {
        error = "No modules could be enumerated for the target process.";
    }
    return modules;
}

const RemoteModule* find_module(const std::vector<RemoteModule>& modules, const std::string& name) {
    const std::string wanted = lower_ascii(name);
    for (const RemoteModule& module : modules) {
        if (module.name == wanted) return &module;
    }
    return nullptr;
}

bool is_hyperion_protected(HANDLE process, const std::vector<RemoteModule>& modules, bool& protected_client, std::string& error) {
    protected_client = false;
    error.clear();

    for (const RemoteModule& module : modules) {
        bool found = false;
        if (has_byfron_section(process, module.base, found) && found) {
            protected_client = true;
            return true;
        }
    }

    // Recent Windows clients keep the protected runtime in RobloxPlayerBeta.dll.
    // Its presence is a useful secondary signal when the section was renamed.
    if (find_module(modules, "robloxplayerbeta.dll")) {
        protected_client = true;
    }
    return true;
}

uint64_t remote_proc_address(HANDLE, const std::vector<RemoteModule>& modules, const char* module_name, const char* function_name, std::string& error) {
    HMODULE local_module = GetModuleHandleA(module_name);
    if (!local_module) local_module = LoadLibraryA(module_name);
    if (!local_module) {
        error = last_error((std::string("LoadLibrary(") + module_name + ")").c_str());
        return 0;
    }
    FARPROC local_address = GetProcAddress(local_module, function_name);
    if (!local_address) {
        error = std::string("GetProcAddress(") + module_name + "!" + function_name + ") failed.";
        return 0;
    }

    HMODULE containing = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(local_address),
            &containing)) {
        error = last_error("GetModuleHandleExW");
        return 0;
    }
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(containing, path, MAX_PATH)) {
        error = last_error("GetModuleFileNameW");
        return 0;
    }
    const std::wstring containing_name = std::filesystem::path(path).filename().wstring();
    const RemoteModule* remote = find_module(modules, narrow(containing_name));
    if (!remote) {
        error = "The module containing " + std::string(containing_name.begin(), containing_name.end()) + " is not loaded in the target.";
        return 0;
    }
    const uint64_t local_base = reinterpret_cast<uint64_t>(containing);
    return remote->base + (reinterpret_cast<uint64_t>(local_address) - local_base);
}

bool read_remote(HANDLE process, uint64_t address, void* buffer, size_t size, std::string& error) {
    size_t done = 0;
    auto* target = static_cast<uint8_t*>(buffer);
    while (done < size) {
        SIZE_T read = 0;
        if (!ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address + done), target + done, size - done, &read) || read == 0) {
            error = last_error("ReadProcessMemory");
            return false;
        }
        done += read;
    }
    return true;
}

bool write_remote(HANDLE process, uint64_t address, const void* buffer, size_t size, std::string& error) {
    size_t done = 0;
    const auto* source = static_cast<const uint8_t*>(buffer);
    int partial_retries = 0;
    while (done < size) {
        SIZE_T written = 0;
        const BOOL ok = WriteProcessMemory(process, reinterpret_cast<LPVOID>(address + done), source + done, size - done, &written);
        if (written > 0) {
            done += written;
            // ERROR_PARTIAL_COPY (299) with written>0 is progress, not failure:
            // keep writing the remainder (page-boundary / protection edges).
            if (ok || GetLastError() == ERROR_PARTIAL_COPY) {
                if (done < size) continue;
                return true;
            }
        }
        if (!ok && GetLastError() == ERROR_PARTIAL_COPY && partial_retries < 16) {
            // No bytes this round but partial-copy semantics: retry remainder.
            ++partial_retries;
            continue;
        }
        error = last_error("WriteProcessMemory");
        return false;
    }
    return true;
}

bool protect_remote(HANDLE process, uint64_t address, size_t size, DWORD protection, DWORD& previous, std::string& error) {
    if (!VirtualProtectEx(process, reinterpret_cast<LPVOID>(address), size, protection, &previous)) {
        error = last_error("VirtualProtectEx");
        return false;
    }
    return true;
}

uint64_t remote_alloc(HANDLE process, size_t size, DWORD protection, std::string& error) {
    void* address = VirtualAllocEx(process, nullptr, size, MEM_COMMIT | MEM_RESERVE, protection);
    if (!address) {
        error = last_error("VirtualAllocEx");
        return 0;
    }
    return reinterpret_cast<uint64_t>(address);
}

bool remote_free(HANDLE process, uint64_t address, std::string& error) {
    if (address && !VirtualFreeEx(process, reinterpret_cast<LPVOID>(address), 0, MEM_RELEASE)) {
        error = last_error("VirtualFreeEx");
        return false;
    }
    return true;
}

}  // namespace exeki
