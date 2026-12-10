#include "luau_host.h"

#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "lua.h"
#include "lualib.h"
#include "lapi.h"
#include "lobject.h"
#include "lstate.h"

#include "Luau/BytecodeBuilder.h"
#include "Luau/BytecodeUtils.h"
#include "Luau/Compiler.h"

#include "pipe.h"

#include <winhttp.h>

namespace exeki {
namespace {

constexpr size_t kMaxSource = 1024 * 1024;
constexpr size_t kMaxOutput = 1024 * 1024;
constexpr size_t kMaxEvents = 2'000;
constexpr size_t kMaxPending = 8;
constexpr size_t kExtraSpaceSize = 0xB0;

uintptr_t kMaxCapabilities = static_cast<uintptr_t>(~uintptr_t{0});

struct Config {
    uint64_t target_base = 0;
    uint64_t nil_object = 0;
    uint64_t dummy_node = 0;
    uint64_t opcode_table = 0;
    uint64_t get_lua_state = 0;
    uint64_t whjs_vtable = 0;
    uint64_t task_scheduler = 0;
    uint64_t luau_execute = 0;
    uint32_t jobs_begin = 0;
    uint32_t jobs_end = 0;
    uint32_t require_bypass = 0;
    uint32_t job_script_context = 0;
    uint64_t fake_datamodel = 0;
    uint32_t real_datamodel = 0;
    uint32_t dm_children_container = 0;
    uint32_t sc_lua_state = 0;
};

// Local fallbacks used only when profile sentinels are 0 (unverified build).
// Their addresses are passed to the vendored VM in place of client sentinels.
// Raw storage avoids touching vendored struct layouts from this TU.
alignas(16) static unsigned char g_local_nil_value[sizeof(TValue)] = {};
alignas(16) static unsigned char g_local_dummy_node[sizeof(LuaNode)] = {};

Config g_config;
std::shared_ptr<Pipe> g_pipe;
HostEmitter g_emitter;
std::atomic<bool> g_ready{false};
std::atomic<bool> g_shutdown{false};
bool g_warmup_started = false;
// Signature-scan cache: the .text scan runs once per warmup; later
// attempts reuse cached hit RVAs instead of rescanning ~100MB.
bool g_sigscan_tried = false;
std::vector<uint64_t> g_sigscan_hits;
lua_State* g_root = nullptr;

struct RunState {
    std::string id;
    std::string source;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> error_emitted{false};
    std::atomic<bool> completed_emitted{false};
    std::atomic<size_t> events{0};
    std::atomic<size_t> bytes{0};
    std::atomic<bool> limit_reported{false};
};

std::mutex g_state_mutex;
std::deque<std::shared_ptr<RunState>> g_queue;
std::unordered_map<std::string, std::shared_ptr<RunState>> g_runs;

// Last-region cache for readable(): the discovery scan issues tens of
// thousands of tiny reads clustered in a few heap regions, and a
// VirtualQuery syscall per read (amplified by Hyperion instrumentation)
// made one scan attempt take tens of seconds — long enough for the warmup
// thread to be terminated mid-scan. Regions are uniform in
// State/Protect by definition, so caching the last region is sound for
// clustered accesses; the mutex only guards the cache slots.
std::mutex g_readable_mutex;
uint64_t g_cached_region_base = 0;
uint64_t g_cached_region_end = 0;
DWORD g_cached_protect = 0;
DWORD g_cached_state = 0;
bool g_cached_region_valid = false;

bool readable(uint64_t address, size_t size) {
    if (!address || size == 0) return false;
    if (address > UINTPTR_MAX - size) return false;
    const uint64_t end = address + size;
    {
        std::lock_guard<std::mutex> lock(g_readable_mutex);
        if (g_cached_region_valid && address >= g_cached_region_base && end <= g_cached_region_end) {
            return g_cached_state == MEM_COMMIT &&
                   !(g_cached_protect & (PAGE_NOACCESS | PAGE_GUARD));
        }
    }
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof(info))) return false;
    const uint64_t start = reinterpret_cast<uint64_t>(info.BaseAddress);
    const uint64_t region_end = start + info.RegionSize;
    const bool ok = info.State == MEM_COMMIT &&
                    !(info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && end <= region_end;
    {
        std::lock_guard<std::mutex> lock(g_readable_mutex);
        g_cached_region_base = start;
        g_cached_region_end = region_end;
        g_cached_protect = info.Protect;
        g_cached_state = info.State;
        g_cached_region_valid = true;
    }
    return ok;
}

template <typename T>
bool read_value(uint64_t address, T& value) {
    if (!readable(address, sizeof(T))) return false;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
    return true;
}

// Bulk snapshot: readable() guarantees [address, address+size) lies inside
// one committed region, so one memcpy replaces a VirtualQuery per qword.
bool read_block(uint64_t address, void* dst, size_t size) {
    if (!readable(address, size)) return false;
    std::memcpy(dst, reinterpret_cast<const void*>(address), size);
    return true;
}

void emit(const std::string& kind, const std::string& run_id, const std::string& text) {
    const HostEmitter emitter = g_emitter;
    if (!emitter) return;
    try {
        emitter(kind, run_id, text);
    } catch (...) {
        // The pipe layer reports its own failures; the scheduler thread must
        // never unwind because a client disconnected.
    }
}

std::shared_ptr<RunState> find_run(const std::string& id) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    const auto it = g_runs.find(id);
    return it == g_runs.end() ? nullptr : it->second;
}

void remove_run(const std::shared_ptr<RunState>& state) {
    if (!state) return;
    std::lock_guard<std::mutex> lock(g_state_mutex);
    const auto it = g_runs.find(state->id);
    if (it != g_runs.end() && it->second == state) g_runs.erase(it);
}

void emit_run(const std::shared_ptr<RunState>& state, const std::string& kind, const std::string& text,
              bool force = false) {
    if (!state) return;
    if (!force) {
        const size_t events = state->events.fetch_add(1) + 1;
        const size_t bytes = state->bytes.fetch_add(text.size()) + text.size();
        if (events > kMaxEvents || bytes > kMaxOutput) {
            if (!state->limit_reported.exchange(true)) {
                emit("warning", state->id, "Output limit reached; further output is discarded.");
            }
            return;
        }
    }
    emit(kind, state->id, text);
}

void finish_run(const std::shared_ptr<RunState>& state) {
    if (!state) return;
    state->completed_emitted.store(true);
    remove_run(state);
}

std::string upvalue_string(lua_State* L) {
    size_t length = 0;
    const char* value = lua_tolstring(L, lua_upvalueindex(1), &length);
    return value ? std::string(value, length) : std::string();
}

std::string argument_string(lua_State* L, int index) {
    size_t length = 0;
    const char* value = luaL_tolstring(L, index, &length);
    if (!value) return {};
    std::string result(value, length);
    lua_pop(L, 1);
    return result;
}

void set_global(lua_State* L, const char* name, lua_CFunction function, const std::string* upvalue) {
    if (upvalue) {
        lua_pushlstring(L, upvalue->data(), upvalue->size());
        lua_pushcclosure(L, function, name, 1);
    } else {
        lua_pushcclosure(L, function, name, 0);
    }
    lua_setglobal(L, name);
}

int l_print(lua_State* L) {
    const std::string id = upvalue_string(L);
    const std::shared_ptr<RunState> state = find_run(id);
    if (!state) return 0;
    if (state->cancelled.load(std::memory_order_relaxed)) {
        luaL_error(L, "__exeki_cancelled");
        return 0;
    }

    std::string text;
    const int count = lua_gettop(L);
    for (int index = 1; index <= count; ++index) {
        size_t length = 0;
        const char* value = luaL_tolstring(L, index, &length);
        if (!value) continue;
        if (index > 1) text.push_back('\t');
        text.append(value, length);
        lua_pop(L, 1);
        if (text.size() > 64 * 1024) {
            text.append("...");
            break;
        }
    }
    emit_run(state, "output", text);
    return 0;
}

int l_warn(lua_State* L) {
    const std::string id = upvalue_string(L);
    const std::shared_ptr<RunState> state = find_run(id);
    if (!state) return 0;
    if (state->cancelled.load(std::memory_order_relaxed)) {
        luaL_error(L, "__exeki_cancelled");
        return 0;
    }

    std::string text;
    const int count = lua_gettop(L);
    for (int index = 1; index <= count; ++index) {
        size_t length = 0;
        const char* value = luaL_tolstring(L, index, &length);
        if (!value) continue;
        if (index > 1) text.push_back('\t');
        text.append(value, length);
        lua_pop(L, 1);
        if (text.size() > 64 * 1024) {
            text.append("...");
            break;
        }
    }
    emit_run(state, "warning", text);
    return 0;
}

int l_error(lua_State* L) {
    const std::string id = upvalue_string(L);
    const std::shared_ptr<RunState> state = find_run(id);
    if (!state) return 0;
    if (state->cancelled.load(std::memory_order_relaxed)) return 0;
    if (state->error_emitted.exchange(true)) return 0;
    emit_run(state, "error", argument_string(L, 1), true);
    return 0;
}

int l_done(lua_State* L) {
    (void)L;
    const std::string id = upvalue_string(L);
    const std::shared_ptr<RunState> state = find_run(id);
    if (!state) return 0;
    if (state->completed_emitted.exchange(true)) return 0;
    if (state->cancelled.load(std::memory_order_relaxed)) {
        emit_run(state, "stopped", "Run cancelled.", true);
    } else {
        emit_run(state, "completed", "", true);
    }
    remove_run(state);
    return 0;
}

int l_status(lua_State* L) {
    emit("status", "", argument_string(L, 1));
    return 0;
}

class RuntimeEncoder final : public Luau::BytecodeEncoder {
public:
    void encode(uint32_t* data, size_t count) override {
        const auto* lookup = reinterpret_cast<const uint8_t*>(Offsets::Luau::OpcodeLookupTable);
        if (!lookup) return;
        for (size_t index = 0; index < count;) {
            const uint8_t opcode = LUAU_INSN_OP(data[index]);
            const uint8_t slot = static_cast<uint8_t>(opcode * 227);
            data[index] = (data[index] & ~0xFFu) | lookup[slot];
            index += Luau::getOpLength(static_cast<LuauOpcode>(opcode));
        }
    }
};

std::string wrap_source(const std::string& source) {
    std::string wrapped;
    wrapped.reserve(source.size() + 256);
    wrapped += "local __exeki_fn = function(...) ";
    wrapped += source;
    wrapped += "\nend\n";
    wrapped += "local __exeki_ok, __exeki_err = pcall(__exeki_fn)\n";
    wrapped += "if not __exeki_ok then __exeki_error(tostring(__exeki_err)) end\n";
    wrapped += "__exeki_done()\n";
    return wrapped;
}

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

bool schedule_closure(lua_State* T, const char* field, std::string& error) {
    lua_getglobal(T, "task");
    if (!lua_istable(T, -1)) {
        lua_pop(T, 1);
        error = "Roblox's task library is not available on this thread.";
        return false;
    }
    lua_getfield(T, -1, field);
    if (!lua_isfunction(T, -1)) {
        lua_pop(T, 2);
        error = std::string("Roblox's task.") + field + " is not available on this thread.";
        return false;
    }
    lua_remove(T, -2);
    lua_insert(T, -2);

    const int status = lua_pcall(T, 1, 0, 0);
    if (status != LUA_OK) {
        const char* value = lua_tostring(T, -1);
        error = value ? value : "task scheduling failed.";
        lua_pop(T, 1);
        return false;
    }
    return true;
}

bool configure_extra_space(lua_State* L, lua_State* T, std::string& error) {
    if (T->userdata) return true;

    if (L->global->cb.userthread) {
        error = "Roblox created the thread without an extra-space block; the installed callback path is incompatible.";
        return false;
    }

    RobloxExtraSpace* parent = L->userdata;
    if (!parent || !parent->SharedExtraSpace) {
        error = "The parent Lua thread has no Roblox extra-space block to inherit.";
        return false;
    }

    auto* block = static_cast<RobloxExtraSpace*>(
        VirtualAlloc(nullptr, kExtraSpaceSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!block) {
        error = "VirtualAlloc failed for the thread extra-space block.";
        return false;
    }

    block->SharedExtraSpace = parent->SharedExtraSpace;
    block->Capabilities = parent->Capabilities;
    block->Identity = parent->Identity;
    T->userdata = block;
    return true;
}

void set_thread_capabilities(lua_State* T) {
    if (!T->userdata) return;
    T->userdata->Identity = 8;
    // Roblox stores a pointer to the capability mask, not the mask itself.
    T->userdata->Capabilities = reinterpret_cast<uintptr_t>(&kMaxCapabilities);
}

void set_proto_capabilities(Proto* proto) {
    if (!proto) return;
    proto->userdata = &kMaxCapabilities;
    for (int index = 0; index < proto->sizep; ++index) {
        set_proto_capabilities(proto->p[index]);
    }
}

bool anchor_thread(lua_State* L, int& reference) {
    reference = lua_ref(L, -1);
    lua_pop(L, 1);
    return reference > LUA_REFNIL;
}

bool validate_profile(std::string& error) {
    if (!g_config.target_base) {
        error = "The Roblox image base was not supplied.";
        return false;
    }
    if (!readable(g_config.target_base, 0x1000)) {
        error = "The Roblox image base is not readable.";
        return false;
    }

    const auto byte = [](uint64_t address) { return *reinterpret_cast<const uint8_t*>(address); };

    // Sentinel objects: prefer client RVAs when supplied and valid.
    // A profile field of 0 (or an invalid sentinel) falls back to a local
    // object rather than failing the whole attach on an unverified build.
    if (g_config.nil_object && readable(g_config.nil_object, 1) && byte(g_config.nil_object) == 0) {
        // client nil sentinel accepted
    } else {
        g_config.nil_object = reinterpret_cast<uint64_t>(g_local_nil_value);
        *reinterpret_cast<int*>(g_local_nil_value + 0x0C) = LUA_TNIL;
    }
    if (g_config.dummy_node && readable(g_config.dummy_node, 1) && byte(g_config.dummy_node) == 0) {
        // client dummy node accepted
    } else {
        g_config.dummy_node = reinterpret_cast<uint64_t>(g_local_dummy_node);
        *reinterpret_cast<int*>(g_local_dummy_node + 0x0C) = LUA_TNIL;
        // LuaNode.key.tt is a 4-bit field; set the whole TKey tt word low bits.
        *reinterpret_cast<uint32_t*>(g_local_dummy_node + 0x1C) =
            static_cast<uint32_t>(LUA_TDEADKEY);
    }

    // Opcode table is required for bytecode encoding. A missing/invalid table
    // is fatal (encoding with a wrong table corrupts every instruction).
    if (!g_config.opcode_table || !readable(g_config.opcode_table, 256)) {
        error = "The opcode lookup table is not readable (profile missing/zero).";
        return false;
    }
    {
        uint8_t seen[256] = {};
        size_t distinct = 0;
        for (size_t index = 0; index < 256; ++index) {
            const uint8_t value = byte(g_config.opcode_table + index);
            if (!seen[value]) {
                seen[value] = 1;
                ++distinct;
            }
        }
        if (distinct < 8) {
            error = "The opcode lookup table does not look like an opcode permutation.";
            return false;
        }
    }

    // Function RVAs are best-effort. get_lua_state is only used when nonzero
    // and readable; luau_execute falls back to the vendored executor when 0
    // (SetRuntimeOffsets accepts a null client execute pointer).
    if (g_config.get_lua_state && !readable(g_config.get_lua_state, 16)) {
        g_config.get_lua_state = 0;
    }
    if (g_config.task_scheduler && !readable(g_config.task_scheduler, sizeof(uint64_t))) {
        g_config.task_scheduler = 0;
    }
    return true;
}

// --- Read helpers for discovery (in-process, guarded by readable()) ---

bool read_cstring(uint64_t address, std::string& out, size_t max_len = 256) {
    out.clear();
    for (size_t i = 0; i < max_len; ++i) {
        if (!readable(address + i, 1)) return false;
        const char c = *reinterpret_cast<const char*>(address + i);
        if (c == '\0') return true;
        out.push_back(c);
    }
    return false;
}

std::string instance_class_name(uint64_t instance) {
    uint64_t descriptor = 0;
    if (!read_value(instance + 0x18, descriptor) || !descriptor) return {};
    uint64_t name_ptr = 0;
    if (!read_value(descriptor + 0x08, name_ptr) || !name_ptr) return {};
    std::string name;
    if (!read_cstring(name_ptr, name)) return {};
    for (char c : name) {
        if (c < 32 || c >= 127) return {};
    }
    return name;
}

// Cheap header gate: type tag at +1 and status at +3 must match a thread
// before any field reads. Most heap pointers fail here in a single read
// instead of after ~11 field reads in looks_like_lua_state.
bool header_is_thread_state(uint64_t candidate) {
    uint32_t header = 0;
    if (!read_value(candidate, header)) return false;
    const uint32_t tt = (header >> 8) & 0xFF;
    const uint32_t status = (header >> 24) & 0xFF;
    return tt == static_cast<uint32_t>(LUA_TTHREAD) &&
           (status == static_cast<uint32_t>(LUA_OK) || status == static_cast<uint32_t>(LUA_YIELD));
}

bool looks_like_lua_state(lua_State* L) {
    if (!L || !readable(reinterpret_cast<uint64_t>(L), sizeof(lua_State))) return false;
    const uint64_t base = reinterpret_cast<uint64_t>(L);
    if (!readable(base, 0x88)) return false;
    if (!header_is_thread_state(base)) return false;
    uint64_t global = 0, stack = 0, stack_base = 0, top_value = 0, stack_last = 0;
    uint64_t ci = 0, base_ci = 0, gt = 0, userdata = 0;
    if (!read_value(base + 0x48, global)) return false;
    if (!read_value(base + 0x50, stack)) return false;
    if (!read_value(base + 0x58, stack_base)) return false;
    if (!read_value(base + 0x60, top_value)) return false;
    if (!read_value(base + 0x40, stack_last)) return false;
    if (!read_value(base + 0x38, ci)) return false;
    if (!read_value(base + 0x70, base_ci)) return false;
    if (!read_value(base + 0x78, gt)) return false;
    if (!read_value(base + 0x10, userdata)) return false;
    if (!global || !stack || !stack_base || !top_value || !stack_last || !ci || !base_ci || !gt || !userdata) return false;
    uint64_t mainthread = 0;
    if (!read_value(global + 0x70, mainthread)) return false;
    if (!mainthread || !readable(mainthread, 8)) return false;
    if (!(stack <= stack_base && stack_base <= top_value && top_value <= stack_last)) return false;
    uint64_t gc_threshold = 0, total_bytes = 0;
    if (!read_value(global + 0x00, gc_threshold)) return false;
    if (!read_value(global + 0x08, total_bytes)) return false;
    if (gc_threshold == 0 || total_bytes == 0) return false;
    return true;
}
// Strong identity check: L->userdata (RobloxExtraSpace) -> +0x18 Shared ->
// +0x28 ScriptContext must point back at this ScriptContext. Offsets per
// current executor research (RobloxExtraSpace::shared == 0x18,
// Shared::scriptContext == 0x28).
bool state_belongs_to_sc(lua_State* L, uint64_t script_context) {
    if (!L || !script_context) return false;
    const uint64_t base = reinterpret_cast<uint64_t>(L);
    // userdata offset and Shared::scriptContext offset vary by client
    // version across public dumps (0x10/0x78 userdata; 0x28/0x10 shared
    // scriptContext). Try the documented variants; the chain must end
    // exactly at this ScriptContext, so false positives are negligible.
    const uint32_t userdata_offsets[] = {0x10, 0x80, 0x78, 0x48, 0x28};
    const uint32_t shared_sc_offsets[] = {0x28, 0x10, 0x18, 0x20, 0x30};
    for (const uint32_t uoff : userdata_offsets) {
        uint64_t userdata = 0, shared = 0;
        if (!read_value(base + uoff, userdata) || !userdata) continue;
        if (!read_value(userdata + 0x18, shared) || !shared) continue;
        for (const uint32_t soff : shared_sc_offsets) {
            uint64_t owner = 0;
            if (read_value(shared + soff, owner) && owner == script_context) return true;
        }
    }
    return false;
}

// Standard-Luau header variant (tt at +8 instead of the vendored +1), in
// case a client update restructured lua_State's GC header.
bool header_is_thread_state_alt(uint64_t candidate) {
    uint32_t header = 0;
    if (read_value(candidate, header) && (header & 0xFF) == static_cast<uint32_t>(LUA_TTHREAD)) {
        return true;
    }
    uint16_t tt = 0;
    if (!read_value(candidate + 8, tt)) return false;
    return tt == static_cast<uint16_t>(LUA_TTHREAD);
}

// lfdyn-layout validation (their current lua_State/global_State offsets):
// tt@+0, status@+3, ci@0x08, stack_last@0x10, global@0x18, top@0x20,
// base@0x28, stack@0x30, gt@0x68, end_ci@0x70, base_ci@0x78,
// userdata@0x80; global.mainthread@+0x2E8 with byte0 == LUA_TTHREAD.
// Mirrors Scheduler::Helpers::ValidState from lfdyn/RobloxExecutor.
bool looks_like_lfdyn(lua_State* L, uint64_t script_context) {
    if (!L) return false;
    const uint64_t base = reinterpret_cast<uint64_t>(L);
    if (!readable(base, 0x88)) return false;
    uint8_t tt = 0, status = 0;
    if (!read_value(base, tt) || tt != LUA_TTHREAD) return false;
    if (!read_value(base + 3, status) || status > 6) return false;
    uint64_t global = 0, userdata = 0, gt = 0;
    uint64_t stack = 0, stack_last = 0, top = 0, stack_base = 0;
    uint64_t ci = 0, base_ci = 0, end_ci = 0;
    if (!read_value(base + 0x18, global) || !read_value(base + 0x80, userdata) ||
        !read_value(base + 0x68, gt) || !global || !userdata || !gt) return false;
    if (!read_value(base + 0x30, stack) || !read_value(base + 0x10, stack_last) ||
        !read_value(base + 0x20, top) || !read_value(base + 0x28, stack_base) ||
        !read_value(base + 0x08, ci) || !read_value(base + 0x78, base_ci) ||
        !read_value(base + 0x70, end_ci)) return false;
    if (!stack || stack_last < stack || stack_last - stack > 64ull * 1024 * 1024 ||
        stack_base < stack || top < stack_base || top > stack_last) return false;
    if (!base_ci || ci < base_ci || end_ci < ci || end_ci - base_ci > 16ull * 1024 * 1024 ||
        (ci - base_ci) % 48 != 0) return false;
    if (!state_belongs_to_sc(L, script_context)) return false;
    uint64_t mainthread = 0;
    if (!read_value(global + 0x2E8, mainthread) || !mainthread) return false;
    uint8_t main_tt = 0;
    return read_value(mainthread, main_tt) && main_tt == LUA_TTHREAD;
}

bool state_is_main_thread(lua_State* L) {
    uint64_t global = 0, mainthread = 0;
    if (!read_value(reinterpret_cast<uint64_t>(L) + 0x48, global) || !global) return false;
    if (!read_value(global + 0x70, mainthread)) return false;
    return mainthread == reinterpret_cast<uint64_t>(L);
}

lua_State* probe_state_pointer_slot(uint64_t base_addr, uint32_t field_off) {
    if (!field_off) return nullptr;
    uint64_t raw = 0;
    if (!read_value(base_addr + field_off, raw) || !raw) return nullptr;
    auto* candidate = reinterpret_cast<lua_State*>(raw);
    return looks_like_lua_state(candidate) ? candidate : nullptr;
}

lua_State* scan_for_lua_state(uint64_t script_context, const std::function<void()>& progress) {
    if (!script_context) return nullptr;
    if (g_config.sc_lua_state) {
        if (lua_State* s = probe_state_pointer_slot(script_context, g_config.sc_lua_state)) return s;
    }
    // One-level scan: state reachable from ScriptContext fields or one hop.
    // Bounded and read-only; avoids calling an unverified getter.
    // Work from bulk snapshots where possible: the previous per-qword
    // read_value loop issued a VirtualQuery for every field of every
    // candidate (hundreds of thousands per scan), so a single failed scan
    // took seconds and warmup burned its whole 60s deadline producing no
    // visible progress. Falls back to per-field reads when a block crosses
    // a region boundary.
    constexpr uint32_t kScanSpan = 0x2000;
    alignas(8) uint64_t sc_block[kScanSpan / sizeof(uint64_t)]{};
    const bool sc_bulk = read_block(script_context, sc_block, sizeof(sc_block));
    auto read_sc = [&](uint32_t off, uint64_t& value) -> bool {
        if (sc_bulk) {
            value = sc_block[off / sizeof(uint64_t)];
            return true;
        }
        return read_value(script_context + off, value);
    };
    for (uint32_t off = 0; off + sizeof(uint64_t) <= kScanSpan; off += 8) {
        if (g_shutdown.load()) return nullptr;
        uint64_t direct = 0;
        if (!read_sc(off, direct) || !direct) continue;
        auto* candidate = reinterpret_cast<lua_State*>(direct);
        if ((header_is_thread_state(direct) || header_is_thread_state_alt(direct)) &&
            (looks_like_lua_state(candidate) || looks_like_lfdyn(candidate, script_context))) return candidate;
    }
    // Encrypted-slot scan (how current executors find the state on newer
    // clients): the lua_State pointer inside ScriptContext is stored
    // obfuscated as two 32-bit halves keyed by the slot address (or the
    // ScriptContext base). Plain-pointer scans see only ciphertext and
    // find nothing — this decrypts each slot with the common ops and
    // validates the result as a thread of this ScriptContext.
    {
        constexpr uint32_t kDecryptSpan = 0x2000;
        bool reported_rejection = false;
        for (uint32_t off = 0; off + sizeof(uint64_t) <= kDecryptSpan; off += 8) {
            if (g_shutdown.load()) return nullptr;
            if ((off & 0x3FF) == 0 && progress) progress();
            uint64_t stored = 0;
            if (!read_sc(off, stored) || !stored) continue;
            const uint32_t e0 = static_cast<uint32_t>(stored);
            const uint32_t e1 = static_cast<uint32_t>(stored >> 32);
            const uint64_t keyings[3] = {script_context + off, script_context, off};
            for (int keying = 0; keying < 3; ++keying) {
                const uint64_t key_addr = keyings[keying];
                const uint32_t ka = static_cast<uint32_t>(key_addr);
                const uint32_t kb = static_cast<uint32_t>(key_addr >> 32);
                uint64_t plains[8];
                plains[0] = (static_cast<uint64_t>(e1 - kb) << 32) | (e0 - ka);
                plains[1] = (static_cast<uint64_t>(kb + e1) << 32) | (ka + e0);
                plains[2] = (static_cast<uint64_t>(kb ^ e1) << 32) | (ka ^ e0);
                plains[3] = (static_cast<uint64_t>(kb - e1) << 32) | (ka - e0);
                plains[4] = stored - key_addr;
                plains[5] = stored + key_addr;
                plains[6] = stored ^ key_addr;
                plains[7] = key_addr - stored;
                if (keying > 0) {
                    // Full-width variants only for slot keying (index 0);
                    // per-half ops already cover the other keyings.
                    for (int i = 4; i < 8; ++i) plains[i] = 0;
                }
                for (const uint64_t plain : plains) {
                    if (plain < 0x10000 || plain == script_context + off) continue;
                    if (!header_is_thread_state(plain) && !header_is_thread_state_alt(plain)) continue;
                    auto* candidate = reinterpret_cast<lua_State*>(plain);
                    const bool belongs = state_belongs_to_sc(candidate, script_context);
                    if ((looks_like_lua_state(candidate) && (belongs || state_is_main_thread(candidate))) ||
                        belongs || looks_like_lfdyn(candidate, script_context)) {
                        return candidate;
                    }
                    if (!reported_rejection) {
                        reported_rejection = true;
                        emit("status", "",
                             std::string("initializing: decrypt candidate rejected at slot +") +
                                 std::to_string(off));
                    }
                }
            }
        }
    }
    // XOR-low decode (public getter decompilation: LODWORD = stored_low ^
    // (uint32)slot, HIDWORD = stored_high ^ (uint32)slot — the low 32 bits
    // of the slot address key BOTH halves, unlike per-half keying above) and
    // the accessor-subobject variant (slot at holder+24, keyed by its own
    // address). Validated by header + shared identity like the scan above.
    {
        auto try_xorlow = [&](uint64_t slot_addr, uint64_t stored) -> lua_State* {
            const uint32_t key = static_cast<uint32_t>(slot_addr);
            const uint64_t plain =
                (static_cast<uint64_t>(static_cast<uint32_t>(stored >> 32) ^ key) << 32) |
                (static_cast<uint32_t>(stored) ^ key);
            if (plain < 0x10000 || plain == slot_addr) return nullptr;
            if (!header_is_thread_state(plain) && !header_is_thread_state_alt(plain)) return nullptr;
            auto* candidate = reinterpret_cast<lua_State*>(plain);
            if (state_belongs_to_sc(candidate, script_context)) return candidate;
            return nullptr;
        };
        for (uint32_t off = 0; off + sizeof(uint64_t) <= 0x2000; off += 8) {
            if (g_shutdown.load()) return nullptr;
            uint64_t stored = 0;
            if (!read_sc(off, stored) || !stored) continue;
            if (lua_State* found = try_xorlow(script_context + off, stored)) return found;
        }
        // Accessor subobjects referenced from SC fields: encrypted slot at +24.
        for (uint32_t off = 0; off + sizeof(uint64_t) <= kScanSpan; off += 8) {
            uint64_t holder = 0;
            if (!read_sc(off, holder) || !holder || holder == script_context) continue;
            if (holder < 0x10000000000ull || holder >= 0x30000000000ull) continue;
            uint64_t stored = 0;
            if (!read_value(holder + 24, stored) || !stored) continue;
            if (lua_State* found = try_xorlow(holder + 24, stored)) return found;
        }
    }
    // NOTE: the former one-hop brute-force scan (every holder x 0x800
    // inner fields) was REMOVED (protocol §5 bottleneck elimination):
    // it never succeeded on 0.750, takes tens of seconds, and the warmup
    // thread is reliably terminated during it (dialog freezes at the
    // last heartbeat with no error). Discovery now relies on the
    // deterministic paths above (profile slot, decrypt/xor-low scans,
    // signature getter); if none validate, warmup retries fast attempts
    // and fails cleanly at its deadline instead of wedging silently.
    (void)progress;
    return nullptr;
}

uint64_t find_script_context_via_fake_datamodel() {
    if (!g_config.fake_datamodel || !g_config.real_datamodel || !g_config.dm_children_container) return 0;
    uint64_t fake = 0;
    if (!read_value(g_config.target_base + g_config.fake_datamodel, fake) || !fake) return 0;
    uint64_t dm = 0;
    if (!read_value(fake + g_config.real_datamodel, dm) || !dm) return 0;
    uint64_t container = 0;
    if (!read_value(dm + g_config.dm_children_container, container) || !container) return 0;
    uint64_t begin = 0, end = 0;
    if (!read_value(container, begin) || !read_value(container + sizeof(uint64_t), end)) return 0;
    if (!begin || end <= begin || (end - begin) % sizeof(uint64_t) != 0) return 0;
    // Container entries are 16 bytes (ptr + tag/flags in some builds); the
    // children vector itself is (begin,end) of 16-byte entries when the span
    // is a multiple of 16, otherwise 8-byte entries. Try 16 first, then 8.
    const uint64_t span = end - begin;
    const uint64_t strides[2] = {16, 8};
    for (uint64_t stride : strides) {
        if (span % stride != 0) continue;
        const uint64_t count = span / stride;
        if (!count || count > 8192) continue;
        for (uint64_t i = 0; i < count; ++i) {
            uint64_t child = 0;
            if (!read_value(begin + i * stride, child) || !child) continue;
            if (instance_class_name(child) == "ScriptContext") return child;
        }
    }
    return 0;
}

// SEH-guarded call into the client getter (see seh_getter.cpp for why the
// __try body lives in its own TU compiled /EHs-c-).
extern "C" lua_State* exeki_call_get_lua_state_guarded(uint64_t getter_addr, uint64_t script_context, bool* faulted);

lua_State* call_get_lua_state_guarded(uint64_t script_context) {
    if (!g_config.get_lua_state) return nullptr;
    bool faulted = false;
    lua_State* state = exeki_call_get_lua_state_guarded(g_config.get_lua_state, script_context, &faulted);
    if (faulted) return nullptr;
    return looks_like_lua_state(state) ? state : nullptr;
}
uint64_t find_script_context() {
    if (g_config.task_scheduler && g_config.jobs_begin && g_config.jobs_end &&
        g_config.whjs_vtable && g_config.job_script_context) {
        uint64_t scheduler = 0;
        if (read_value(g_config.task_scheduler, scheduler) && scheduler) {
            uint64_t begin = 0;
            uint64_t end = 0;
            if (read_value(scheduler + g_config.jobs_begin, begin) &&
                read_value(scheduler + g_config.jobs_end, end) &&
                begin && end > begin) {
                const uint64_t span = end - begin;
                if (span % sizeof(uint64_t) == 0) {
                    const uint64_t count = span / sizeof(uint64_t);
                    if (count && count <= 8192) {
                        for (uint64_t index = 0; index < count; ++index) {
                            uint64_t job = 0;
                            if (!read_value(begin + index * sizeof(uint64_t), job) || !job) continue;
                            uint64_t vtable = 0;
                            if (!read_value(job, vtable)) continue;
                            if (vtable != g_config.target_base + g_config.whjs_vtable) continue;

                            uint64_t script_context = 0;
                            if (!read_value(job + g_config.job_script_context, script_context) || !script_context) continue;
                            if (!readable(script_context, 0x1000)) continue;
                            return script_context;
                        }
                    }
                }
            }
        }
    }
    // Fallback that survives scheduler/job layout changes across updates.
    return find_script_context_via_fake_datamodel();
}
// Locate the client ScriptContext::getGlobalState getter by byte
// signature in the target image's .text, then call it through the
// VEH-guarded wrapper and keep only a result that provably belongs to
// this ScriptContext. Patterns are the public client/Studio signatures
// for the same function (zzhub patterns dump; RbxStu). This runs before
// any brute-force scan: when it hits, discovery is O(1) and fast.
struct SigPattern {
    std::vector<uint8_t> bytes;
    std::vector<bool> mask;  // true = byte must match
};

SigPattern parse_sig_pattern(const char* text) {
    SigPattern pat;
    const char* cursor = text;
    while (*cursor) {
        while (*cursor == ' ') ++cursor;
        if (!*cursor) break;
        char token[8]{};
        int len = 0;
        while (cursor[len] && cursor[len] != ' ' && len < 7) {
            token[len] = cursor[len];
            ++len;
        }
        token[len] = '\0';
        cursor += len;
        if (token[0] == '?' && token[1] == '\0') {
            pat.bytes.push_back(0);
            pat.mask.push_back(false);
        } else if (token[0] == '?' && token[1] == '?' && token[2] == '\0') {
            pat.bytes.push_back(0);
            pat.mask.push_back(false);
        } else {
            auto hexval = [](char c) -> uint8_t {
                if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
                return static_cast<uint8_t>((c | 32) - 'a' + 10);
            };
            pat.bytes.push_back(static_cast<uint8_t>(hexval(token[0]) * 16 + hexval(token[1])));
            pat.mask.push_back(true);
        }
    }
    return pat;
}

bool sig_matches(const uint8_t* data, const SigPattern& pat) {
    for (size_t i = 0; i < pat.bytes.size(); ++i) {
        if (pat.mask[i] && data[i] != pat.bytes[i]) return false;
    }
    return true;
}

lua_State* try_signature_getters(uint64_t script_context, const std::function<void()>& progress) {
    static bool reported_rejection = false;
    const uint64_t base = g_config.target_base;
    if (!base) return nullptr;
    if (g_sigscan_tried) {
        for (const uint64_t fn : g_sigscan_hits) {
            if (g_shutdown.load()) return nullptr;
            bool faulted = false;
            lua_State* st = exeki_call_get_lua_state_guarded(fn, script_context, &faulted);
            if (faulted || !st) continue;
            if (state_belongs_to_sc(st, script_context)) return st;
            if (!reported_rejection) {
                reported_rejection = true;
                emit("status", "",
                     std::string("initializing: signature getter candidate rejected at RVA ") +
                         std::to_string(fn - base));
            }
        }
        return nullptr;
    }
    g_sigscan_tried = true;
    uint32_t e_lfanew = 0;
    if (!read_value(base + 0x3C, e_lfanew)) return nullptr;
    const uint64_t nt = base + e_lfanew;
    uint32_t sig = 0;
    uint16_t nsec = 0, opt_size = 0;
    if (!read_value(nt, sig) || sig != 0x4550 || !read_value(nt + 6, nsec) ||
        !read_value(nt + 20, opt_size)) return nullptr;
    uint64_t text_addr = 0, text_size = 0;
    const uint64_t sections = nt + 24 + opt_size;
    for (uint16_t i = 0; i < nsec; ++i) {
        const uint64_t sec = sections + i * 40;
        char name[9]{};
        if (!read_block(sec, name, 8)) continue;
        if (std::memcmp(name, ".text\0\0\0", 8) != 0) continue;
        uint32_t vsize = 0, vaddr = 0;
        if (!read_value(sec + 8, vsize) || !read_value(sec + 12, vaddr)) continue;
        text_addr = base + vaddr;
        text_size = vsize;
        break;
    }
    if (!text_addr || !text_size) return nullptr;
    const SigPattern patterns[2] = {
        parse_sig_pattern(
            "48 83 EC ?? 48 85 C9 CC CC E8 ?? ?? ?? ?? 48 8B 40 ?? 48 8B 40 ?? 48 83 C4 ?? C3 33 C0 "
            "48 8B 40 ?? 48 8B 40 ?? 48 83 C4 ?? C3 CC CC CC CC CC CC 40 53"),
        parse_sig_pattern(
            "48 89 5C 24 ?? 48 89 74 24 ?? 57 48 83 EC 20 49 8B F8 48 8B F2 48 8B D9 8B 81 ?? ?? ?? ?? "
            "90 83 F8 03 7C ?? 48 8D ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ??"),
    };
    std::vector<uint8_t> buffer(64 * 1024 + 256);
    std::vector<uint64_t>& hits = g_sigscan_hits;
    hits.clear();
    for (const SigPattern& pat : patterns) {
        if (pat.bytes.size() < 8) continue;
        uint64_t done = 0;
        uint32_t chunk_index = 0;
        while (done < text_size) {
            if (g_shutdown.load()) return nullptr;
            if ((++chunk_index & 15) == 0) {
                std::this_thread::yield();
                if (progress) progress();
            }
            const size_t want = static_cast<size_t>(std::min<uint64_t>(64 * 1024, text_size - done));
            const uint64_t chunk_addr = text_addr + done;
            bool filled = read_block(chunk_addr, buffer.data(), want);
            if (!filled) {
                // Page-wise fallback: zero-fill unreadable pages (masked
                // compare cannot false-match across them in practice).
                std::memset(buffer.data(), 0, want);
                for (size_t page = 0; page < want; page += 0x1000) {
                    const size_t page_len = std::min<size_t>(0x1000, want - page);
                    read_block(chunk_addr + page, buffer.data() + page, page_len);
                }
                filled = true;
            }
            if (filled && want >= pat.bytes.size()) {
                for (size_t i = 0; i + pat.bytes.size() <= want; ++i) {
                    if (buffer[i] == pat.bytes[0] && sig_matches(buffer.data() + i, pat)) {
                        hits.push_back(chunk_addr + i);
                        if (hits.size() >= 16) break;
                    }
                }
            }
            if (hits.size() >= 16) break;
            done += want;
        }
        if (!hits.empty()) break;  // first pattern with hits wins
    }
    for (const uint64_t fn : hits) {
        if (g_shutdown.load()) return nullptr;
        bool faulted = false;
        lua_State* st = exeki_call_get_lua_state_guarded(fn, script_context, &faulted);
        if (faulted || !st) continue;
        if (state_belongs_to_sc(st, script_context)) return st;
        if (!reported_rejection) {
            reported_rejection = true;
            emit("status", "",
                 std::string("initializing: signature getter candidate rejected at RVA ") +
                     std::to_string(fn - base));
        }
    }
    return nullptr;
}

lua_State* find_lua_state(uint64_t script_context, const std::function<void()>& progress) {
    if (!script_context) return nullptr;

    // 0) Signature-located client getter (guarded call, identity-validated).
    if (lua_State* via_signature = try_signature_getters(script_context, progress)) return via_signature;

    // 1) Read-only scan first (no client call). Rejects false positives via
    //    strict lua_State + global->mainthread identity validation.
    if (lua_State* scanned = scan_for_lua_state(script_context, progress)) return scanned;

    // 2) Client getter, guarded. Only attempted when the profile supplies a
    //    nonzero RVA; SEH contains faults from stale RVAs.
    if (g_config.require_bypass && readable(script_context + g_config.require_bypass, 1)) {
        *reinterpret_cast<volatile uint8_t*>(script_context + g_config.require_bypass) = 1;
    }
    lua_State* state = call_get_lua_state_guarded(script_context);
    return state;
}

static std::wstring widen_utf8(const std::string& value) {
    if (value.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                           static_cast<int>(value.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), wide.data(), needed);
    return wide;
}

struct HttpGetResult {
    bool ok = false;
    std::string body;
    std::string error;
};

static HttpGetResult http_get(const std::string& url_utf8, size_t max_bytes) {
    HttpGetResult out;
    const std::wstring url = widen_utf8(url_utf8);
    if (url.empty()) {
        out.error = "HttpGet: URL must be valid UTF-8";
        return out;
    }

    HMODULE winhttp = GetModuleHandleW(L"winhttp.dll");
    if (!winhttp) winhttp = LoadLibraryW(L"winhttp.dll");
    if (!winhttp) {
        out.error = "HttpGet: winhttp.dll is unavailable";
        return out;
    }

    using FnOpen = HINTERNET(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
    using FnCrackUrl = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPURL_COMPONENTS);
    using FnConnect = HINTERNET(WINAPI*)(HINTERNET, LPCWSTR, INTERNET_PORT, DWORD);
    using FnOpenRequest = HINTERNET(WINAPI*)(HINTERNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR*, DWORD);
    using FnSetOption = BOOL(WINAPI*)(HINTERNET, DWORD, LPVOID, DWORD);
    using FnSetTimeouts = BOOL(WINAPI*)(HINTERNET, int, int, int, int);
    using FnSendRequest = BOOL(WINAPI*)(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
    using FnReceiveResponse = BOOL(WINAPI*)(HINTERNET, LPVOID);
    using FnQueryHeaders = BOOL(WINAPI*)(HINTERNET, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
    using FnQueryDataAvailable = BOOL(WINAPI*)(HINTERNET, LPDWORD);
    using FnReadData = BOOL(WINAPI*)(HINTERNET, LPVOID, DWORD, LPDWORD);
    using FnCloseHandle = BOOL(WINAPI*)(HINTERNET);

    auto pOpen = reinterpret_cast<FnOpen>(GetProcAddress(winhttp, "WinHttpOpen"));
    auto pCrackUrl = reinterpret_cast<FnCrackUrl>(GetProcAddress(winhttp, "WinHttpCrackUrl"));
    auto pConnect = reinterpret_cast<FnConnect>(GetProcAddress(winhttp, "WinHttpConnect"));
    auto pOpenRequest = reinterpret_cast<FnOpenRequest>(GetProcAddress(winhttp, "WinHttpOpenRequest"));
    auto pSetOption = reinterpret_cast<FnSetOption>(GetProcAddress(winhttp, "WinHttpSetOption"));
    auto pSetTimeouts = reinterpret_cast<FnSetTimeouts>(GetProcAddress(winhttp, "WinHttpSetTimeouts"));
    auto pSendRequest = reinterpret_cast<FnSendRequest>(GetProcAddress(winhttp, "WinHttpSendRequest"));
    auto pReceiveResponse = reinterpret_cast<FnReceiveResponse>(GetProcAddress(winhttp, "WinHttpReceiveResponse"));
    auto pQueryHeaders = reinterpret_cast<FnQueryHeaders>(GetProcAddress(winhttp, "WinHttpQueryHeaders"));
    auto pQueryDataAvailable = reinterpret_cast<FnQueryDataAvailable>(GetProcAddress(winhttp, "WinHttpQueryDataAvailable"));
    auto pReadData = reinterpret_cast<FnReadData>(GetProcAddress(winhttp, "WinHttpReadData"));
    auto pCloseHandle = reinterpret_cast<FnCloseHandle>(GetProcAddress(winhttp, "WinHttpCloseHandle"));
    if (!pOpen || !pCrackUrl || !pConnect || !pOpenRequest || !pSetOption || !pSetTimeouts ||
        !pSendRequest || !pReceiveResponse || !pQueryHeaders || !pQueryDataAvailable || !pReadData || !pCloseHandle) {
        out.error = "HttpGet: WinHTTP exports are unavailable";
        return out;
    }

    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!pCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &parts)) {
        out.error = "HttpGet: invalid URL";
        return out;
    }

    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    const std::wstring extra(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    path += extra;
    if (path.empty()) path = L"/";

    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    if (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS) {
        out.error = "HttpGet: only http/https URLs are supported";
        return out;
    }

    const HINTERNET session = pOpen(L"Exeki/1.0",
                                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS,
                                    0);
    if (!session) {
        out.error = "HttpGet: WinHttpOpen failed";
        return out;
    }
    pSetTimeouts(session, 10000, 10000, 10000, 15000);

    const HINTERNET conn = pConnect(session, host.c_str(), parts.nPort, 0);
    if (!conn) {
        pCloseHandle(session);
        out.error = "HttpGet: connection failed";
        return out;
    }

    const DWORD flags = secure ? WINHTTP_FLAG_SECURE : 0;
    const HINTERNET req = pOpenRequest(conn, L"GET", path.c_str(), nullptr,
                                       WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       flags);
    if (!req) {
        pCloseHandle(conn);
        pCloseHandle(session);
        out.error = "HttpGet: could not create request";
        return out;
    }

    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    pSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy, sizeof(redirect_policy));

    BOOL ok = pSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) ok = pReceiveResponse(req, nullptr);
    if (!ok) {
        const DWORD err = GetLastError();
        pCloseHandle(req);
        pCloseHandle(conn);
        pCloseHandle(session);
        out.error = "HttpGet: request failed (WinHTTP " + std::to_string(err) + ")";
        return out;
    }

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    pQueryHeaders(req,
                  WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                  WINHTTP_HEADER_NAME_BY_INDEX,
                  &status,
                  &status_size,
                  WINHTTP_NO_HEADER_INDEX);

    std::string body;
    for (;;) {
        DWORD available = 0;
        if (!pQueryDataAvailable(req, &available)) {
            pCloseHandle(req);
            pCloseHandle(conn);
            pCloseHandle(session);
            out.error = "HttpGet: failed reading response";
            return out;
        }
        if (available == 0) break;
        if (body.size() + static_cast<size_t>(available) > max_bytes) {
            pCloseHandle(req);
            pCloseHandle(conn);
            pCloseHandle(session);
            out.error = "HttpGet: response exceeded " + std::to_string(max_bytes) + " byte limit";
            return out;
        }
        const size_t offset = body.size();
        body.resize(offset + available);
        DWORD read = 0;
        if (!pReadData(req, body.data() + offset, available, &read)) {
            pCloseHandle(req);
            pCloseHandle(conn);
            pCloseHandle(session);
            out.error = "HttpGet: failed reading response body";
            return out;
        }
        body.resize(offset + read);
    }

    pCloseHandle(req);
    pCloseHandle(conn);
    pCloseHandle(session);

    if (status >= 400) {
        out.error = "HttpGet: HTTP " + std::to_string(status);
        return out;
    }

    out.ok = true;
    out.body = std::move(body);
    return out;
}

int l_httpget(lua_State* L) {
    // Accept both HttpGet(url) and game:HttpGet(url) (self, url).
    int arg = 1;
    if (lua_gettop(L) >= 2 && lua_type(L, 1) != LUA_TSTRING) {
        arg = 2;
    }
    size_t len = 0;
    const char* url_c = luaL_checklstring(L, arg, &len);
    const std::string url(url_c, len);

    const HttpGetResult result = http_get(url, 4 * 1024 * 1024);
    if (!result.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, result.error.data(), result.error.size());
        return 2;
    }

    lua_pushlstring(L, result.body.data(), result.body.size());
    return 1;
}

int l_loadstring(lua_State* L) {
    size_t length = 0;
    const char* source = luaL_checklstring(L, 1, &length);
    const char* chunkname = luaL_optstring(L, 2, "=loadstring");

    std::string bytecode;
    try {
        bytecode = compile_chunk(std::string(source, length));
    } catch (const std::exception& ex) {
        lua_pushnil(L);
        lua_pushfstring(L, "loadstring: %s", ex.what());
        return 2;
    } catch (...) {
        lua_pushnil(L);
        lua_pushstring(L, "loadstring: compile failed");
        return 2;
    }

    const int load_status = luau_load(L, chunkname, bytecode.data(), bytecode.size(), 0);
    if (load_status != LUA_OK) {
        lua_pushnil(L);
        lua_insert(L, -2);  // [nil, errmsg]
        return 2;
    }

    Closure* closure = clvalue(L->top - 1);
    if (closure && closure->l.p) {
        set_proto_capabilities(closure->l.p);
    }
    return 1;
}

bool install_run_globals(lua_State* T, const std::shared_ptr<RunState>& state) {
    set_global(T, "print", l_print, &state->id);
    set_global(T, "warn", l_warn, &state->id);
    set_global(T, "__exeki_error", l_error, &state->id);
    set_global(T, "__exeki_done", l_done, &state->id);
    set_global(T, "loadstring", l_loadstring, nullptr);
    set_global(T, "load", l_loadstring, nullptr);
    set_global(T, "HttpGet", l_httpget, nullptr);
    set_global(T, "httpget", l_httpget, nullptr);
    return true;
}

void fail_run(const std::shared_ptr<RunState>& state, const std::string& kind, const std::string& text) {
    if (!state) return;
    emit_run(state, kind, text, true);
    emit_run(state, state->cancelled.load() ? "stopped" : "completed", "", true);
    finish_run(state);
}

int l_pump(lua_State* L) {
    (void)L;
    if (g_shutdown.load()) return 0;

    std::shared_ptr<RunState> state;
    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        if (g_queue.empty()) return 0;
        state = g_queue.front();
        g_queue.pop_front();
    }
    if (!state) return 0;

    if (state->cancelled.load()) {
        fail_run(state, "stopped", "Run cancelled.");
        return 0;
    }
    if (!g_root) {
        fail_run(state, "error", "The Roblox Lua state is unavailable.");
        return 0;
    }

    try {
        const std::string bytecode = compile_chunk(wrap_source(state->source));
        state->source.clear();
        state->source.shrink_to_fit();

        const int original_top = lua_gettop(g_root);
        lua_State* T = lua_newthread(g_root);
        if (!T) {
            fail_run(state, "error", "Roblox refused to create a Lua execution thread.");
            return 0;
        }

        int reference = LUA_REFNIL;
        if (!anchor_thread(g_root, reference)) {
            lua_settop(g_root, original_top);
            fail_run(state, "error", "Could not anchor the Lua execution thread.");
            return 0;
        }

        std::string thread_error;
        if (!configure_extra_space(g_root, T, thread_error)) {
            lua_settop(g_root, original_top);
            fail_run(state, "error", thread_error);
            return 0;
        }

        set_thread_capabilities(T);
        luaL_sandboxthread(T);
        install_run_globals(T, state);

        const int load_status = luau_load(T, "=exeki", bytecode.data(), bytecode.size(), 0);
        lua_settop(g_root, original_top);
        if (load_status != LUA_OK) {
            const char* value = lua_tostring(T, -1);
            const std::string message = value ? value : "Luau rejected the compiled chunk.";
            lua_pop(T, 1);
            fail_run(state, "compile_error", message);
            return 0;
        }

        Closure* closure = clvalue(T->top - 1);
        if (!closure || !closure->l.p) {
            lua_pop(T, 1);
            fail_run(state, "error", "Luau produced an invalid closure.");
            return 0;
        }
        set_proto_capabilities(closure->l.p);

        std::string schedule_error;
        if (!schedule_closure(T, "defer", schedule_error)) {
            fail_run(state, "error", schedule_error);
            return 0;
        }
    } catch (const std::exception& exception) {
        fail_run(state, "error", std::string("Exeki host failure: ") + exception.what());
    } catch (...) {
        fail_run(state, "error", "Exeki host failure while scheduling the chunk.");
    }
    return 0;
}

bool schedule_pump(lua_State* L, std::string& error) {
    static const char* pump_source =
        "task.spawn(function()\n"
        "    while true do\n"
        "        local ok, err = pcall(__exeki_pump)\n"
        "        if not ok then __exeki_status('pump error: ' .. tostring(err)) end\n"
        "        task.wait(0.05)\n"
        "    end\n"
        "end)\n";

    const int original_top = lua_gettop(L);
    lua_State* T = lua_newthread(L);
    if (!T) {
        error = "Roblox refused to create the scheduler thread.";
        return false;
    }

    int reference = LUA_REFNIL;
    if (!anchor_thread(L, reference)) {
        lua_settop(L, original_top);
        error = "Could not anchor the scheduler thread.";
        return false;
    }

    if (!configure_extra_space(L, T, error)) {
        lua_settop(L, original_top);
        return false;
    }
    set_thread_capabilities(T);
    luaL_sandboxthread(T);

    set_global(T, "__exeki_pump", l_pump, nullptr);
    set_global(T, "__exeki_status", l_status, nullptr);

    const std::string bytecode = compile_chunk(pump_source);
    const int load_status = luau_load(T, "=exeki-boot", bytecode.data(), bytecode.size(), 0);
    lua_settop(L, original_top);
    if (load_status != LUA_OK) {
        const char* value = lua_tostring(T, -1);
        error = value ? value : "Luau rejected the scheduler chunk.";
        lua_pop(T, 1);
        return false;
    }

    Closure* closure = clvalue(T->top - 1);
    if (!closure || !closure->l.p) {
        lua_pop(T, 1);
        error = "Luau produced an invalid scheduler closure.";
        return false;
    }
    set_proto_capabilities(closure->l.p);

    if (!schedule_closure(T, "spawn", error)) return false;
    return true;
}

void warmup_loop() {
    using clock = std::chrono::steady_clock;
    const clock::time_point deadline = clock::now() + std::chrono::seconds(60);

    const clock::time_point started_at = clock::now();
    clock::time_point last_heartbeat = started_at;
    int attempt = 0;
    emit("status", "", "initializing: locating ScriptContext/Lua state...");
    // Progress callback invoked from inside the scan (and at attempt start)
    // so the dialog keeps updating during a long scan instead of sitting on
    // the initial message until the attempt finishes — or the thread dies.
    auto report_progress = [&]() {
        const clock::time_point now = clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(now - last_heartbeat).count() < 2) return;
        last_heartbeat = now;
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::seconds>(now - started_at).count();
        emit("status", "",
             std::string("initializing: found ScriptContext, locating Lua state (attempt ") +
                 std::to_string(attempt) + ", " + std::to_string(elapsed) + "s)...");
    };
    while (!g_shutdown.load()) {
        ++attempt;
        const uint64_t script_context = find_script_context();
        if (script_context) {
            report_progress();
            lua_State* state = find_lua_state(script_context, report_progress);
            if (state) {
                emit("status", "", "initializing: scheduling Lua pump...");

                g_root = state;
                std::string error;
                if (schedule_pump(state, error)) {
                    g_ready.store(true);
                    emit("status", "", "ready");
                    return;
                }
                g_root = nullptr;
                emit("status", "", std::string("error: ") + error);
                return;
            }
        }

        const clock::time_point now = clock::now();
        // Heartbeat at least every 2s: a failed scan iteration can take
        // seconds, and with status emits throttled to once the dialog sat
        // on a static message for the full deadline, looking frozen.
        if (std::chrono::duration_cast<std::chrono::seconds>(now - last_heartbeat).count() >= 2) {
            last_heartbeat = now;
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::seconds>(now - started_at).count();
            emit("status", "",
                 std::string("initializing: ") +
                     (script_context ? "found ScriptContext, locating Lua state"
                                     : "waiting for ScriptContext (join a game if needed)") +
                     " (attempt " + std::to_string(attempt) + ", " + std::to_string(elapsed) + "s)...");
        }
        if (now >= deadline) {
            emit("status", "",
                 "error: could not locate the Roblox Lua state. Join a game and attach again.");
            return;
        }
        for (int tick = 0; tick < 20 && !g_shutdown.load(); ++tick) {
            Sleep(50);
        }
    }
}

}  // namespace

bool HostInitialize(const LaunchArgs& args, std::shared_ptr<Pipe> pipe, HostEmitter emitter, std::string& error) {
    if (g_warmup_started) {
        error = "The executor host is already initialized.";
        return false;
    }

    g_config.target_base = args.target_base;
    g_config.nil_object = args.target_base + args.offset_nilobject;
    g_config.dummy_node = args.target_base + args.offset_dummynode;
    g_config.opcode_table = args.target_base + args.offset_opcode_table;
    g_config.get_lua_state = args.target_base + args.offset_get_lua_state;
    g_config.whjs_vtable = args.target_base + args.offset_whjs_vtable;
    g_config.task_scheduler = args.target_base + args.offset_task_scheduler;
    g_config.luau_execute = args.target_base + args.offset_luau_execute;
    g_config.jobs_begin = args.offset_jobs_begin;
    g_config.jobs_end = args.offset_jobs_end;
    g_config.require_bypass = args.offset_require_bypass;
    g_config.job_script_context = args.offset_job_script_context;
    g_config.fake_datamodel = args.offset_fake_datamodel;
    g_config.real_datamodel = args.offset_real_datamodel;
    g_config.dm_children_container = args.offset_dm_children_container;
    g_config.sc_lua_state = args.offset_sc_lua_state;

    if (!validate_profile(error)) return false;

    ExekiLuau::SetRuntimeOffsets(g_config.nil_object, g_config.dummy_node, g_config.opcode_table,
                                 g_config.luau_execute);

    g_pipe = std::move(pipe);
    g_emitter = std::move(emitter);
    g_ready.store(false);
    g_shutdown.store(false);

    // Warmup is scheduled by the caller on a separate timer-queue worker
    // (see HostRunWarmup). Running it inline here blocked the pipe service
    // loop for up to 60s, so a detach click during attach was never read
    // and the host appeared frozen mid-attach.
    g_sigscan_tried = false;
    g_sigscan_hits.clear();
    g_warmup_started = true;
    return true;
}

void HostRunWarmup() {
    if (g_shutdown.load()) return;
    warmup_loop();
}

void HostShutdown() {
    g_shutdown.store(true);
    g_ready.store(false);
    // Warmup ran inline during HostInitialize; nothing to join.
    std::lock_guard<std::mutex> lock(g_state_mutex);
    for (const auto& entry : g_runs) {
        if (entry.second) entry.second->cancelled.store(true);
    }
    g_queue.clear();
    g_runs.clear();
}

bool HostReady() {
    return g_ready.load();
}

bool HostEnqueue(const std::string& run_id, const std::string& source, std::string& error) {
    if (!g_ready.load()) {
        error = "Exeki is still locating the Roblox Lua state.";
        return false;
    }
    if (run_id.empty() || run_id.size() > 128) {
        error = "The run identifier is invalid.";
        return false;
    }
    if (source.size() > kMaxSource) {
        error = "Script source is limited to 1 MiB.";
        return false;
    }

    auto state = std::make_shared<RunState>();
    state->id = run_id;
    state->source = source;

    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        if (g_queue.size() >= kMaxPending) {
            error = "The executor queue is full.";
            return false;
        }
        if (g_runs.find(run_id) != g_runs.end()) {
            error = "That run identifier is already active.";
            return false;
        }
        g_runs.emplace(run_id, state);
        g_queue.push_back(std::move(state));
    }
    return true;
}

void HostCancel(const std::string& run_id) {
    const std::shared_ptr<RunState> state = find_run(run_id);
    if (state) state->cancelled.store(true);
}

}  // namespace exeki
