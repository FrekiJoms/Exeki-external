#pragma once

#include <Windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace exeki {

struct RemoteModule {
    std::string name;
    std::wstring path;
    uint64_t base = 0;
    uint64_t size = 0;
};

std::string narrow(const std::wstring& value);
std::wstring widen(const std::string& value);
std::string win32_error(DWORD code);
std::string last_error(const char* prefix);

bool enable_debug_privilege(std::string& error);
HANDLE open_process(uint32_t pid, std::string& error);
std::vector<RemoteModule> snapshot_modules(uint32_t pid, std::string& error);
const RemoteModule* find_module(const std::vector<RemoteModule>& modules, const std::string& name);

bool is_hyperion_protected(HANDLE process, const std::vector<RemoteModule>& modules, bool& protected_client, std::string& error);
uint64_t remote_proc_address(HANDLE process, const std::vector<RemoteModule>& modules, const char* module_name, const char* function_name, std::string& error);

bool read_remote(HANDLE process, uint64_t address, void* buffer, size_t size, std::string& error);
bool write_remote(HANDLE process, uint64_t address, const void* buffer, size_t size, std::string& error);
bool protect_remote(HANDLE process, uint64_t address, size_t size, DWORD protection, DWORD& previous, std::string& error);
uint64_t remote_alloc(HANDLE process, size_t size, DWORD protection, std::string& error);
bool remote_free(HANDLE process, uint64_t address, std::string& error);

}  // namespace exeki
