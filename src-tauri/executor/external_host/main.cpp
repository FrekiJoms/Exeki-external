// Exeki External host.
//
// This process attaches to a live RobloxPlayerBeta.exe from the outside. It
// never maps a DLL or PE into the game: every operation is performed with
// ReadProcessMemory / WriteProcessMemory / VirtualAllocEx and a temporary
// thread hijack. Luau source is compiled in this host with the vendored
// Roblox-patched Luau compiler, then the bytecode is written into the target
// and loaded through Roblox's own luau_load / lua_resume.
//
// The bridge is intentionally explicit about its limits:
//   * It depends on version-specific signatures and profile offsets.
//   * Roblox's Hyperion may detect or terminate unstable thread hijacks.
//   * Stop is cooperative: scripts that never call print/warn can keep running.
// Re-test after every Roblox update and refresh the profile/signatures.

#include <Windows.h>
#include <TlHelp32.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "lua.h"
#include "Luau/BytecodeBuilder.h"
#include "Luau/BytecodeUtils.h"
#include "Luau/Compiler.h"

#include "../injector/json.h"
#include "../injector/process.h"

namespace {

// ---------------------------------------------------------------------------
// Tunables
// ---------------------------------------------------------------------------
constexpr size_t kMaxSource = 1024 * 1024;
constexpr size_t kMaxOutput = 1024 * 1024;
constexpr size_t kMaxEvents = 2000;
constexpr size_t kMaxTextChunk = 64 * 1024;
constexpr size_t kMaxWrapperOutputLines = 4000;
constexpr size_t kMaxArrayRead = 512;
constexpr size_t kMaxNodeCount = 1u << 20;

constexpr DWORD kCallTimeoutMs = 15000;
constexpr DWORD kWarmupDeadlineMs = 60000;
constexpr DWORD kMaxRunMs = 30000; // cooperative: script may keep running in-game if it never yields/checks

// ---------------------------------------------------------------------------
// Roblox / Luau layout offsets (Roblox 0.749, live-confirmed from 23236).
// The vendored lstate.h layout does not match this build; these constants were
// derived from live disassembly (checkstack/resume/pushthread/f_call).
// ---------------------------------------------------------------------------
constexpr uint64_t kStateStatus = 0x03;
constexpr uint64_t kStateIsActive = 0x06;
constexpr uint64_t kStateNccalls = 0x18;     // uint16
constexpr uint64_t kStateBaseCcalls = 0x1A;  // uint16
constexpr uint64_t kStateUserdata = 0x10; // confirmed: per-thread extraspace pointer
constexpr uint64_t kStateCi = 0x38;
constexpr uint64_t kStateStackLast = 0x40;
constexpr uint64_t kStateGlobal = 0x48;
constexpr uint64_t kStateStack = 0x50;
constexpr uint64_t kStateBase = 0x58;
constexpr uint64_t kStateTop = 0x60;
constexpr uint64_t kStateBaseCi = 0x70;
constexpr uint64_t kStateGt = 0x78; // confirmed by luaE_newthread/getfenv: L->gt

// Global-state offsets (live-confirmed where noted).
constexpr uint64_t kGlobalGCthreshold = 0x00;
constexpr uint64_t kGlobalGcStop = 0x45; // byte flag toggled by GC pause path
constexpr uint64_t kGlobalMainThread = 0x70; // confirmed by lua_pushthread
// 0.749: lua_newthread calls global+0x698 as userthread(L, L1) (live-confirmed).
// Exact-version layout splits this as global.cb +0x630 + userthread +0x68.
constexpr uint64_t kGlobalCb = 0x630;
constexpr uint64_t kCallbackUserthread = 0x68;

constexpr uint64_t kTableLsizenode = 0x04;
constexpr uint64_t kTableSizearray = 0x08;
constexpr uint64_t kTableNode = 0x10;
constexpr uint64_t kTableArray = 0x18;

constexpr uint64_t kStringLen = 0x14;
constexpr uint64_t kStringData = 0x18;

constexpr uint64_t kClosureProto = 0x20;

constexpr uint64_t kProtoUserdata = 0x40;
constexpr uint64_t kProtoChildren = 0x48;
constexpr uint64_t kProtoChildCount = 0xA0;

constexpr uint64_t kExtraShared = 0x18;
constexpr uint64_t kExtraCapabilities = 0x38;
constexpr uint64_t kExtraIdentity = 0x40; // exact-version RobloxExtraSpace::identity
constexpr uint64_t kExtraSize = 0xA8;

// ---------------------------------------------------------------------------
// Remote call layout. The machine-code stubs in this file depend on it.
// ---------------------------------------------------------------------------
struct CallData {
    uint64_t fn;          // 0x00
    uint64_t result;      // 0x08
    uint64_t args[8];     // 0x10 .. 0x4F
    uint64_t done;        // 0x50
    uint64_t context;     // 0x58
    uint64_t nt_continue; // 0x60
    uint64_t anchor;      // 0x68 (new-thread stub only)
};
static_assert(offsetof(CallData, done) == 0x50, "CallData.done offset");
static_assert(offsetof(CallData, context) == 0x58, "CallData.context offset");
static_assert(offsetof(CallData, nt_continue) == 0x60, "CallData.nt_continue offset");
static_assert(offsetof(CallData, anchor) == 0x68, "CallData.anchor offset");
static_assert(sizeof(CallData) == 0x70, "CallData size");

struct RemoteTValue {
    uint64_t value;
    uint32_t extra;
    uint8_t tt;
    uint8_t padding[3];
};
static_assert(sizeof(RemoteTValue) == 16, "RemoteTValue size");

struct FieldValue {
    bool found = false;
    uint64_t node_address = 0;
    RemoteTValue value{};
};

// ---------------------------------------------------------------------------
// Global session state.
// ---------------------------------------------------------------------------
HANDLE g_process = nullptr;
HANDLE g_thread_process = nullptr;
DWORD g_pid = 0;
uint64_t g_base = 0;
uint64_t g_module_size = 0;
std::vector<exeki::RemoteModule> g_modules;
std::vector<DWORD> g_thread_candidates;

uint64_t g_script_context = 0;
uint64_t g_root = 0;
uint64_t g_gt = 0;

uint64_t g_get_lua_state = 0;
uint64_t g_newthread = 0;   // luaE_newthread
uint64_t g_luau_load = 0;
uint64_t g_lua_resume = 0;
uint64_t g_load_context_run = 0;
uint64_t g_luaD_rawrunprotected = 0;
uint64_t g_nt_continue = 0;

uint8_t g_opcode_lookup[256] = {};
uint64_t g_null_cell = 0;
uint64_t g_identity_cell = 0;
uint64_t g_script_cell = 0;
uint64_t g_max_caps_cell = 0;

std::atomic<bool> g_ready{false};
std::atomic<bool> g_shutdown{false};

struct RunJob {
    std::string id;
    std::string source;
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
};

std::mutex g_run_mutex;
std::shared_ptr<RunJob> g_active_run;

std::mutex g_io_mutex;

// ---------------------------------------------------------------------------
// Profile
// ---------------------------------------------------------------------------
struct Profile {
    uint64_t nilobject = 0;
    uint64_t dummynode = 0;
    uint64_t get_lua_state = 0;
    uint64_t opcode_table = 0;
    uint64_t whjs_vtable = 0;
    uint64_t task_scheduler = 0;
    uint64_t luau_execute = 0;
    uint64_t lua_resume = 0;
    uint64_t luau_load = 0;
    uint64_t lua_newthread = 0;
    uint64_t load_context_run = 0;      // 0.749: LoadContext::run (no standalone luau_load)
    uint64_t luaD_rawrunprotected = 0;  // 0.749: luaD_rawrunprotected
    uint32_t require_bypass = 0;
    uint32_t to_resume = 0;
    uint32_t job_script_context = 0;
    uint32_t jobs_begin = 0;
    uint32_t jobs_end = 0;
    std::string sig_lua_resume;
    std::string sig_luau_load;
    std::string sig_luae_newthread;
};

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool json_u64(const std::string& text, const char* key, uint64_t& out) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos);
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) ++pos;
    if (pos >= text.size()) return false;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text.c_str() + pos, &end, 0);
    if (end == text.c_str() + pos) return false;
    out = static_cast<uint64_t>(value);
    return true;
}

bool json_offset(const std::string& text, const char* snake, const char* camel, uint64_t& out) {
    return json_u64(text, snake, out) || (camel && json_u64(text, camel, out));
}

bool load_profile(const std::string& path, Profile& profile) {
    const std::string text = read_file(path);
    if (text.empty()) return false;

    uint64_t value = 0;
    if (json_offset(text, "nilobject", "nilObject", value)) profile.nilobject = value;
    if (json_offset(text, "dummynode", "dummyNode", value)) profile.dummynode = value;
    if (json_offset(text, "get_lua_state", "getLuaState", value)) profile.get_lua_state = value;
    if (json_offset(text, "opcode_table", "opcodeTable", value)) profile.opcode_table = value;
    if (json_offset(text, "whjs_vtable", "whjsVtable", value)) profile.whjs_vtable = value;
    if (json_offset(text, "task_scheduler", "taskScheduler", value)) profile.task_scheduler = value;
    if (json_offset(text, "luau_execute", "luauExecute", value)) profile.luau_execute = value;
    if (json_offset(text, "lua_resume", "luaResume", value)) profile.lua_resume = value;
    if (json_offset(text, "luau_load", "luauLoad", value)) profile.luau_load = value;
    if (json_offset(text, "lua_newthread", "luaNewthread", value)) profile.lua_newthread = value;
    if (json_offset(text, "load_context_run", "loadContextRun", value)) profile.load_context_run = value;
    if (json_offset(text, "luaD_rawrunprotected", "luaDRawrunprotected", value)) profile.luaD_rawrunprotected = value;
    if (json_offset(text, "luad_rawrunprotected", "luadRawrunprotected", value)) profile.luaD_rawrunprotected = value;
    if (json_offset(text, "require_bypass", "requireBypass", value)) profile.require_bypass = static_cast<uint32_t>(value);
    if (json_offset(text, "to_resume", "toResume", value)) profile.to_resume = static_cast<uint32_t>(value);
    if (json_offset(text, "job_script_context", "jobScriptContext", value)) profile.job_script_context = static_cast<uint32_t>(value);
    if (json_offset(text, "jobs_begin", "jobsBegin", value)) profile.jobs_begin = static_cast<uint32_t>(value);
    if (json_offset(text, "jobs_end", "jobsEnd", value)) profile.jobs_end = static_cast<uint32_t>(value);

    // Optional signature overrides (flat JSON strings).
    std::map<std::string, exeki::json::Value> obj;
    std::string err;
    if (exeki::json::parse_object(text, obj, err)) {
        auto get = [&](const char* k) -> std::string {
            auto it = obj.find(k);
            if (it == obj.end() || it->second.is_number) return {};
            return it->second.string;
        };
        profile.sig_lua_resume = get("sig_lua_resume");
        profile.sig_luau_load = get("sig_luau_load");
        profile.sig_luae_newthread = get("sig_luae_newthread");
    }

    return profile.task_scheduler && profile.whjs_vtable && profile.get_lua_state &&
           profile.opcode_table && profile.jobs_begin && profile.jobs_end &&
           profile.job_script_context;
}

// ---------------------------------------------------------------------------
// Memory helpers
// ---------------------------------------------------------------------------
bool read_mem(uint64_t address, void* out, size_t size) {
    if (!g_process || !address || !size) return false;
    SIZE_T read = 0;
    return ReadProcessMemory(g_process, reinterpret_cast<LPCVOID>(address), out, size, &read) && read == size;
}

template <typename T>
bool read_at(uint64_t address, T& value) {
    return read_mem(address, &value, sizeof(T));
}

bool write_mem(uint64_t address, const void* data, size_t size) {
    if (!g_process || !address || !size) return false;
    SIZE_T written = 0;
    return WriteProcessMemory(g_process, reinterpret_cast<LPVOID>(address), data, size, &written) && written == size;
}

bool read_string(uint64_t string_object, std::string& out, size_t max_length = 1024 * 1024) {
    if (!string_object) return false;
    uint32_t length = 0;
    if (!read_at(string_object + kStringLen, length)) return false;
    if (length > max_length) return false;
    out.resize(length);
    if (length && !read_mem(string_object + kStringData, out.data(), length)) {
        out.clear();
        return false;
    }
    return true;
}

bool table_header(uint64_t table, uint8_t& lsizenode, int32_t& sizearray, uint64_t& node, uint64_t& array) {
    if (!read_at(table + kTableLsizenode, lsizenode)) return false;
    if (!read_at(table + kTableSizearray, sizearray)) return false;
    if (!read_at(table + kTableNode, node)) return false;
    if (!read_at(table + kTableArray, array)) return false;
    return sizearray >= 0;
}

bool find_table_field(uint64_t table, const char* key, FieldValue& out) {
    out = FieldValue{};
    if (!table || !key) return false;

    uint8_t lsizenode = 0;
    int32_t sizearray = 0;
    uint64_t node = 0;
    uint64_t array = 0;
    if (!table_header(table, lsizenode, sizearray, node, array)) return false;

    const uint64_t count = 1ull << lsizenode;
    if (count > kMaxNodeCount) return false;
    if (count && !node) return false;

    std::vector<uint8_t> nodes(static_cast<size_t>(count) * 32);
    if (count && !read_mem(node, nodes.data(), nodes.size())) return false;

    const size_t key_length = std::strlen(key);
    for (uint64_t index = 0; index < count; ++index) {
        const uint8_t* entry = nodes.data() + index * 32;
        const uint8_t key_type = entry[28];
        if (key_type != LUA_TSTRING) continue;
        uint64_t key_string = 0;
        std::memcpy(&key_string, entry + 16, sizeof(key_string));
        if (!key_string) continue;

        std::string candidate;
        if (!read_string(key_string, candidate, 4096)) continue;
        if (candidate.size() != key_length || std::memcmp(candidate.data(), key, key_length) != 0) continue;

        out.found = true;
        out.node_address = node + index * 32;
        std::memcpy(&out.value, entry, sizeof(out.value));
        return true;
    }
    return true;
}

double as_number(const RemoteTValue& value) {
    if (value.tt != LUA_TNUMBER) return 0.0;
    double number = 0.0;
    std::memcpy(&number, &value.value, sizeof(number));
    return number;
}

bool find_global_table(uint64_t& table) {
    table = 0;
    if (!g_root || !g_gt) return false;
    FieldValue field;
    if (!find_table_field(g_gt, "__EXEKI_STATE", field)) return false;
    if (!field.found || field.value.tt != LUA_TTABLE) return false;
    table = field.value.value;
    return table != 0;
}

// ---------------------------------------------------------------------------
// JSON output
// ---------------------------------------------------------------------------
std::string hex64(uint64_t value) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "0x%llx", static_cast<unsigned long long>(value));
    return buffer;
}

void emit_line(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_io_mutex);
    std::cout << line << '\n';
    std::cout.flush();
}

void emit_status(const char* event, const std::string& detail, uint64_t script_context = 0, uint64_t base = 0) {
    std::string line = "{\"event\":\"";
    line += exeki::json::escape(event);
    line += "\",\"detail\":\"";
    line += exeki::json::escape(detail);
    line += "\"";
    if (script_context) {
        line += ",\"scriptContext\":\"";
        line += hex64(script_context);
        line += "\"";
    }
    if (base) {
        line += ",\"base\":\"";
        line += hex64(base);
        line += "\"";
    }
    line += "}";
    emit_line(line);
}

void emit_run_event(const std::string& id, const std::string& kind, const std::string& text) {
    std::string trimmed = text;
    if (trimmed.size() > kMaxTextChunk) {
        trimmed.resize(kMaxTextChunk);
        trimmed += "...";
    }
    std::string line = "{\"event\":\"run\",\"run_id\":\"";
    line += exeki::json::escape(id);
    line += "\",\"kind\":\"";
    line += exeki::json::escape(kind);
    line += "\",\"text\":\"";
    line += exeki::json::escape(trimmed);
    line += "\"}";
    emit_line(line);
}

void emit_pong(const std::string& id) {
    std::string line = "{\"event\":\"pong\",\"id\":\"";
    line += exeki::json::escape(id);
    line += "\"}";
    emit_line(line);
}

// ---------------------------------------------------------------------------
// Signature scanning
// ---------------------------------------------------------------------------
struct Pattern {
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> mask;
};

bool parse_pattern(const char* text, Pattern& pattern) {
    pattern.bytes.clear();
    pattern.mask.clear();
    const char* cursor = text;
    while (*cursor) {
        while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n') ++cursor;
        if (!*cursor) break;
        if (cursor[0] == '?' && (cursor[1] == '?' || cursor[1] == ' ' || cursor[1] == '\0')) {
            pattern.bytes.push_back(0);
            pattern.mask.push_back(0);
            cursor += (cursor[1] == '?') ? 2 : 1;
            continue;
        }
        char* end = nullptr;
        const unsigned long value = std::strtoul(cursor, &end, 16);
        if (end == cursor || value > 0xFF) return false;
        pattern.bytes.push_back(static_cast<uint8_t>(value));
        pattern.mask.push_back(1);
        cursor = end;
    }
    return !pattern.bytes.empty();
}

struct SectionInfo {
    uint64_t base = 0;
    uint64_t size = 0;
};

std::vector<SectionInfo> executable_sections() {
    std::vector<SectionInfo> sections;
    IMAGE_DOS_HEADER dos{};
    if (!read_mem(g_base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) return sections;
    IMAGE_NT_HEADERS64 nt{};
    if (!read_mem(g_base + static_cast<uint64_t>(dos.e_lfanew), &nt, sizeof(nt))) return sections;
    if (nt.Signature != IMAGE_NT_SIGNATURE) return sections;

    const uint64_t section_address = g_base + static_cast<uint64_t>(dos.e_lfanew) +
                                     offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                                     nt.FileHeader.SizeOfOptionalHeader;
    const size_t count = nt.FileHeader.NumberOfSections;
    if (count > 96) return sections;

    for (size_t index = 0; index < count; ++index) {
        IMAGE_SECTION_HEADER header{};
        if (!read_mem(section_address + index * sizeof(header), &header, sizeof(header))) break;
        char name[9]{};
        std::memcpy(name, header.Name, 8);
        const bool is_text = _stricmp(name, ".text") == 0;
        // Hyperion clears the execute flag on the on-disk image; include .text by
        // name so the scan still covers the code section if the live headers are
        // similarly stripped.
        if (!(header.Characteristics & IMAGE_SCN_MEM_EXECUTE) && !is_text) continue;
        SectionInfo info;
        info.base = g_base + header.VirtualAddress;
        info.size = header.Misc.VirtualSize ? header.Misc.VirtualSize : header.SizeOfRawData;
        if (info.size) sections.push_back(info);
    }

    if (sections.empty() && nt.OptionalHeader.SizeOfCode) {
        // Fall back to the main executable range if section headers are stripped.
        SectionInfo info;
        info.base = g_base + nt.OptionalHeader.BaseOfCode;
        info.size = nt.OptionalHeader.SizeOfCode;
        sections.push_back(info);
    }
    return sections;
}

bool match_pattern(const uint8_t* data, const Pattern& pattern) {
    for (size_t index = 0; index < pattern.bytes.size(); ++index) {
        if (pattern.mask[index] && data[index] != pattern.bytes[index]) return false;
    }
    return true;
}

struct ScanStats {
    uint64_t readable = 0;
    uint64_t total = 0;
};

bool readable_protection(DWORD protect) {
    if (protect & PAGE_GUARD) return false;
    switch (protect & 0xFF) {
        case PAGE_READONLY:
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE_READ:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            return true;
        default:
            return false;
    }
}

// Scans one readable block and keeps the trailing overlap so a match that
// straddles two blocks is still found. Returns the remote address on a hit.
uint64_t scan_block(const uint8_t* data, size_t size, uint64_t address, std::vector<uint8_t>& carry,
                    const Pattern& pattern) {
    if (!size) return 0;

    const size_t carry_size = carry.size();
    std::vector<uint8_t> buffer;
    buffer.reserve(carry_size + size);
    buffer.insert(buffer.end(), carry.begin(), carry.end());
    buffer.insert(buffer.end(), data, data + size);

    if (buffer.size() >= pattern.bytes.size()) {
        const size_t last = buffer.size() - pattern.bytes.size();
        for (size_t index = 0; index <= last; ++index) {
            if (pattern.mask[0] && buffer[index] != pattern.bytes[0]) continue;
            if (match_pattern(buffer.data() + index, pattern)) {
                return address - carry_size + index;
            }
        }
    }

    const size_t keep = std::min(pattern.bytes.size() - 1, buffer.size());
    carry.assign(buffer.end() - static_cast<std::ptrdiff_t>(keep), buffer.end());
    return 0;
}

uint64_t scan_pattern(const Pattern& pattern, ScanStats& stats) {
    if (pattern.bytes.empty()) return 0;

    const size_t chunk_size = 64 * 1024;
    const size_t page_size = 0x1000;

    for (const SectionInfo& section : executable_sections()) {
        stats.total += section.size;
        std::vector<uint8_t> carry;
        carry.reserve(pattern.bytes.size() - 1);

        uint64_t cursor = section.base;
        const uint64_t end = section.base + section.size;
        while (cursor < end) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQueryEx(g_process, reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi))) break;
            const uint64_t region_base = reinterpret_cast<uint64_t>(mbi.BaseAddress);
            const uint64_t region_end = std::min<uint64_t>(region_base + mbi.RegionSize, end);
            if (region_end <= cursor) break;

            if (mbi.State != MEM_COMMIT || !readable_protection(mbi.Protect)) {
                carry.clear();
                cursor = region_end;
                continue;
            }

            for (uint64_t address = cursor; address < region_end;) {
                const size_t span = static_cast<size_t>(std::min<uint64_t>(chunk_size, region_end - address));
                std::vector<uint8_t> buffer(span);
                if (read_mem(address, buffer.data(), span)) {
                    stats.readable += span;
                    if (const uint64_t hit = scan_block(buffer.data(), buffer.size(), address, carry, pattern)) {
                        return hit;
                    }
                } else {
                    // Hyperion can flip a page inside an otherwise readable
                    // region. Fall back to single pages instead of dropping the
                    // whole section.
                    carry.clear();
                    for (uint64_t page = address; page < address + span; page += page_size) {
                        const size_t page_span = static_cast<size_t>(std::min<uint64_t>(page_size, address + span - page));
                        std::vector<uint8_t> page_buffer(page_span);
                        if (read_mem(page, page_buffer.data(), page_span)) {
                            stats.readable += page_span;
                            if (const uint64_t hit = scan_block(page_buffer.data(), page_buffer.size(), page, carry, pattern)) {
                                return hit;
                            }
                        } else {
                            carry.clear();
                        }
                    }
                }
                address += span;
            }
            cursor = region_end;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Thread selection
// ---------------------------------------------------------------------------
struct ThreadInfo {
    DWORD id = 0;
    uint64_t start = 0;
    uint64_t created = 0;
};

std::vector<ThreadInfo> snapshot_threads(DWORD pid) {
    std::vector<ThreadInfo> threads;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return threads;

    using NtQueryInformationThreadFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    auto query = reinterpret_cast<NtQueryInformationThreadFn>(ntdll ? GetProcAddress(ntdll, "NtQueryInformationThread") : nullptr);

    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != pid) continue;
            ThreadInfo info;
            info.id = entry.th32ThreadID;
            HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, info.id);
            if (thread) {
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

std::vector<DWORD> select_thread_candidates(DWORD pid) {
    std::vector<ThreadInfo> threads = snapshot_threads(pid);
    if (threads.empty()) return {};

    std::sort(threads.begin(), threads.end(), [](const ThreadInfo& left, const ThreadInfo& right) {
        return left.created < right.created;
    });

    std::vector<DWORD> candidates;
    const exeki::RemoteModule* ntdll = exeki::find_module(g_modules, "ntdll.dll");
    for (size_t index = 1; index < threads.size(); ++index) {
        const ThreadInfo& info = threads[index];
        if (ntdll && info.start >= ntdll->base && info.start < ntdll->base + ntdll->size) {
            candidates.push_back(info.id);
        }
    }
    for (size_t index = 1; index < threads.size(); ++index) {
        const DWORD id = threads[index].id;
        if (std::find(candidates.begin(), candidates.end(), id) == candidates.end()) candidates.push_back(id);
    }
    if (!threads.empty()) {
        const DWORD oldest = threads.front().id;
        if (std::find(candidates.begin(), candidates.end(), oldest) == candidates.end()) candidates.push_back(oldest);
    }
    return candidates;
}

// ---------------------------------------------------------------------------
// Bytecode encoding
// ---------------------------------------------------------------------------
class RuntimeEncoder final : public Luau::BytecodeEncoder {
public:
    void encode(uint32_t* data, size_t count) override {
        for (size_t index = 0; index < count;) {
            const uint8_t opcode = LUAU_INSN_OP(data[index]);
            const uint8_t slot = static_cast<uint8_t>(opcode * 227);
            data[index] = (data[index] & ~0xFFu) | g_opcode_lookup[slot];
            index += Luau::getOpLength(static_cast<LuauOpcode>(opcode));
        }
    }
};

std::string compile_chunk(const std::string& source) {
    static const char* mutable_globals[] = {
        "Game", "Workspace", "game", "plugin", "script", "shared", "workspace", "_G", "_ENV", nullptr,
    };

    Luau::CompileOptions options;
    options.debugLevel = 2;
    options.optimizationLevel = 1;
    options.mutableGlobals = mutable_globals;
    options.vectorLib = "Vector3";
    options.vectorCtor = "new";
    options.vectorType = "Vector3";

    RuntimeEncoder encoder;
    return Luau::compile(source, options, {}, &encoder);
}

std::string wrap_source(const std::string& source) {
    std::string wrapped;
    wrapped.reserve(source.size() + 4096);
    wrapped +=
        "local __exeki_state = __EXEKI_STATE\n"
        "if type(__exeki_state) ~= 'table' then\n"
        "    __exeki_state = {}\n"
        "    __EXEKI_STATE = __exeki_state\n"
        "end\n"
        "local __exeki_out = {}\n"
        "local __exeki_warn = {}\n"
        "__exeki_state.out = __exeki_out\n"
        "__exeki_state.warnlog = __exeki_warn\n"
        "__exeki_state.out_n = 0\n"
        "__exeki_state.warn_n = 0\n"
        "__exeki_state.error = nil\n"
        "__exeki_state.cancelled = false\n"
        "__exeki_state.status = 'scheduled'\n"
        "local function __exeki_format(...)\n"
        "    local count = select('#', ...)\n"
        "    local parts = table.create(count)\n"
        "    for index = 1, count do\n"
        "        parts[index] = tostring((select(index, ...)))\n"
        "    end\n"
        "    return table.concat(parts, '\\t')\n"
        "end\n"
        "local function __exeki_record(list, cursor_name, ...)\n"
        "    if __exeki_state.cancelled then\n"
        "        error('__exeki_cancelled', 0)\n"
        "    end\n"
        "    local n = __exeki_state[cursor_name] + 1\n"
        "    if n > ";
    wrapped += std::to_string(kMaxWrapperOutputLines);
    wrapped +=
        " then\n"
        "        return\n"
        "    end\n"
        "    __exeki_state[cursor_name] = n\n"
        "    list[n] = __exeki_format(...)\n"
        "end\n"
        "local __exeki_env = setmetatable({}, { __index = _G })\n"
        "__exeki_env.print = function(...)\n"
        "    __exeki_record(__exeki_out, 'out_n', ...)\n"
        "end\n"
        "__exeki_env.warn = function(...)\n"
        "    __exeki_record(__exeki_warn, 'warn_n', ...)\n"
        "end\n"
        "local __exeki_fn = function(...)\n";
    wrapped += source;
    wrapped +=
        "\nend\n"
        "setfenv(__exeki_fn, __exeki_env)\n"
        "__exeki_state.status = 'running'\n"
        "task.defer(function()\n"
        "    local ok, err = pcall(__exeki_fn)\n"
        "    if ok then\n"
        "        __exeki_state.status = 'completed'\n"
        "    else\n"
        "        local message = tostring(err)\n"
        "        if string.find(message, '__exeki_cancelled', 1, true) then\n"
        "            __exeki_state.status = 'stopped'\n"
        "        else\n"
        "            __exeki_state.error = message\n"
        "            __exeki_state.status = 'error'\n"
        "        end\n"
        "    end\n"
        "end)\n";
    return wrapped;
}

// ---------------------------------------------------------------------------
// Remote calls
// ---------------------------------------------------------------------------
enum class ExecOutcome {
    Success,
    NoThread,
    Failed,
};

// ---------------------------------------------------------------------------
// CallGate test backend (external, no DLL injection): patch BoundFuncDesc slot
// to run harmless calls on existing Roblox threads instead of remote threads.
// ---------------------------------------------------------------------------
namespace callgate {

constexpr uint64_t kRaycastBoundFn = 0x80;
constexpr uint64_t kNameRegistryRva = 0x83700D8;
constexpr uint64_t kNameTable = 0x50;
constexpr uint64_t kTableStart = 0x00;
constexpr uint64_t kTableEnd = 0x08;
constexpr uint64_t kTableEmpty = 0x20;
constexpr uint64_t kTableStride = 0x10;
constexpr uint64_t kEntryValue = 0x08;

constexpr uint32_t kStPending = 0x00;
constexpr uint32_t kStDone = 0x04;
constexpr uint32_t kStFn = 0x08;
constexpr uint32_t kStA0 = 0x10;
constexpr uint32_t kStA1 = 0x18;
constexpr uint32_t kStA2 = 0x20;
constexpr uint32_t kStA3 = 0x28;
constexpr uint32_t kStRet = 0x30;
constexpr uint32_t kStCalls = 0x38;
constexpr uint32_t kStTid = 0x40;
constexpr size_t kStubBytes = 0x120;

void emit(std::vector<uint8_t>& c, std::initializer_list<uint8_t> b) { c.insert(c.end(), b); }

void emit_u32(std::vector<uint8_t>& c, uint32_t v) {
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&v);
    c.insert(c.end(), b, b + 4);
}

void emit_u64(std::vector<uint8_t>& c, uint64_t v) {
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&v);
    c.insert(c.end(), b, b + 8);
}

std::vector<uint8_t> build_stub(uint64_t state, uint64_t orig) {
    std::vector<uint8_t> c;
    emit(c, {0x49, 0xBA}); emit_u64(c, state);                 // mov r10, state
    emit(c, {0xF0, 0x49, 0xFF, 0x42, 0x38});                  // lock inc qword [r10+calls]
    emit(c, {0x41, 0x83, 0x3A, 0x00});                        // cmp dword [r10],0
    emit(c, {0x0F, 0x85}); size_t fix_slow = c.size(); emit_u32(c, 0);
    size_t pass = c.size();
    emit(c, {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00}); emit_u64(c, orig); // jmp orig
    size_t slow = c.size();

    emit(c, {0x49, 0x8B, 0x42, 0x40});                        // mov rax,[r10+tid]
    emit(c, {0x48, 0x85, 0xC0});                              // test rax,rax
    emit(c, {0x74, 0x00}); size_t fix_take = c.size() - 1;
    emit(c, {0x65, 0x4C, 0x8B, 0x1C, 0x25}); emit_u32(c, 0x48); // mov r11,gs:[0x48]
    emit(c, {0x4C, 0x39, 0xD8});                              // cmp rax,r11
    emit(c, {0x0F, 0x85}); size_t fix_pass1 = c.size(); emit_u32(c, 0);
    size_t take = c.size();
    emit(c, {0xB8, 0x01, 0x00, 0x00, 0x00});                  // mov eax,1
    emit(c, {0x45, 0x31, 0xDB});                              // xor r11d,r11d
    emit(c, {0xF0, 0x45, 0x0F, 0xB1, 0x1A});                  // lock cmpxchg [r10],r11d
    emit(c, {0x0F, 0x85}); size_t fix_pass2 = c.size(); emit_u32(c, 0);

    emit(c, {0x48, 0x81, 0xEC}); emit_u32(c, 0x88);            // sub rsp,0x88
    emit(c, {0x4C, 0x89, 0x94, 0x24}); emit_u32(c, 0x80);      // save r10
    emit(c, {0x48, 0x89, 0x4C, 0x24, 0x20});
    emit(c, {0x48, 0x89, 0x54, 0x24, 0x28});
    emit(c, {0x4C, 0x89, 0x44, 0x24, 0x30});
    emit(c, {0x4C, 0x89, 0x4C, 0x24, 0x38});
    emit(c, {0x0F, 0x11, 0x44, 0x24, 0x40});
    emit(c, {0x0F, 0x11, 0x4C, 0x24, 0x50});
    emit(c, {0x0F, 0x11, 0x54, 0x24, 0x60});
    emit(c, {0x0F, 0x11, 0x5C, 0x24, 0x70});
    emit(c, {0x49, 0x8B, 0x42, 0x08});                        // fn
    emit(c, {0x49, 0x8B, 0x4A, 0x10});                        // a0
    emit(c, {0x49, 0x8B, 0x52, 0x18});                        // a1
    emit(c, {0x4D, 0x8B, 0x42, 0x20});                        // a2
    emit(c, {0x4D, 0x8B, 0x4A, 0x28});                        // a3
    emit(c, {0xFF, 0xD0});                                    // call rax
    emit(c, {0x4C, 0x8B, 0x94, 0x24}); emit_u32(c, 0x80);
    emit(c, {0x49, 0x89, 0x42, 0x30});                        // ret
    emit(c, {0x41, 0xC7, 0x42, 0x04}); emit_u32(c, 1);         // done=1
    emit(c, {0x0F, 0x10, 0x44, 0x24, 0x40});
    emit(c, {0x0F, 0x10, 0x4C, 0x24, 0x50});
    emit(c, {0x0F, 0x10, 0x54, 0x24, 0x60});
    emit(c, {0x0F, 0x10, 0x5C, 0x24, 0x70});
    emit(c, {0x48, 0x8B, 0x4C, 0x24, 0x20});
    emit(c, {0x48, 0x8B, 0x54, 0x24, 0x28});
    emit(c, {0x4C, 0x8B, 0x44, 0x24, 0x30});
    emit(c, {0x4C, 0x8B, 0x4C, 0x24, 0x38});
    emit(c, {0x48, 0x81, 0xC4}); emit_u32(c, 0x88);            // restore rsp
    emit(c, {0xE9}); size_t fix_pass3 = c.size(); emit_u32(c, 0); // jmp pass

    auto rel = [&](size_t at, size_t target) {
        int32_t v = static_cast<int32_t>(static_cast<intptr_t>(target) - static_cast<intptr_t>(at + 4));
        std::memcpy(c.data() + at, &v, 4);
    };
    rel(fix_slow, slow);
    rel(fix_pass1, pass);
    rel(fix_pass2, pass);
    rel(fix_pass3, pass);
    c[fix_take] = static_cast<uint8_t>(take - (fix_take + 1));
    return c;
}

bool key_equals(uint64_t key, const char* text, size_t len) {
    if (len + 1 > 128) return false;
    char buf[128];
    if (!read_mem(key, buf, len + 1)) return false;
    return buf[len] == '\0' && std::memcmp(buf, text, len) == 0;
}

bool read_table(uint64_t at, uint64_t& start, uint64_t& end, uint64_t& empty) {
    if (!read_at(at + kTableStart, start)) return false;
    if (!read_at(at + kTableEnd, end)) return false;
    if (!read_at(at + kTableEmpty, empty)) return false;
    return start && end > start && (end - start) <= 0x400000;
}

uint64_t reflect_name(uint64_t base, const char* text) {
    if (!text || !text[0]) return 0;
    uint64_t reg = 0;
    if (!read_at(base + kNameRegistryRva, reg) || !reg) return 0;
    uint64_t start = 0, end = 0, empty = 0;
    if (!read_table(reg + kNameTable, start, end, empty)) return 0;
    size_t len = std::strlen(text);
    for (uint64_t e = start; e + kTableStride <= end; e += kTableStride) {
        uint64_t key = 0;
        if (!read_at(e, key) || !key || key == empty) continue;
        if (!key_equals(key, text, len)) continue;
        uint64_t value = 0;
        read_at(e + kEntryValue, value);
        return value;
    }
    return 0;
}

bool is_exec_protect(DWORD p) {
    DWORD b = p & 0xFF;
    return b == PAGE_EXECUTE || b == PAGE_EXECUTE_READ || b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
}

DWORD query_protect(uint64_t a) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQueryEx(g_process, reinterpret_cast<LPCVOID>(a), &mbi, sizeof(mbi))) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    return mbi.Protect;
}

uint64_t find_bound_desc(uint64_t base, uint64_t size, uint64_t name) {
    if (!name) return 0;
    uint64_t end = base + size;
    uint64_t addr = base;
    std::vector<uint8_t> buf;
    while (addr < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(g_process, reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi))) break;
        uint64_t rb = reinterpret_cast<uint64_t>(mbi.BaseAddress);
        uint64_t rs = static_cast<uint64_t>(mbi.RegionSize);
        uint64_t next = rb + rs;
        uint64_t re_ = next < end ? next : end;
        if (re_ <= addr) break;
        bool usable = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS));
        if (usable) {
            uint64_t s = rb > base ? rb : base;
            uint64_t e = re_;
            size_t len = static_cast<size_t>(e - s);
            if (len >= 16) {
                buf.resize(len);
                if (read_mem(s, buf.data(), len)) {
                    for (size_t i = 8; i + 8 <= len; i += 8) {
                        uint64_t v = 0;
                        std::memcpy(&v, buf.data() + i, 8);
                        if (v != name) continue;
                        uint64_t at = s + i;
                        uint64_t desc = at - 8;
                        uint64_t vt = 0, fn = 0;
                        if (!read_at(desc, vt)) continue;
                        if (vt < base || vt >= base + size) continue;
                        if (!read_at(desc + kRaycastBoundFn, fn)) continue;
                        if (fn && is_exec_protect(query_protect(fn))) return desc;
                    }
                }
            }
        }
        addr = re_;
    }
    return 0;
}

uint64_t find_any_bound_desc(uint64_t base, uint64_t size, std::string* name_out = nullptr) {
    uint64_t end = base + size;
    uint64_t addr = base;
    std::vector<uint8_t> buf;
    while (addr < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(g_process, reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi))) break;
        uint64_t rb = reinterpret_cast<uint64_t>(mbi.BaseAddress);
        uint64_t rs = static_cast<uint64_t>(mbi.RegionSize);
        uint64_t next = rb + rs;
        uint64_t re_ = next < end ? next : end;
        if (re_ <= addr) break;
        bool usable = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && !is_exec_protect(mbi.Protect) && mbi.Protect == PAGE_READWRITE;
        if (usable) {
            uint64_t s = rb > base ? rb : base;
            uint64_t e = re_;
            size_t len = static_cast<size_t>(e - s);
            if (len >= 16) {
                buf.resize(len);
                if (read_mem(s, buf.data(), len)) {
                    for (size_t i = 0; i + 8 <= len; i += 8) {
                        uint64_t vt = 0;
                        std::memcpy(&vt, buf.data() + i, 8);
                        if (vt < base || vt >= base + size) continue;
                        uint64_t desc = s + i;
                        uint64_t name_ptr = 0, fn = 0;
                        if (!read_at(desc + 0x08, name_ptr) || !name_ptr) continue;
                        uint8_t name_probe = 0;
                        if (!read_mem(name_ptr, &name_probe, sizeof(name_probe))) continue; // name pointer must be readable
                        if (!read_at(desc + kRaycastBoundFn, fn)) continue;
                        if (!fn || !is_exec_protect(query_protect(fn))) continue;
                        if (name_out) {
                            char ptrbuf[32];
                            std::snprintf(ptrbuf, sizeof(ptrbuf), "ptr=0x%llX", (unsigned long long)name_ptr);
                            *name_out = ptrbuf;
                            char nb[64] = {};
                            if (name_ptr && read_mem(name_ptr, nb, sizeof(nb) - 1)) {
                                if (nb[0]) *name_out += std::string(" raw='") + nb + "'";
                                // Some Roblox name objects wrap an inner char*; probe common offsets.
                                for (uint64_t inner_off : {0x00ull, 0x08ull, 0x10ull, 0x18ull, 0x20ull}) {
                                    uint64_t inner = 0;
                                    if (!read_at(name_ptr + inner_off, inner) || !inner) continue;
                                    char ib[64] = {};
                                    if (!read_mem(inner, ib, sizeof(ib) - 1) || !ib[0]) continue;
                                    char innerbuf[32];
                                    std::snprintf(innerbuf, sizeof(innerbuf), " inner=0x%llX", (unsigned long long)inner);
                                    *name_out += innerbuf;
                                    *name_out += std::string(" inner_off=") + std::to_string(inner_off) + " inner='" + ib + "'";
                                    break;
                                }
                            }
                        }
                        return desc;
                    }
                }
            }
        }
        addr = re_;
    }
    return 0;
}

bool mark_cfg(uint64_t t) {
    HMODULE kb = GetModuleHandleA("kernelbase.dll");
    if (!kb) kb = GetModuleHandleA("kernel32.dll");
    if (!kb) return false;
    FARPROC proc = GetProcAddress(kb, "SetProcessValidCallTargets");
    if (!proc) return false;
    struct CGCInfo { ULONG_PTR Offset; ULONG Flags; } info{};
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    uint64_t page_sz = si.dwPageSize ? si.dwPageSize : 0x1000;
    info.Offset = t & (page_sz - 1);
    info.Flags = CFG_CALL_TARGET_VALID;
    using Fn = BOOL(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, void*);
    uint64_t page = t & ~(page_sz - 1);
    return reinterpret_cast<Fn>(proc)(g_thread_process, reinterpret_cast<PVOID>(page), static_cast<SIZE_T>(page_sz), 1, &info) != FALSE;
}

bool write_slot(uint64_t addr, uint64_t value) { return write_mem(addr, &value, sizeof(value)); }

} // namespace callgate

class RemoteCaller {
public:
    bool initialize(std::string& error) {
        stub_page_ = allocate(0x1000, PAGE_READWRITE, error);
        data_page_ = allocate(0x1000, PAGE_READWRITE, error);
        context_page_ = allocate(0x2000, PAGE_READWRITE, error);
        stack_page_ = allocate(0x10000, PAGE_READWRITE, error);
        if (!stub_page_ || !data_page_ || !context_page_ || !stack_page_) return false;

        const std::vector<uint8_t> generic_hijack = build_generic_stub(true);
        const std::vector<uint8_t> generic_normal = build_generic_stub(false);
        const std::vector<uint8_t> thread_hijack = build_newthread_stub(true);
        const std::vector<uint8_t> thread_normal = build_newthread_stub(false);

        if (!write_mem(stub_page_, generic_hijack.data(), generic_hijack.size()) ||
            !write_mem(stub_page_ + 0x100, generic_normal.data(), generic_normal.size()) ||
            !write_mem(stub_page_ + 0x200, thread_hijack.data(), thread_hijack.size()) ||
            !write_mem(stub_page_ + 0x300, thread_normal.data(), thread_normal.size())) {
            error = "Could not write the remote call stubs.";
            return false;
        }

        DWORD previous = 0;
        if (!VirtualProtectEx(g_process, reinterpret_cast<LPVOID>(stub_page_), 0x1000, PAGE_EXECUTE_READ, &previous)) {
            error = exeki::last_error("VirtualProtectEx(stub)");
            return false;
        }

        stack_top_ = (stack_page_ + 0x10000 - 0x40) & ~static_cast<uint64_t>(0xF);
        stack_top_ -= 8;

        g_thread_candidates = select_thread_candidates(g_pid);
        if (g_thread_candidates.empty()) {
            error = "No Roblox thread was available for an external call.";
            return false;
        }
        return true;
    }

    bool test_remote_thread_callgate(std::string& error) {
        error.clear();
        std::lock_guard<std::mutex> lock(call_mutex_);

        uint64_t fn = 0;
        std::string resolve_error;
        fn = exeki::remote_proc_address(g_process, g_modules, "kernel32.dll", "GetCurrentProcessId", resolve_error);
        if (!fn) fn = exeki::remote_proc_address(g_process, g_modules, "kernelbase.dll", "GetCurrentProcessId", resolve_error);
        if (!fn) { error = "could not resolve GetCurrentProcessId: " + resolve_error; return false; }

        uint64_t slot = 0;
        uint64_t orig = 0;
        static const char* candidates[] = {
            "IsA", "FindFirstChild", "GetChildren", "WaitForChild",
            "FindFirstChildOfClass", "GetDescendants", "GetAttribute", "Clone",
        };
        std::string picked;
        std::string scan_debug;
        auto hexstr = [](uint64_t v) { char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)v); return std::string(b); };
        uint64_t name_registry = 0;
        read_at(g_base + callgate::kNameRegistryRva, name_registry);
        scan_debug += " NameRegistry=0x" + hexstr(name_registry);
        for (const char* method : candidates) {
            uint64_t name = callgate::reflect_name(g_base, method);
            uint64_t desc = name ? callgate::find_bound_desc(g_base, g_module_size, name) : 0;
            uint64_t fn0 = 0;
            if (desc) read_at(desc + callgate::kRaycastBoundFn, fn0);
            scan_debug += std::string(" ") + method + "(N=0x" + hexstr(name) + ",D=0x" + hexstr(desc) + ",F=0x" + hexstr(fn0) + ")";
            if (!desc || !fn0) continue;
            uint64_t s = desc + callgate::kRaycastBoundFn;
            slot = s;
            orig = fn0;
            picked = method;
            break;
        }
        if (!slot || !orig) {
            std::string any_name;
            uint64_t any_desc = callgate::find_any_bound_desc(g_base, g_module_size, &any_name);
            uint64_t any_fn = 0;
            if (any_desc) read_at(any_desc + callgate::kRaycastBoundFn, any_fn);
            scan_debug += " Any(D=0x" + hexstr(any_desc) + ",F=0x" + hexstr(any_fn) + ",Name='" + any_name + "')";
            if (any_desc && any_fn) {
                slot = any_desc + callgate::kRaycastBoundFn;
                orig = any_fn;
                picked = any_name.empty() ? "any" : any_name;
            } else {
                error = "could not find hot BoundFuncDesc slot;" + scan_debug;
                return false;
            }
        }

        std::string alloc_error;
        const uint64_t state = exeki::remote_alloc(g_process, 0x1000, PAGE_READWRITE, alloc_error);
        if (!state) { error = "state alloc failed: " + alloc_error; return false; }
        const uint64_t stub = exeki::remote_alloc(g_process, callgate::kStubBytes, PAGE_EXECUTE_READWRITE, alloc_error);
        if (!stub) { error = "stub alloc failed: " + alloc_error; exeki::remote_free(g_process, state, alloc_error); return false; }

        bool patched = false;
        auto cleanup = [&]() {
            if (patched && slot && orig) callgate::write_slot(slot, orig);
            std::string free_error;
            exeki::remote_free(g_process, stub, free_error);
            exeki::remote_free(g_process, state, free_error);
        };

        std::vector<uint8_t> zero(0x1000, 0);
        if (!write_mem(state, zero.data(), zero.size())) { error = "state write failed"; cleanup(); return false; }
        const auto code = callgate::build_stub(state, orig);
        if (code.size() > callgate::kStubBytes || !write_mem(stub, code.data(), code.size())) {
            error = "stub write failed";
            cleanup();
            return false;
        }
        callgate::mark_cfg(stub);

        if (!callgate::write_slot(slot, stub)) {
            bool write_same = callgate::write_slot(slot, orig); // write current value back; safe no-op
            // Try temporarily unprotecting the .data slot.
            DWORD old = 0;
            DWORD vp_error = 0;
            bool vp_ok = false;
            uint64_t page = slot & ~static_cast<uint64_t>(0xFFF);
            DWORD before_protect = callgate::query_protect(slot);
            ::SetLastError(0);
            vp_ok = VirtualProtectEx(g_process, reinterpret_cast<LPVOID>(page), 0x1000, PAGE_READWRITE, &old) != FALSE;
            vp_error = ::GetLastError();
            if (vp_ok) {
                patched = callgate::write_slot(slot, stub);
                VirtualProtectEx(g_process, reinterpret_cast<LPVOID>(page), 0x1000, old, &old);
            }
            uint64_t readback = 0;
            read_at(slot, readback);
            if (!patched) {
                error = "slot patch failed;" + scan_debug +
                        " slot=0x" + hexstr(slot) +
                        " orig=0x" + hexstr(orig) +
                        " stub=0x" + hexstr(stub) +
                        " before_protect=0x" + hexstr(before_protect) +
                        " old_protect=0x" + hexstr(old) +
                        " write_same=" + (write_same ? "1" : "0") +
                        " vp_ok=" + (vp_ok ? "1" : "0") +
                        " vp_error=" + std::to_string(vp_error) +
                        " readback=0x" + hexstr(readback);
                cleanup(); return false;
            }
        } else {
            patched = true;
        }

        uint64_t calls_before = 0;
        read_at(state + callgate::kStCalls, calls_before);
        const uint32_t one32 = 1;
        const uint32_t zero32 = 0;
        const uint64_t zero64 = 0;
        write_mem(state + callgate::kStDone, &zero32, sizeof(zero32));
        write_mem(state + callgate::kStRet, &zero64, sizeof(zero64));
        write_mem(state + callgate::kStFn, &fn, sizeof(fn));
        write_mem(state + callgate::kStA0, &zero64, sizeof(zero64));
        write_mem(state + callgate::kStA1, &zero64, sizeof(zero64));
        write_mem(state + callgate::kStA2, &zero64, sizeof(zero64));
        write_mem(state + callgate::kStA3, &zero64, sizeof(zero64));
        write_mem(state + callgate::kStPending, &zero32, sizeof(zero32)); // clear then write pending last
        write_mem(state + callgate::kStPending, &one32, sizeof(one32));

        bool completed = false;
        uint64_t result = 0;
        const ULONGLONG deadline = GetTickCount64() + (kCallTimeoutMs * 4);
        while (GetTickCount64() < deadline) {
            uint32_t done = 0;
            if (read_mem(state + callgate::kStDone, &done, sizeof(done)) && done == 1) {
                read_at(state + callgate::kStRet, result);
                completed = true;
                break;
            }
            if (g_shutdown.load()) break;
            Sleep(1);
        }

        uint64_t calls_after = 0;
        read_at(state + callgate::kStCalls, calls_after);
        write_mem(state + callgate::kStPending, &zero32, sizeof(zero32));
        cleanup();

        if (!completed) {
            error = "CallGate timeout; method=" + picked +
                    " calls_before=" + std::to_string(calls_before) +
                    " calls_after=" + std::to_string(calls_after) +
                    " slot=0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)slot); return std::string(b);}() +
                    " orig=0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)orig); return std::string(b);}() +
                    " stub=0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)stub); return std::string(b);}();
            return false;
        }
        if ((result & 0xFFFFFFFFull) != static_cast<uint64_t>(g_pid)) {
            error = "GetCurrentProcessId returned " + std::to_string(result) + ", expected " + std::to_string(g_pid);
            return false;
        }
        return true;
    }

    bool test_remote_thread(std::string& error) {
        error.clear();
        std::string alloc_error;
        const uint64_t temp = exeki::remote_alloc(g_process, 0x100, PAGE_READWRITE, alloc_error);
        if (!temp) { error = "noop stub alloc failed: " + alloc_error; return false; }

        // mov qword ptr [rcx+0x50],1 ; xor eax,eax ; ret
        const uint8_t stub[] = {
            0x48, 0xC7, 0x41, 0x50, 0x01, 0x00, 0x00, 0x00,
            0x33, 0xC0, 0xC3,
        };
        bool ok = write_mem(temp, stub, sizeof(stub));
        if (ok) {
            DWORD old_protect = 0;
            ok = VirtualProtectEx(g_process, reinterpret_cast<LPVOID>(temp), 0x100, PAGE_EXECUTE_READ, &old_protect) != FALSE;
            if (!ok) error = exeki::last_error("VirtualProtectEx(remote noop stub)");
        } else {
            error = "noop stub write failed";
        }
        if (!ok) { exeki::remote_free(g_process, temp, alloc_error); return false; }

        CallData input{};
        uint64_t result = 0;
        const ExecOutcome outcome = execute(temp, 0x00, 0x00, input, result, error, kCallTimeoutMs);
        exeki::remote_free(g_process, temp, alloc_error);
        return outcome == ExecOutcome::Success;
    }

    bool call(uint64_t fn, const std::vector<uint64_t>& args, uint64_t& result, std::string& error,
              DWORD timeout_ms = kCallTimeoutMs) {
        CallData data{};
        data.fn = fn;
        data.context = context_page_;
        data.nt_continue = g_nt_continue;
        for (size_t index = 0; index < args.size() && index < 8; ++index) data.args[index] = args[index];

        ExecOutcome outcome = execute(stub_page_, 0x00, 0x100, data, result, error, timeout_ms);
        if (outcome == ExecOutcome::NoThread) {
            outcome = execute(stub_page_, 0x100, 0x100, data, result, error, timeout_ms);
        }
        return outcome == ExecOutcome::Success;
    }

    bool create_thread(uint64_t& thread, uint64_t& anchor, std::string& error) {
        // We cannot verify/find luaE_newthread on this 0.749 build. Reuse the validated
        // root lua_State for a diagnostic load+resume instead of calling an unknown target.
        if (!g_root) { error = "No root Lua thread."; return false; }
        thread = g_root;
        anchor = 0; // nothing pushed; pop_anchor(anchor,...) no-ops
        error.clear();
        return true;
    }

    uint64_t data_page() const { return data_page_; }

private:
    uint64_t allocate(size_t size, DWORD protection, std::string& error) {
        const uint64_t address = exeki::remote_alloc(g_process, size, protection, error);
        if (address) allocations_.push_back(address);
        return address;
    }

    static void append_u64(std::vector<uint8_t>& code, uint64_t value) {
        for (int index = 0; index < 8; ++index) {
            code.push_back(static_cast<uint8_t>((value >> (index * 8)) & 0xFF));
        }
    }

    static std::vector<uint8_t> build_generic_stub(bool hijack) {
        std::vector<uint8_t> code;
        code.reserve(0x90);
        // sub rsp, 0x68
        code.insert(code.end(), {0x48, 0x83, 0xEC, 0x68});
        // mov [rsp+0x40], rcx
        code.insert(code.end(), {0x48, 0x89, 0x4C, 0x24, 0x40});
        // mov r10, rcx
        code.insert(code.end(), {0x49, 0x89, 0xCA});
        // mov rax, [r10]
        code.insert(code.end(), {0x49, 0x8B, 0x02});
        // mov rcx, [r10+0x10]
        code.insert(code.end(), {0x49, 0x8B, 0x4A, 0x10});
        // mov rdx, [r10+0x18]
        code.insert(code.end(), {0x49, 0x8B, 0x52, 0x18});
        // mov r8, [r10+0x20]
        code.insert(code.end(), {0x4D, 0x8B, 0x42, 0x20});
        // mov r9, [r10+0x28]
        code.insert(code.end(), {0x4D, 0x8B, 0x4A, 0x28});
        // stack arguments 4..7
        const uint64_t arg_offsets[] = {0x30, 0x38, 0x40, 0x48};
        const uint64_t stack_offsets[] = {0x20, 0x28, 0x30, 0x38};
        for (int index = 0; index < 4; ++index) {
            // mov r11, [r10+arg]
            code.insert(code.end(), {0x4D, 0x8B, 0x5A, static_cast<uint8_t>(arg_offsets[index])});
            // mov [rsp+stack], r11
            code.insert(code.end(), {0x4C, 0x89, 0x5C, 0x24, static_cast<uint8_t>(stack_offsets[index])});
        }
        // call rax
        code.insert(code.end(), {0xFF, 0xD0});
        // mov r10, [rsp+0x40]
        code.insert(code.end(), {0x4C, 0x8B, 0x54, 0x24, 0x40});
        // mov [r10+8], rax
        code.insert(code.end(), {0x49, 0x89, 0x42, 0x08});
        // mov qword ptr [r10+0x50], 1
        code.insert(code.end(), {0x49, 0xC7, 0x42, 0x50, 0x01, 0x00, 0x00, 0x00});
        if (hijack) {
            // xor edx, edx
            code.insert(code.end(), {0x31, 0xD2});
            // mov rcx, [r10+0x58]
            code.insert(code.end(), {0x49, 0x8B, 0x4A, 0x58});
            // mov rax, [r10+0x60]
            code.insert(code.end(), {0x49, 0x8B, 0x42, 0x60});
            // call rax
            code.insert(code.end(), {0xFF, 0xD0});
        } else {
            // xor eax, eax
            code.insert(code.end(), {0x33, 0xC0});
        }
        // add rsp, 0x68 ; ret
        code.insert(code.end(), {0x48, 0x83, 0xC4, 0x68, 0xC3});
        return code;
    }

    static std::vector<uint8_t> build_newthread_stub(bool hijack) {
        std::vector<uint8_t> code;
        code.reserve(0xA0);
        // sub rsp, 0x68
        code.insert(code.end(), {0x48, 0x83, 0xEC, 0x68});
        // mov [rsp+0x40], rcx
        code.insert(code.end(), {0x48, 0x89, 0x4C, 0x24, 0x40});
        // mov rax, [rcx] ; mov rcx, [rcx+0x10] ; call rax  (lua_newthread(root))
        code.insert(code.end(), {0x48, 0x8B, 0x01, 0x48, 0x8B, 0x49, 0x10, 0xFF, 0xD0});
        // mov rsi, [rsp+0x40]
        code.insert(code.end(), {0x48, 0x8B, 0x74, 0x24, 0x40});
        // mov rcx, [rsi+0x10]          ; root thread
        code.insert(code.end(), {0x48, 0x8B, 0x4E, 0x10});
        // mov rdx, [rcx+0x60]          ; root->top (live 0.749 offset)
        code.insert(code.end(), {0x48, 0x8B, 0x51, 0x60});
        // mov [rsi+0x68], rdx          ; save anchor
        code.insert(code.end(), {0x48, 0x89, 0x56, 0x68});
        // mov [rdx], rax               ; push new thread TValue.value
        code.insert(code.end(), {0x48, 0x89, 0x02});
        // mov dword ptr [rdx+8], 0     ; TValue.extra
        code.insert(code.end(), {0xC7, 0x42, 0x08, 0x00, 0x00, 0x00, 0x00});
        // mov byte ptr [rdx+0xC], LUA_TTHREAD
        code.insert(code.end(), {0xC6, 0x42, 0x0C, static_cast<uint8_t>(LUA_TTHREAD)});
        // add rdx, 0x10
        code.insert(code.end(), {0x48, 0x83, 0xC2, 0x10});
        // mov [rcx+0x60], rdx          ; root->top = top + 1
        code.insert(code.end(), {0x48, 0x89, 0x51, 0x60});
        // mov [rsi+8], rax
        code.insert(code.end(), {0x48, 0x89, 0x46, 0x08});
        // mov qword ptr [rsi+0x50], 1
        code.insert(code.end(), {0x48, 0xC7, 0x46, 0x50, 0x01, 0x00, 0x00, 0x00});
        if (hijack) {
            // xor edx, edx ; mov rcx, [rsi+0x58] ; mov rax, [rsi+0x60] ; call rax
            code.insert(code.end(), {0x31, 0xD2, 0x48, 0x8B, 0x4E, 0x58, 0x48, 0x8B, 0x46, 0x60, 0xFF, 0xD0});
        } else {
            // xor eax, eax
            code.insert(code.end(), {0x33, 0xC0});
        }
        // add rsp, 0x68 ; ret
        code.insert(code.end(), {0x48, 0x83, 0xC4, 0x68, 0xC3});
        return code;
    }

    ExecOutcome execute(uint64_t stub, uint8_t hijack_stub_offset, uint8_t normal_stub_offset, const CallData& input,
                        uint64_t& result, std::string& error, DWORD timeout_ms) {
        std::lock_guard<std::mutex> lock(call_mutex_);

        CallData data = input;
        data.result = 0;
        data.done = 0;
        data.context = context_page_;
        data.nt_continue = g_nt_continue;

        if (!write_mem(data_page_, &data, sizeof(data))) {
            error = "Could not write the remote call descriptor.";
            return ExecOutcome::Failed;
        }

        // Diagnostic mode: prefer a dedicated remote thread over hijacking arbitrary busy Roblox threads.
        constexpr bool kPreferCreateRemoteThread = true;

        // Try a suspended-thread hijack first when enabled.
        size_t attempts = 0;
        for (const DWORD thread_id : g_thread_candidates) {
            if (kPreferCreateRemoteThread) break;
            if (attempts >= 8) break;
            ++attempts;
            if (g_shutdown.load()) break;

            HANDLE thread = OpenThread(
                THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_QUERY_INFORMATION,
                FALSE, thread_id);
            if (!thread) continue;

            if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
                CloseHandle(thread);
                continue;
            }

            CONTEXT saved{};
            saved.ContextFlags = CONTEXT_FULL;
            if (!GetThreadContext(thread, &saved)) {
                ResumeThread(thread);
                CloseHandle(thread);
                continue;
            }

            if (!write_mem(context_page_, &saved, sizeof(saved))) {
                ResumeThread(thread);
                CloseHandle(thread);
                continue;
            }

            CONTEXT redirected = saved;
            redirected.Rip = stub + hijack_stub_offset;
            redirected.Rsp = stack_top_;
            if (!SetThreadContext(thread, &redirected)) {
                ResumeThread(thread);
                CloseHandle(thread);
                continue;
            }

            ResumeThread(thread);

            uint64_t done = 0;
            bool completed = false;
            const DWORD hijack_timeout_ms = (timeout_ms < 3000) ? timeout_ms : 3000;
            const ULONGLONG deadline = GetTickCount64() + hijack_timeout_ms;
            while (GetTickCount64() < deadline) {
                if (read_mem(data_page_ + offsetof(CallData, done), &done, sizeof(done)) && done) {
                    completed = true;
                    break;
                }
                DWORD exit_code = 0;
                if (GetExitCodeProcess(g_process, &exit_code) && exit_code != STILL_ACTIVE) {
                    error = "Roblox exited during an external call.";
                    CloseHandle(thread);
                    return ExecOutcome::Failed;
                }
                Sleep(1);
            }

            if (completed) {
                read_mem(data_page_ + offsetof(CallData, result), &result, sizeof(result));
                CloseHandle(thread);
                return ExecOutcome::Success;
            }

            // The stub did not finish. Restore the suspended thread and try the next path.
            SuspendThread(thread);
            SetThreadContext(thread, &saved);
            ResumeThread(thread);
            CloseHandle(thread);
            // Don't return yet: try other hijack candidates, then CreateRemoteThread.
            error = "The Roblox thread did not finish the external call before the timeout.";
            continue;
        }

        // Fall back to CreateRemoteThread when a hijack could not be installed or timed out.
        if (!g_thread_process) {
            if (error.empty()) {
                error = "No Roblox thread could be hijacked and CreateRemoteThread access is unavailable.";
            }
            return ExecOutcome::NoThread;
        }

        DWORD remote_thread_id = 0;
        const uint64_t stub_address = stub + normal_stub_offset;
        HANDLE thread = CreateRemoteThread(
            g_thread_process, nullptr, 0,
            reinterpret_cast<LPTHREAD_START_ROUTINE>(stub_address),
            reinterpret_cast<LPVOID>(data_page_), 0, &remote_thread_id);
        if (!thread) {
            error = exeki::last_error("CreateRemoteThread");
            return ExecOutcome::NoThread;
        }

        const DWORD wait = WaitForSingleObject(thread, timeout_ms);
        if (wait != WAIT_OBJECT_0) {
            error = "The remote thread did not finish before the timeout. wait=" + std::to_string(wait) +
                    " thread_id=" + std::to_string(remote_thread_id) +
                    " stub=0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)stub_address); return std::string(b);}();
            CloseHandle(thread);
            return ExecOutcome::Failed;
        }
        DWORD remote_exit_code = 0;
        GetExitCodeThread(thread, &remote_exit_code);
        CloseHandle(thread);

        uint64_t done = 0;
        uint64_t remote_result = 0;
        read_mem(data_page_ + offsetof(CallData, result), &remote_result, sizeof(remote_result));
        if (!read_mem(data_page_ + offsetof(CallData, done), &done, sizeof(done)) || !done) {
            CallData observed{};
            read_mem(data_page_, &observed, sizeof(observed));
            error = "The remote thread returned without completing the call." +
                    std::string(" wait=") + std::to_string(wait) +
                    " done=" + std::to_string(done) +
                    " result=0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)remote_result); return std::string(b);}() +
                    " thread_exit=" + std::to_string(remote_exit_code) +
                    " thread_id=" + std::to_string(remote_thread_id) +
                    " stub=0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)stub_address); return std::string(b);}() +
                    " fn=0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)observed.fn); return std::string(b);}() +
                    " data_page=0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)data_page_); return std::string(b);}();
            return ExecOutcome::Failed;
        }
        result = remote_result;
        return ExecOutcome::Success;
    }

    uint64_t stub_page_ = 0;
    uint64_t data_page_ = 0;
    uint64_t context_page_ = 0;
    uint64_t stack_page_ = 0;
    uint64_t stack_top_ = 0;
    std::vector<uint64_t> allocations_;
    std::mutex call_mutex_;
};

RemoteCaller g_caller;

// ---------------------------------------------------------------------------
// Session operations
// ---------------------------------------------------------------------------


bool read_stack_string(uint64_t thread, std::string& out) {
    uint64_t top = 0;
    uint64_t stack = 0;
    if (!read_at(thread + kStateTop, top) || !read_at(thread + kStateStack, stack)) return false;
    if (!top || top <= stack) return false;

    RemoteTValue value{};
    if (!read_mem(top - sizeof(RemoteTValue), &value, sizeof(value))) return false;
    if (value.tt == LUA_TSTRING) return read_string(value.value, out);
    if (value.tt == LUA_TNUMBER) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.14g", as_number(value));
        out = buffer;
        return true;
    }
    if (value.tt == LUA_TBOOLEAN) {
        out = value.value ? "true" : "false";
        return true;
    }
    out = "(non-string Lua value)";
    return true;
}

static bool looks_like_table(uint64_t table) {
    if (!table) return false;
    uint8_t lsizenode = 0;
    int32_t sizearray = 0;
    uint64_t node = 0;
    uint64_t array = 0;
    if (!table_header(table, lsizenode, sizearray, node, array)) return false;
    // Global table is usually a real table; accept readable header.
    return (node != 0 || array != 0 || sizearray == 0);
}

static bool probe_state_gt(uint64_t state, uint64_t& gt_out) {
    gt_out = 0;
    uint64_t v = 0;
    if (!read_at(state + kStateGt, v) || !v) return false;
    gt_out = v;
    return true;
}

static bool looks_like_lua_state(uint64_t L) {
    if (!L) return false;
    uint8_t status = 1;
    uint8_t isactive = 0;
    uint64_t ci = 0;
    uint64_t stack_last = 0;
    uint64_t global = 0;
    uint64_t stack = 0;
    uint64_t base = 0;
    uint64_t top = 0;
    uint64_t base_ci = 0;
    uint64_t gt = 0;
    uint32_t nCcalls_pair = 0;

    if (!read_at(L + kStateStatus, status)) return false;
    if (status != LUA_OK && status != LUA_YIELD) return false;
    read_at(L + kStateIsActive, isactive); // readable check; not required
    if (!read_at(L + kStateNccalls, nCcalls_pair)) return false;
    if (!read_at(L + kStateCi, ci) || !ci) return false;
    if (!read_at(L + kStateStackLast, stack_last) || !stack_last) return false;
    if (!read_at(L + kStateGlobal, global) || !global) return false;
    if (!read_at(L + kStateStack, stack) || !stack) return false;
    if (!read_at(L + kStateBase, base) || !base) return false;
    if (!read_at(L + kStateTop, top) || !top) return false;
    if (!read_at(L + kStateBaseCi, base_ci) || !base_ci) return false;
    if (!read_at(L + kStateGt, gt) || !gt) return false;

    if (stack > base || base > top || top > stack_last) return false;
    if (stack_last <= stack || top < base) return false;

    uint64_t mainthread = 0;
    if (!read_at(global + kGlobalMainThread, mainthread) || !mainthread) return false;
    if (mainthread != L) {
        uint8_t probe = 0;
        if (!read_at(mainthread, probe)) return false;
    }

    uint8_t gt_probe = 0;
    if (!read_at(gt, gt_probe)) return false;
    return true;
}

static bool probe_script_context_for_lua_state(uint64_t script_context, uint64_t& root) {
    root = 0;
    if (!script_context) return false;

    auto check_slot = [&](uint64_t slot) -> bool {
        uint64_t v = 0;
        if (!read_at(slot, v) || !v) return false;
        if (looks_like_lua_state(v)) { root = v; return true; }
        return false;
    };

    // Scan direct pointers stored in ScriptContext.
    for (uint64_t off = 0; off + sizeof(uint64_t) <= 0x800; off += 8) {
        if (check_slot(script_context + off)) return true;
    }

    // Scan one pointer level deep (for wrapped Lua state holders).
    for (uint64_t off = 0; off + sizeof(uint64_t) <= 0x800; off += 8) {
        uint64_t p = 0;
        if (!read_at(script_context + off, p) || !p || p == script_context) continue;
        uint8_t probe = 0;
        if (!read_at(p, probe)) continue;
        for (uint64_t inner = 0; inner + sizeof(uint64_t) <= 0x200; inner += 8) {
            if (check_slot(p + inner)) return true;
        }
    }
    return false;
}

static bool read_state_userdata_ptr_slot(uint64_t state, uint64_t& slot_out) {
    // Confirmed exact-version layout: lua_State::userdata at +0x10 (RobloxExtraSpace*).
    uint64_t v = 0;
    if (!read_at(state + kStateUserdata, v)) return false;
    slot_out = state + kStateUserdata;
    return true;
}

bool configure_thread_extra_space(uint64_t thread, std::string& error) {
    uint64_t userdata_slot = 0;
    if (!read_state_userdata_ptr_slot(thread, userdata_slot)) {
        error = "Could not locate the new Lua thread userdata slot.";
        return false;
    }
    uint64_t userdata = 0;
    if (!read_at(userdata_slot, userdata)) {
        error = "Could not read the new Lua thread userdata.";
        return false;
    }

    uint64_t root_userdata_slot = 0;
    uint64_t root_userdata = 0;
    if (read_state_userdata_ptr_slot(g_root, root_userdata_slot)) {
        read_at(root_userdata_slot, root_userdata);
    }
    if (!root_userdata) {
        // best-effort: root may still be valid even if we can't identify userdata
        root_userdata = 0;
    }

    if (!userdata) {
        // Best-effort: try the known userthread callback if the global cb layout matches.
        uint64_t callback = 0;
        uint64_t global = 0;
        if (read_at(g_root + kStateGlobal, global) && global) {
            read_at(global + kGlobalCb + kCallbackUserthread, callback);
        }
        if (callback) {
            uint64_t ignored = 0;
            std::string call_error;
            g_caller.call(callback, {g_root, thread}, ignored, call_error);
            read_at(userdata_slot, userdata);
        }

        if (!userdata) {
            if (!root_userdata) {
                error = "The Roblox root thread has no extra-space block to inherit.";
                return false;
            }

            uint64_t shared = 0;
            uint64_t capabilities = 0;
            uint64_t identity = 0;
            if (!read_at(root_userdata + kExtraShared, shared) ||
                !read_at(root_userdata + kExtraCapabilities, capabilities) ||
                !read_at(root_userdata + kExtraIdentity, identity)) {
                error = "Could not read the root extra-space block.";
                return false;
            }

            std::string alloc_error;
            const uint64_t block = exeki::remote_alloc(g_process, kExtraSize, PAGE_READWRITE, alloc_error);
            if (!block) {
                error = "Could not allocate a Roblox extra-space block: " + alloc_error;
                return false;
            }
            std::vector<uint8_t> zero(kExtraSize, 0);
            if (!write_mem(block, zero.data(), zero.size())) {
                error = "Could not initialise the Roblox extra-space block.";
                return false;
            }
            if (!write_mem(block + kExtraShared, &shared, sizeof(shared)) ||
                !write_mem(block + kExtraCapabilities, &capabilities, sizeof(capabilities)) ||
                !write_mem(block + kExtraIdentity, &identity, sizeof(identity)) ||
                !write_mem(userdata_slot, &block, sizeof(block))) {
                error = "Could not install the Roblox extra-space block.";
                return false;
            }
            userdata = block;
        }
    }

    const uint64_t identity = 8;
    const uint64_t capabilities = g_max_caps_cell;
    const bool identity_ok = write_mem(userdata + kExtraIdentity, &identity, sizeof(identity));
    const bool capabilities_ok = write_mem(userdata + kExtraCapabilities, &capabilities, sizeof(capabilities));
    if (!identity_ok || !capabilities_ok) {
        error = "Could not set thread identity/capabilities; userdata=0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)userdata); return std::string(b);}() +
                " identity_ok=" + (identity_ok ? "1" : "0") +
                " capabilities_ok=" + (capabilities_ok ? "1" : "0");
        return false;
    }
    return true;
}

void set_proto_capabilities(uint64_t proto, int depth, std::vector<uint64_t>& visited) {
    if (!proto || depth > 64) return;
    if (std::find(visited.begin(), visited.end(), proto) != visited.end()) return;
    if (visited.size() > 20000) return;
    visited.push_back(proto);

    // VMValue3: stored = desired ^ (uintptr_t)this.
    const uint64_t encoded = g_max_caps_cell ^ (proto + kProtoUserdata);
    write_mem(proto + kProtoUserdata, &encoded, sizeof(encoded));

    uint64_t children = 0;
    int32_t count = 0;
    if (!read_at(proto + kProtoChildren, children) || !read_at(proto + kProtoChildCount, count)) return;
    if (!children || count <= 0 || count > 100000) return;
    for (int32_t index = 0; index < count; ++index) {
        uint64_t child = 0;
        if (!read_at(children + static_cast<uint64_t>(index) * sizeof(uint64_t), child)) return;
        set_proto_capabilities(child, depth + 1, visited);
    }
}

bool apply_proto_capabilities(uint64_t thread, std::string& error) {
    uint64_t top = 0;
    if (!read_at(thread + kStateTop, top) || !top) {
        error = "The new Lua thread has an empty stack after luau_load.";
        return false;
    }
    RemoteTValue closure_value{};
    if (!read_mem(top - sizeof(RemoteTValue), &closure_value, sizeof(closure_value)) ||
        closure_value.tt != LUA_TFUNCTION) {
        error = "Luau did not leave a closure on the new thread.";
        return false;
    }
    uint64_t proto = 0;
    if (!read_at(closure_value.value + kClosureProto, proto) || !proto) {
        error = "The loaded closure has no prototype.";
        return false;
    }
    std::vector<uint64_t> visited;
    set_proto_capabilities(proto, 0, visited);
    return true;
}

bool pop_anchor(uint64_t anchor, uint64_t expected_next) {
    if (!anchor) return false;
    uint64_t top = 0;
    if (!read_at(g_root + kStateTop, top)) return false;
    if (top != expected_next) return false;
    return write_mem(g_root + kStateTop, &anchor, sizeof(anchor));
}

// ---------------------------------------------------------------------------
// State polling
// ---------------------------------------------------------------------------
struct RunView {
    bool valid = false;
    std::string status;
    std::string error;
    bool cancelled = false;
    uint64_t out_cursor = 0;
    uint64_t warn_cursor = 0;
    uint64_t out_table = 0;
    uint64_t warn_table = 0;
};

bool read_run_view(uint64_t state, RunView& view) {
    view = RunView{};
    if (!state) return false;

    FieldValue field;
    if (!find_table_field(state, "status", field)) return false;
    view.valid = true;
    if (field.found) {
        if (field.value.tt == LUA_TSTRING) read_string(field.value.value, view.status);
        else if (field.value.tt == LUA_TBOOLEAN) view.status = field.value.value ? "true" : "false";
    }

    if (find_table_field(state, "error", field) && field.found) {
        if (field.value.tt == LUA_TSTRING) read_string(field.value.value, view.error);
    }
    if (find_table_field(state, "cancelled", field) && field.found && field.value.tt == LUA_TBOOLEAN) {
        view.cancelled = field.value.value != 0;
    }
    if (find_table_field(state, "out_n", field) && field.found) view.out_cursor = static_cast<uint64_t>(as_number(field.value));
    if (find_table_field(state, "warn_n", field) && field.found) view.warn_cursor = static_cast<uint64_t>(as_number(field.value));
    if (find_table_field(state, "out", field) && field.found && field.value.tt == LUA_TTABLE) view.out_table = field.value.value;
    if (find_table_field(state, "warnlog", field) && field.found && field.value.tt == LUA_TTABLE) view.warn_table = field.value.value;
    return true;
}

bool write_cancel_flag(uint64_t state) {
    FieldValue field;
    if (!find_table_field(state, "cancelled", field) || !field.found) return false;
    RemoteTValue value{};
    value.value = 1;
    value.tt = LUA_TBOOLEAN;
    return write_mem(field.node_address, &value, sizeof(value));
}

bool read_array_strings(uint64_t table, uint64_t first, uint64_t last, std::vector<std::string>& out) {
    out.clear();
    if (!table || last < first) return true;

    uint8_t lsizenode = 0;
    int32_t sizearray = 0;
    uint64_t node = 0;
    uint64_t array = 0;
    if (!table_header(table, lsizenode, sizearray, node, array)) return false;
    if (sizearray <= 0 || !array) return true;
    if (first < 1) first = 1;
    if (first > static_cast<uint64_t>(sizearray)) return true;
    if (last > static_cast<uint64_t>(sizearray)) last = static_cast<uint64_t>(sizearray);

    uint64_t count = last - first + 1;
    if (count > kMaxArrayRead) count = kMaxArrayRead;
    if (!count) return true;

    std::vector<RemoteTValue> values(static_cast<size_t>(count));
    if (!read_mem(array + (first - 1) * sizeof(RemoteTValue), values.data(), values.size() * sizeof(RemoteTValue))) {
        return false;
    }

    for (const RemoteTValue& value : values) {
        if (value.tt != LUA_TSTRING) {
            out.emplace_back();
            continue;
        }
        std::string text;
        if (!read_string(value.value, text, 256 * 1024)) text = "(unreadable string)";
        out.push_back(std::move(text));
    }
    return true;
}

// ---------------------------------------------------------------------------
// Run execution
// ---------------------------------------------------------------------------
struct OutputState {
    uint64_t last_out = 0;
    uint64_t last_warn = 0;
    size_t bytes = 0;
    size_t events = 0;
    bool limit_reported = false;
    bool wrapper_limit_reported = false;
};

void emit_capped(const RunJob& job, OutputState& output, const char* kind, const std::string& text) {
    if (output.events >= kMaxEvents || output.bytes >= kMaxOutput) {
        if (!output.limit_reported) {
            output.limit_reported = true;
            emit_run_event(job.id, "warning", "Output limit reached; further output is discarded.");
        }
        return;
    }
    ++output.events;
    output.bytes += text.size();
    emit_run_event(job.id, kind, text);
}

void drain_output(const RunJob& job, uint64_t state, RunView& view, OutputState& output) {
    if (view.warn_cursor > output.last_warn && view.warn_table) {
        uint64_t first = output.last_warn + 1;
        if (view.warn_cursor - output.last_warn > kMaxArrayRead) {
            first = view.warn_cursor - kMaxArrayRead + 1;
            emit_capped(job, output, "warning", "Warning output was truncated because it was produced too quickly.");
        }
        std::vector<std::string> lines;
        if (read_array_strings(view.warn_table, first, view.warn_cursor, lines)) {
            for (const std::string& line : lines) emit_capped(job, output, "warning", line);
        }
        output.last_warn = view.warn_cursor;
    }

    if (view.out_cursor > output.last_out && view.out_table) {
        uint64_t first = output.last_out + 1;
        if (view.out_cursor - output.last_out > kMaxArrayRead) {
            first = view.out_cursor - kMaxArrayRead + 1;
            emit_capped(job, output, "warning", "Output was truncated because it was produced too quickly.");
        }
        std::vector<std::string> lines;
        if (read_array_strings(view.out_table, first, view.out_cursor, lines)) {
            for (const std::string& line : lines) emit_capped(job, output, "output", line);
        }
        output.last_out = view.out_cursor;
    }

    if (view.out_cursor >= kMaxWrapperOutputLines && !output.wrapper_limit_reported) {
        output.wrapper_limit_reported = true;
        emit_capped(job, output, "warning", "The script produced the maximum number of output lines; further prints are dropped.");
    }
}

void finish_job(const std::shared_ptr<RunJob>& job) {
    job->finished.store(true);
    std::lock_guard<std::mutex> lock(g_run_mutex);
    if (g_active_run == job) g_active_run.reset();
}

static bool remote_call_self_test(std::string& detail);

static bool remote_rawrunprotected_noop_test(uint64_t L, std::string& detail) {
    detail.clear();
    std::string alloc_error;
    const uint64_t ret_addr = exeki::remote_alloc(g_process, 16, PAGE_READWRITE, alloc_error);
    if (!ret_addr) { detail = "noop alloc failed: " + alloc_error; return false; }
    const uint8_t ret_insn = 0xC3;
    bool ok = write_mem(ret_addr, &ret_insn, sizeof(ret_insn));
    if (ok) {
        DWORD old_protect = 0;
        ok = VirtualProtectEx(g_process, reinterpret_cast<LPVOID>(ret_addr), 16, PAGE_EXECUTE_READ, &old_protect) != FALSE;
        if (!ok) detail = exeki::last_error("VirtualProtectEx(noop)");
    }
    if (!ok) {
        if (detail.empty()) detail = "noop write failed";
        exeki::remote_free(g_process, ret_addr, alloc_error);
        return false;
    }

    uint64_t result = 0;
    std::string call_error;
    const bool called = g_caller.call(g_luaD_rawrunprotected, {L, ret_addr, 0}, result, call_error, kCallTimeoutMs);
    exeki::remote_free(g_process, ret_addr, alloc_error);
    if (!called) { detail = call_error; return false; }
    if (result != LUA_OK) { detail = "noop returned status " + std::to_string(result); return false; }
    return true;
}

void run_worker(std::shared_ptr<RunJob> job) {
    const auto finish = [&](const std::string& terminal) {
        emit_run_event(job->id, terminal, terminal == "stopped" ? "Run cancelled." : "");
        finish_job(job);
    };

    if (g_shutdown.load() || job->cancel.load()) {
        finish("stopped");
        return;
    }

    std::string bytecode;
    try {
        bytecode = compile_chunk(wrap_source(job->source));
    } catch (const std::exception& exception) {
        emit_run_event(job->id, "compile_error", exception.what());
        finish("completed");
        return;
    } catch (...) {
        emit_run_event(job->id, "compile_error", "Luau compilation failed.");
        finish("completed");
        return;
    }

    if (bytecode.empty() || static_cast<uint8_t>(bytecode[0]) == 0) {
        const std::string message = bytecode.empty() ? "Luau produced no bytecode." : bytecode.substr(1);
        emit_run_event(job->id, "compile_error", message);
        finish("completed");
        return;
    }

    if (g_shutdown.load() || job->cancel.load()) {
        finish("stopped");
        return;
    }

    uint64_t thread = 0;
    uint64_t anchor = 0;
    std::string error;
    if (!g_caller.create_thread(thread, anchor, error)) {
        emit_run_event(job->id, "runtime_error", "Could not create a Roblox Lua thread: " + error);
        finish("completed");
        return;
    }

    if (!configure_thread_extra_space(thread, error)) {
        emit_run_event(job->id, "runtime_error", error);
        finish("completed");
        return;
    }

    const std::string chunk_name = "=exeki";
    const size_t total = chunk_name.size() + 1 + bytecode.size();
    std::string alloc_error;
    const uint64_t buffer = exeki::remote_alloc(g_process, total, PAGE_READWRITE, alloc_error);
    if (!buffer) {
        emit_run_event(job->id, "runtime_error", "Could not allocate the remote bytecode buffer: " + alloc_error);
        finish("completed");
        return;
    }

    std::vector<uint8_t> payload(total, 0);
    std::memcpy(payload.data(), chunk_name.c_str(), chunk_name.size() + 1);
    std::memcpy(payload.data() + chunk_name.size() + 1, bytecode.data(), bytecode.size());
    if (!write_mem(buffer, payload.data(), payload.size())) {
        exeki::remote_free(g_process, buffer, alloc_error);
        emit_run_event(job->id, "runtime_error", "Could not write the compiled chunk into Roblox.");
        finish("completed");
        return;
    }

    if (g_luaD_rawrunprotected) {
        std::string remote_check;
        if (!remote_call_self_test(remote_check)) {
            emit_run_event(job->id, "runtime_error", "remote-call self test failed: " + remote_check);
            finish("completed");
            return;
        }
    }

    if (g_luaD_rawrunprotected) {
        std::string noop_error;
        if (!remote_rawrunprotected_noop_test(thread, noop_error)) {
            emit_run_event(job->id, "runtime_error", "luaD_rawrunprotected noop test failed: " + noop_error);
            finish("completed");
            return;
        }
    }

    uint64_t load_status = 0;
    bool loaded = false;
    if (g_load_context_run && g_luaD_rawrunprotected) {
        // 0.749: no standalone luau_load export; replicate luau_load by running
        // LoadContext::run under luaD_rawrunprotected with GC paused.
        struct RemoteLoadContext {
            uint64_t strings_data = 0;
            uint64_t strings_size = 0;
            uint64_t strings_cap = 0;
            uint64_t protos_data = 0;
            uint64_t protos_size = 0;
            uint64_t protos_cap = 0;
            uint64_t chunkname = 0;
            uint64_t data = 0;
            uint64_t size = 0;
            uint32_t env = 0;
            int32_t result = 1; // non-zero = error until LoadContext::run sets it
        } ctx{};
        ctx.chunkname = buffer;
        ctx.data = buffer + chunk_name.size() + 1;
        ctx.size = bytecode.size();
        ctx.env = 0;
        ctx.result = 1;

        std::string ctx_error;
        const uint64_t ctx_addr = exeki::remote_alloc(g_process, sizeof(ctx), PAGE_READWRITE, ctx_error);
        if (!ctx_addr) {
            exeki::remote_free(g_process, buffer, alloc_error);
            emit_run_event(job->id, "runtime_error", "Could not allocate the remote load context: " + ctx_error);
            finish("completed");
            return;
        }
        if (!write_mem(ctx_addr, &ctx, sizeof(ctx))) {
            exeki::remote_free(g_process, ctx_addr, ctx_error);
            exeki::remote_free(g_process, buffer, alloc_error);
            emit_run_event(job->id, "runtime_error", "Could not write the remote load context.");
            finish("completed");
            return;
        }

        uint64_t global = 0;
        uint64_t old_gc_threshold = 0;
        uint8_t old_gc_stop = 0;
        bool gc_paused = false;
        if (read_at(thread + kStateGlobal, global) && global) {
            if (read_at(global + kGlobalGCthreshold, old_gc_threshold) &&
                read_mem(global + kGlobalGcStop, &old_gc_stop, sizeof(old_gc_stop))) {
                const uint64_t paused_threshold = ~static_cast<uint64_t>(0);
                const uint8_t paused_gc_stop = 1;
                gc_paused = write_mem(global + kGlobalGCthreshold, &paused_threshold, sizeof(paused_threshold)) &&
                            write_mem(global + kGlobalGcStop, &paused_gc_stop, sizeof(paused_gc_stop));
            }
        }

        uint64_t raw_status = 0;
        loaded = g_caller.call(g_luaD_rawrunprotected, {thread, g_load_context_run, ctx_addr}, raw_status, error, kCallTimeoutMs);

        if (gc_paused && global) {
            // Best-effort restore; do not mask the load result.
            write_mem(global + kGlobalGCthreshold, &old_gc_threshold, sizeof(old_gc_threshold));
            write_mem(global + kGlobalGcStop, &old_gc_stop, sizeof(old_gc_stop));
        }

        RemoteLoadContext out_ctx{};
        if (loaded && read_mem(ctx_addr, &out_ctx, sizeof(out_ctx))) {
            // luaD_rawrunprotected returns 0 on OK; LoadContext::run stores loadsafe() result in ctx.result.
            if (raw_status != LUA_OK) {
                load_status = raw_status;
            } else {
                load_status = static_cast<uint64_t>(static_cast<int64_t>(out_ctx.result));
            }
        } else if (loaded) {
            load_status = raw_status;
        }

        exeki::remote_free(g_process, ctx_addr, ctx_error);
        exeki::remote_free(g_process, buffer, alloc_error);
    } else {
        loaded = g_caller.call(g_luau_load,
                               {thread, buffer, buffer + chunk_name.size() + 1, bytecode.size(), 0},
                               load_status, error, kCallTimeoutMs);
        exeki::remote_free(g_process, buffer, alloc_error);
    }

    if (!loaded) {
        emit_run_event(job->id, "runtime_error", "luau_load failed: " + error);
        finish("completed");
        return;
    }
    if (load_status != LUA_OK) {
        std::string message;
        read_stack_string(thread, message);
        if (message.empty()) message = "Roblox rejected the compiled chunk.";
        emit_run_event(job->id, "compile_error", message);
        finish("completed");
        return;
    }

    if (!apply_proto_capabilities(thread, error)) {
        emit_run_event(job->id, "runtime_error", error);
        finish("completed");
        return;
    }

    uint64_t resume_status = 0;
    const bool resumed = g_caller.call(g_lua_resume, {thread, 0, 0}, resume_status, error, kCallTimeoutMs);
    if (!resumed) {
        emit_run_event(job->id, "runtime_error", "lua_resume failed: " + error);
        finish("completed");
        return;
    }
    if (resume_status != LUA_OK) {
        std::string message;
        read_stack_string(thread, message);
        if (message.empty()) message = "The Roblox script thread raised an error.";
        emit_run_event(job->id, "runtime_error", message);
        finish("completed");
        return;
    }

    uint64_t state_table = 0;
    const ULONGLONG state_deadline = GetTickCount64() + 5000;
    while (!state_table && !g_shutdown.load() && GetTickCount64() < state_deadline) {
        find_global_table(state_table);
        if (!state_table) Sleep(20);
    }

    if (!state_table) {
        emit_run_event(job->id, "runtime_error",
                       "The script started, but its external state table was not found. The Lua wrapper may have been sandboxed.");
        pop_anchor(anchor, anchor + sizeof(RemoteTValue));
        finish("completed");
        return;
    }

    OutputState output;
    bool cancel_written = false;
    RunView view;
    ULONGLONG cancel_time = 0;

    const ULONGLONG started = GetTickCount64();

    for (;;) {
        if (g_shutdown.load()) {
            pop_anchor(anchor, anchor + sizeof(RemoteTValue));
            finish("stopped");
            return;
        }

        if (job->cancel.load() && !cancel_written) {
            cancel_written = write_cancel_flag(state_table);
            cancel_time = GetTickCount64();
        }

        if (GetTickCount64() - started >= kMaxRunMs) {
            emit_run_event(job->id, "limit_exceeded",
                           "Run timed out after 30 seconds. Stop is cooperative; if the script does not print/warn, it may still be running inside Roblox. Detach to abandon the bridge.");
            pop_anchor(anchor, anchor + sizeof(RemoteTValue));
            finish("completed");
            return;
        }

        if (!read_run_view(state_table, view)) {
            Sleep(40);
            continue;
        }

        drain_output(*job, state_table, view, output);

        if (view.status == "completed") {
            pop_anchor(anchor, anchor + sizeof(RemoteTValue));
            finish("completed");
            return;
        }
        if (view.status == "error") {
            const std::string message = view.error.empty() ? "The Roblox script raised an error." : view.error;
            emit_run_event(job->id, "runtime_error", message);
            pop_anchor(anchor, anchor + sizeof(RemoteTValue));
            finish("completed");
            return;
        }
        if (view.status == "stopped") {
            pop_anchor(anchor, anchor + sizeof(RemoteTValue));
            finish("stopped");
            return;
        }
        if (job->cancel.load() && view.status == "scheduled" && GetTickCount64() - cancel_time > 2000) {
            pop_anchor(anchor, anchor + sizeof(RemoteTValue));
            finish("stopped");
            return;
        }
        if (job->cancel.load() && cancel_written && GetTickCount64() - cancel_time > 5000 && view.status == "running") {
            emit_run_event(job->id, "warning", "Stop is cooperative: the script is still running (no print/warn checkpoint). Detach to abandon the bridge.");
            cancel_time = GetTickCount64(); // avoid spamming
        }

        Sleep(40);
    }
}

// ---------------------------------------------------------------------------
// Startup
// ---------------------------------------------------------------------------
bool resolve_signature(const char* name, const std::vector<const char*>& patterns, uint64_t& out, std::string& error) {
    uint64_t readable = 0;
    uint64_t total = 0;
    for (const char* text : patterns) {
        Pattern pattern;
        if (!parse_pattern(text, pattern)) continue;
        ScanStats stats;
        out = scan_pattern(pattern, stats);
        readable = std::max(readable, stats.readable);
        total = std::max(total, stats.total);
        if (out) return true;
    }

    error = std::string("Could not find ") + name + " in RobloxPlayerBeta.exe.";
    if (total) {
        error += " Read " + std::to_string(readable) + " of " + std::to_string(total) + " executable bytes.";
        if (readable < total) {
            error += " Hyperion page protection blocked the rest; add the function RVA to the profile or attach after the client has decrypted its code pages.";
        }
    }
    error += " Refresh the signatures for this client version.";
    return false;
}

bool resolve_signature(const char* name, const char* text, uint64_t& out, std::string& error) {
    return resolve_signature(name, std::vector<const char*>{text}, out, error);
}

// A non-zero profile RVA bypasses signature scanning. Zero means "unset", so a
// real RVA of zero (impossible for a module entry point) is never mistaken for
// a configured value.
bool use_profile_rva(const char* name, uint64_t rva, uint64_t& out, bool& used, std::string& error) {
    used = false;
    if (!rva) return true;
    used = true;
    if (rva >= g_module_size) {
        error = std::string("The profile RVA for ") + name + " is outside RobloxPlayerBeta.exe.";
        return false;
    }
    out = g_base + rva;
    return true;
}

bool initialize_process(const Profile& profile, std::string& error) {
    g_process = exeki::open_process(g_pid, error);
    if (!g_process) return false;

    g_thread_process = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE,
        FALSE, g_pid);

    g_modules = exeki::snapshot_modules(g_pid, error);
    if (g_modules.empty()) return false;

    const exeki::RemoteModule* roblox = exeki::find_module(g_modules, "robloxplayerbeta.exe");
    if (!roblox) {
        error = "RobloxPlayerBeta.exe is not loaded in the selected process.";
        return false;
    }
    g_base = roblox->base;
    g_module_size = roblox->size;

    if (!read_mem(g_base + profile.opcode_table, g_opcode_lookup, sizeof(g_opcode_lookup))) {
        error = "Could not read the Roblox opcode lookup table.";
        return false;
    }

    uint8_t seen[256] = {};
    size_t distinct = 0;
    for (uint8_t value : g_opcode_lookup) {
        if (!seen[value]) {
            seen[value] = 1;
            ++distinct;
        }
    }
    if (distinct < 8) {
        error = "The opcode lookup table does not look like a valid permutation.";
        return false;
    }

    g_get_lua_state = g_base + profile.get_lua_state;

    std::vector<const char*> resume_sigs = {
        "48 89 74 24 10 57 48 83 EC ?? 49 63 F0 48 8B F9 44 8B C6 E8 ?? ?? ?? ?? 85 C0 75 ?? 48 8B 47 78",
        "48 89 74 24 ? 57 48 83 EC ? 49 63 F0 48 8B F9 44 8B C6 E8 ? ? ? ? 85 C0 75 ? 48 8B 47",
        "48 89 5C 24 ? 48 89 74 24 ? 57 48 83 EC ? 49 63 F0 48 8B F9 44 8B C6 E8 ? ? ? ? 85 C0",
    };
    std::vector<const char*> load_sigs = {
        "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 81 EC ?? ?? ?? ?? 4C 8B F2 48 8B D9 C6 45 67 ??",
        "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 ? ? ? ? 48 81 EC ? ? ? ? 4C 8B F2",
    };
    std::vector<const char*> newthread_sigs = {
        "48 89 5C 24 ? 57 48 83 EC ? 44 0F B6 41 ? BA ? ? ? ? 48 8B F9 E8 ? ? ? ? 48 8B 57 ? 48 8B D8 44 0F B6 42 ? C6 00 ? 41 80 E0 ? 44 88 40 ?",
        "48 89 5C 24 ? 57 48 83 EC ? 44 0F B6 41 ? BA ? ? ? ? 48 8B F9 E8 ? ? ? ? 48 8B 57 ? 48 8B D8",
    };
    if (!profile.sig_lua_resume.empty()) { resume_sigs.insert(resume_sigs.begin(), profile.sig_lua_resume.c_str()); }
    if (!profile.sig_luau_load.empty()) { load_sigs.insert(load_sigs.begin(), profile.sig_luau_load.c_str()); }
    if (!profile.sig_luae_newthread.empty()) { newthread_sigs.insert(newthread_sigs.begin(), profile.sig_luae_newthread.c_str()); }

    bool used_profile_rva = false;
    if (!use_profile_rva("Luau::lua_resume", profile.lua_resume, g_lua_resume, used_profile_rva, error)) {
        return false;
    }
    if (!used_profile_rva && !resolve_signature("Luau::lua_resume", resume_sigs, g_lua_resume, error)) {
        return false;
    }

    // 0.749+ path: no standalone luau_load; load via luaD_rawrunprotected + LoadContext::run.
    bool used_load_run = false;
    bool used_rawrun = false;
    if (!use_profile_rva("LoadContext::run", profile.load_context_run, g_load_context_run, used_load_run, error)) {
        return false;
    }
    if (!use_profile_rva("luaD_rawrunprotected", profile.luaD_rawrunprotected, g_luaD_rawrunprotected, used_rawrun, error)) {
        return false;
    }

    if (!used_load_run || !used_rawrun) {
        // Fallback: legacy standalone luau_load signature/profile RVA.
        if (!use_profile_rva("Luau::luau_load", profile.luau_load, g_luau_load, used_profile_rva, error)) {
            return false;
        }
        if (!used_profile_rva && !resolve_signature("Luau::luau_load", load_sigs, g_luau_load, error)) {
            if (!(g_load_context_run && g_luaD_rawrunprotected)) return false;
            // rawrunprotected path is available; ignore luau_load resolution failure.
            error.clear();
        }
    }

    // Creating a new Lua thread is disabled until the real 0.749 luaE_newthread /
    // lua_newthread target + calling convention are verified. Do not use stale scans.
    g_newthread = 0;
    (void)newthread_sigs;

    g_nt_continue = exeki::remote_proc_address(g_process, g_modules, "ntdll.dll", "NtContinue", error);
    if (!g_nt_continue) return false;

    g_null_cell = exeki::remote_alloc(g_process, 8, PAGE_READWRITE, error);
    g_identity_cell = exeki::remote_alloc(g_process, 8, PAGE_READWRITE, error);
    g_script_cell = exeki::remote_alloc(g_process, 8, PAGE_READWRITE, error);
    g_max_caps_cell = exeki::remote_alloc(g_process, 8, PAGE_READWRITE, error);
    if (!g_null_cell || !g_identity_cell || !g_script_cell || !g_max_caps_cell) return false;

    std::vector<uint8_t> zero(8, 0);
    if (!write_mem(g_null_cell, zero.data(), zero.size())) {
        error = "Could not initialise the null argument cell.";
        return false;
    }
    if (!write_mem(g_identity_cell, zero.data(), zero.size()) || !write_mem(g_script_cell, zero.data(), zero.size())) {
        error = "Could not initialise Lua-state argument cells.";
        return false;
    }
    const uint64_t all_caps = ~static_cast<uint64_t>(0);
    if (!write_mem(g_max_caps_cell, &all_caps, sizeof(all_caps))) {
        error = "Could not initialise the capability mask.";
        return false;
    }

    if (!g_caller.initialize(error)) return false;

    return true;
}

bool find_script_context_from_profile(const Profile& profile, uint64_t& script_context) {
    script_context = 0;
    uint64_t scheduler = 0;
    if (!read_at(g_base + profile.task_scheduler, scheduler) || !scheduler) return false;

    uint64_t begin = 0;
    uint64_t end = 0;
    if (!read_at(scheduler + profile.jobs_begin, begin)) return false;
    if (!read_at(scheduler + profile.jobs_end, end)) return false;
    if (!begin || end <= begin || (end - begin) % sizeof(uint64_t) != 0) return false;

    const uint64_t count = (end - begin) / sizeof(uint64_t);
    if (!count || count > 8192) return false;

    for (uint64_t index = 0; index < count; ++index) {
        uint64_t job = 0;
        if (!read_at(begin + index * sizeof(uint64_t), job) || !job) continue;
        uint64_t vtable = 0;
        if (!read_at(job, vtable)) continue;
        if (vtable != g_base + profile.whjs_vtable) continue;
        uint64_t candidate = 0;
        if (!read_at(job + profile.job_script_context, candidate) || !candidate) continue;
        uint8_t probe = 0;
        if (!read_at(candidate, probe)) continue;
        script_context = candidate;
        return true;
    }
    return false;
}

static bool remote_call_self_test(std::string& detail) {
    detail.clear();

    // CallGate test backend: reuse an existing Roblox thread; no remote thread, no DLL injection.
    if (!g_caller.test_remote_thread_callgate(detail)) {
        detail = "remote call failed: CallGate transport noop test failed: " + detail;
        return false;
    }
    return true;
}

bool locate_root_state(const Profile& profile, uint64_t script_context, uint64_t& root, std::string& reason) {
    root = 0;
    reason.clear();

    if (profile.require_bypass) {
        uint8_t current = 0;
        if (read_at(script_context + profile.require_bypass, current)) {
            const uint8_t enabled = 1;
            write_mem(script_context + profile.require_bypass, &enabled, sizeof(enabled));
        }
    }

    uint64_t result = 0;

    // 1) Try read-only discovery first. If we can validate lua_State safely, don't remote-call Roblox.
    if (probe_script_context_for_lua_state(script_context, result)) {
        root = result;
        return true;
    }

    // 2) Prove remote execution with a harmless call before calling any Luau/Roblox VM function.
    std::string remote_check;
    if (!remote_call_self_test(remote_check)) {
        reason = remote_check;
        return false;
    }

    // 3) Fall back to Roblox's get_lua_state only after remote execution is proven.
    std::string error;
    // 0.749 getGlobalState(this, &identity, &script) returns lua_State* in rax (verify per build).
    // Use separate writable cells; don't share one scratch cell for two out/in params.
    const uint32_t zero32 = 0;
    const uint64_t zero64 = 0;
    if (g_identity_cell) write_mem(g_identity_cell, &zero32, sizeof(zero32));
    if (g_script_cell) write_mem(g_script_cell, &zero64, sizeof(zero64));
    if (!g_caller.call(g_get_lua_state, {script_context, g_identity_cell ? g_identity_cell : g_null_cell, g_script_cell ? g_script_cell : g_null_cell}, result, error)) {
        reason = "get_lua_state call failed: " + error + " (RVA 0x" + [&](){ char b[32]; std::snprintf(b,sizeof(b),"%llX",(unsigned long long)(g_get_lua_state - g_base)); return std::string(b);}() + ")";
        return false;
    }
    if (!result) {
        reason = "get_lua_state returned null.";
        return false;
    }

    uint8_t status = 1;
    uint64_t global = 0;
    uint64_t stack = 0;
    uint64_t top = 0;
    uint64_t gt = 0;
    if (!read_at(result + kStateStatus, status)) { reason = "could not read lua_State.status"; return false; }
    if (status != LUA_OK) { reason = "lua_State.status is not LUA_OK (" + std::to_string(static_cast<unsigned>(status)) + ")"; return false; }
    if (!read_at(result + kStateGlobal, global) || !global) { reason = "could not read lua_State.global"; return false; }
    if (!read_at(result + kStateStack, stack) || !stack) { reason = "could not read lua_State.stack"; return false; }
    if (!read_at(result + kStateTop, top)) { reason = "could not read lua_State.top"; return false; }
    if (top < stack) { reason = "lua_State.top < stack"; return false; }
    if (!probe_state_gt(result, gt) || !gt) { reason = "could not locate lua_State.gt (probe failed)"; return false; }

    uint8_t probe = 0;
    if (!read_at(gt, probe)) { reason = "lua_State.gt was unreadable"; return false; }

    root = result;
    return true;
}

void warmup_worker(const Profile profile) {
    const ULONGLONG deadline = GetTickCount64() + kWarmupDeadlineMs;
    std::string last_error = "Roblox's ScriptContext has not been found yet. Join a game and attach again.";

    while (!g_shutdown.load()) {
        uint64_t script_context = 0;
        if (find_script_context_from_profile(profile, script_context)) {
            g_script_context = script_context;
            uint64_t root = 0;
            std::string locate_reason;
            if (locate_root_state(profile, script_context, root, locate_reason)) {
                uint64_t gt = 0;
                if (probe_state_gt(root, gt) && gt) {
                    g_root = root;
                    g_gt = gt;
                    g_ready.store(true, std::memory_order_release);
                    emit_status("ready",
                                "External bridge ready. Luau is loaded through Roblox's own VM; no DLL/PE was injected.",
                                script_context, g_base);
                    return;
                }
                last_error = "The Roblox Lua state has no global table (gt probe failed after root validation).";
            } else {
                last_error = "ScriptContext was found, but Lua state not ready: " + (locate_reason.empty() ? "unknown reason" : locate_reason) + ". Join a game and try again.";

                // Fail closed on remote-call failure; don't hammer a potentially corrupted/process-protected state.
                if (locate_reason.rfind("remote call failed", 0) == 0 ||
                    locate_reason.rfind("get_lua_state call failed", 0) == 0) {
                    break;
                }
            }
        }

        if (GetTickCount64() >= deadline) break;
        for (int tick = 0; tick < 10 && !g_shutdown.load(); ++tick) {
            Sleep(50);
        }
    }

    if (!g_shutdown.load()) {
        emit_status("error", last_error, g_script_context, g_base);
        g_shutdown.store(true);
    }
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
void handle_run(const std::string& id, const std::string& source) {
    if (!g_ready.load(std::memory_order_acquire)) {
        emit_run_event(id, "runtime_error", "The external bridge is not ready. Join a Roblox game and wait for attach to complete.");
        emit_run_event(id, "completed", "");
        return;
    }
    if (source.size() > kMaxSource) {
        emit_run_event(id, "compile_error", "Script source is limited to 1 MiB.");
        emit_run_event(id, "completed", "");
        return;
    }

    auto job = std::make_shared<RunJob>();
    job->id = id;
    job->source = source;

    {
        std::lock_guard<std::mutex> lock(g_run_mutex);
        if (g_active_run) {
            emit_run_event(id, "runtime_error", "Another external script is already running.");
            emit_run_event(id, "completed", "");
            return;
        }
        g_active_run = job;
    }

    std::thread([job]() { run_worker(job); }).detach();
}

void handle_stop(const std::string& id) {
    std::lock_guard<std::mutex> lock(g_run_mutex);
    if (g_active_run && g_active_run->id == id) {
        g_active_run->cancel.store(true);
    }
}

}  // namespace

int main(int argc, char** argv) {
    uint32_t pid = 0;
    std::string profile_path;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--pid" && index + 1 < argc) {
            pid = static_cast<uint32_t>(std::stoul(argv[++index]));
        } else if (argument == "--profile" && index + 1 < argc) {
            profile_path = argv[++index];
        }
    }

    if (!pid || profile_path.empty()) {
        std::cerr << "usage: exeki-external-host --pid <pid> --profile <path>" << std::endl;
        return 2;
    }
    g_pid = pid;

    emit_status("starting", "Opening the Roblox process and resolving the external bridge.");

    Profile profile;
    if (!load_profile(profile_path, profile)) {
        emit_status("error", "Could not load the Roblox profile/offsets.");
        return 3;
    }

    std::string error;
    if (!initialize_process(profile, error)) {
        emit_status("error", error, 0, g_base);
        return 4;
    }

    std::thread warmup(warmup_worker, profile);

    std::string line;
    constexpr size_t kMaxLine = 8 * 1024 * 1024;
    while (!g_shutdown.load() && std::getline(std::cin, line)) {
        if (line.empty()) continue;
        if (line.size() > kMaxLine) {
            emit_status("error", "An external command exceeded the protocol size limit.");
            continue;
        }

        std::map<std::string, exeki::json::Value> object;
        std::string parse_error;
        if (!exeki::json::parse_object(line, object, parse_error)) {
            emit_status("error", "Invalid external command: " + parse_error);
            continue;
        }

        const auto op = object.find("op");
        if (op == object.end() || op->second.is_number) {
            emit_status("error", "External commands require an 'op' string.");
            continue;
        }
        const std::string id = object.count("id") && !object["id"].is_number ? object["id"].string : std::string();

        if (op->second.string == "run") {
            const auto source = object.find("source");
            if (source == object.end() || source->second.is_number) {
                emit_run_event(id, "compile_error", "The run command is missing its source.");
                emit_run_event(id, "completed", "");
                continue;
            }
            handle_run(id, source->second.string);
        } else if (op->second.string == "stop") {
            handle_stop(id);
        } else if (op->second.string == "ping") {
            emit_pong(id);
        } else if (op->second.string == "detach") {
            g_shutdown.store(true);
            break;
        } else {
            emit_status("error", "Unknown external command: " + op->second.string);
        }
    }

    g_shutdown.store(true);
    if (warmup.joinable()) {
        if (warmup.get_id() != std::this_thread::get_id()) warmup.join();
        else warmup.detach();
    }

    // Give detached run workers a moment to unwind. A script that never returns
    // is left running in Roblox; closing the bridge does not terminate it.
    Sleep(150);

    if (g_process) CloseHandle(g_process);
    if (g_thread_process) CloseHandle(g_thread_process);
    return 0;
}
