#include "luau_host.h"

#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <limits>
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
#include "lfunc.h"
#include "lgc.h"  // setclvalue -> checkliveness -> isdead (S8.32 build fix)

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
constexpr size_t kExtraSpaceSize = 0xC0;  // 0750 ExtraSpace pool stride (census PID 9656); was 0xB0 (0.749)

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
    std::string bytecode;  // compiled at enqueue time (service thread)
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
        // S8.28: the profile OpcodeLookupTable (RVA 0x692C940) does NOT
        // describe this client's dispatch -- 0/14 recovered mappings
        // matched it under the old slot=opcode*227 formula, and no
        // byte table satisfying the confirmed mappings exists anywhere
        // in the client image (256MB scan). The mapping below was
        // recovered directly from the 0.750 client execute dispatch
        // tables (stored-5 -> class -> handler) + handler semantics.
        // Unmapped opcodes pass through unchanged; executing one under
        // the client VM hits its fail-fast default (int 0x29), so only
        // mapped opcodes are safe in client-executed chunks. Extend
        // this table as further handlers are identified.
        for (size_t index = 0; index < count;) {
            const uint8_t opcode = LUAU_INSN_OP(data[index]);
            uint8_t stored = opcode;
            switch (opcode) {
            case LOP_LOADNIL: stored = 183; break;
            case LOP_LOADB: stored = 169; break;
            case LOP_LOADN: stored = 164; break;
            case LOP_MOVE: stored = 24; break;
            // S8.35 handler-semantics corrections (live disasm + proto
            // ground truth, Dec 15): 7=binopK, 8=FASTCALL, 95!=NEWCLOSURE,
            // 206=LOADK (not JUMP), JUMPIF/JUMPIFNOT mirror pair was swapped.
            case LOP_GETGLOBAL: stored = 242; break;  // wide: [242,A,0,C=cache0]+aux kidx
            case LOP_SETGLOBAL: stored = 210; break;  // wide sibling of 242
            case LOP_CALL: stored = 163; break;       // 1-word CALL (B=0 -> top nargs)
            case LOP_RETURN: stored = 16; break;
            case LOP_LOADK: stored = 206; break;
            case LOP_GETIMPORT: stored = 57; break;   // S8.36: compiler emits GETIMPORT (not GETGLOBAL) for globals; was identity 12 = client fail-fast default -> silent death at first insn
            case LOP_JUMP: stored = 181; break;       // unconditional sD jump
            case LOP_JUMPBACK: stored = 181; break;   // S8.36: client has no s16 loopback handler; stored5 is JUMPX (s24 sar8). 4247-proto scan: zero op5 loopbacks in either encoding.
            case LOP_JUMPX: stored = 5; break;        // s24 E-field jump (sar8 handler)
            case LOP_JUMPIF: stored = 64; break;      // jumps when truthy
            case LOP_JUMPIFNOT: stored = 220; break;  // jumps when falsy
            case LOP_SUB: stored = 15; break;
            case LOP_MULK: stored = 25; break;
            case LOP_DIVK: stored = 59; break;        // div-by-K pattern confirmed
            case LOP_GETTABLEKS: stored = 126; break;
            case LOP_LOADKX: stored = 250; break;
            case LOP_NEWCLOSURE: stored = 179; break; // proto-idx + closure alloc + upval loop
            case LOP_PREPVARARGS: stored = 200; break;  // S8.32: live-proto ground truth (only vararg proto starts with 200)
            default: break;
            }
            data[index] = (data[index] & ~0xFFu) | stored;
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
    // S8.37: opt level 0 so globals compile to GETGLOBAL (client 242,
    // env hash probe, C=compile-time hash byte) instead of GETIMPORT.
    // GETIMPORT relies on load-time import resolution into k[B]
    // (resolveImportSafe safeenv branch); with our thread env that
    // leaves k[B]=nil and the client slow-path resolver dies
    // silently before the first host call (pid 19068, build 7ba1cf3:
    // stream correct, still fail-fast after invoke-call). Opt 0 also
    // avoids FASTCALL emission for user scripts (unmapped -> fail-fast).
    options.optimizationLevel = 0;
    options.mutableGlobals = mutable_globals;
    options.vectorLib = "Vector3";
    options.vectorCtor = "new";
    options.vectorType = "Vector3";

    RuntimeEncoder encoder;
    return Luau::compile(source, options, {}, &encoder);
}

// Read-only table hash-node scan by key CONTENT. This avoids assuming client
// and vendored TString pointers match while never mutating client hash data.
//
// Node layout (vendored LuaNode, census-verified on 0.750): val TValue at
// +0 (value word at +0, tag int at +12), key TKey at +16 (value word at
// +16, packed tt/next word at +28). TKey packs `tt : 4` in the LOW bits of
// the +28 word and `next : 28` above it (lobject.h), so the key tag MUST
// be masked with & 0xF. Comparing the raw byte at +28 (the previous code)
// additionally required (next & 0xF) == 0 and could silently skip a
// present key whose hash-chain offset low nibble is nonzero.
struct RawField {
    TValue value{};
    uint32_t value_tag = 0;
    uint64_t node_addr = 0;
    uint64_t key_addr = 0;
};

bool raw_decode_node(uint64_t node, uint64_t& key_word, uint32_t& key_tag, uint32_t& value_tag,
                     uint64_t value_words[2]) {
    uint32_t key_tt_word = 0;
    if (!read_value(node + 16, key_word) || !read_value(node + 28, key_tt_word) ||
        !read_value(node + 12, value_tag) || !read_block(node, value_words, sizeof(uint64_t) * 2)) {
        return false;
    }
    key_tag = key_tt_word & 0xFu;
    return true;
}

bool raw_table_nodes(LuaTable* table, uint64_t& nodes_addr, size_t& count) {
    nodes_addr = 0;
    count = 0;
    if (!table || table->lsizenode == 0 || table->lsizenode > 24) return false;
    LuaNode* nodes = table->node;
    if (!nodes || nodes == reinterpret_cast<LuaNode*>(Offsets::Luau::LuaH_DummyNode)) return false;
    count = static_cast<size_t>(sizenode(table));
    if (count > std::numeric_limits<size_t>::max() / sizeof(LuaNode)) return false;
    nodes_addr = reinterpret_cast<uint64_t>(nodes);
    return readable(nodes_addr, count * sizeof(LuaNode));
}

bool raw_key_equals(uint64_t key_word, uint32_t key_tag, const char* want, size_t want_len) {
    if (key_tag != LUA_TSTRING) return false;
    const uint64_t string = key_word;
    if (!string || string > std::numeric_limits<uint64_t>::max() - 0x18 - want_len ||
        !readable(string, 0x18 + want_len)) {
        return false;
    }
    uint32_t string_len = 0;
    if (!read_value(string + 0x14, string_len) || string_len != want_len) return false;
    char text[64] = {};
    if (want_len >= sizeof(text) || !read_block(string + 0x18, text, want_len) ||
        std::memcmp(text, want, want_len) != 0) {
        return false;
    }
    return true;
}

bool raw_find_table_string(LuaTable* table, const char* want, RawField& out) {
    out = RawField{};
    if (!table || !want) return false;
    uint64_t nodes_addr = 0;
    size_t count = 0;
    if (!raw_table_nodes(table, nodes_addr, count)) return false;
    const size_t want_len = std::strlen(want);
    for (size_t index = 0; index < count; ++index) {
        if (index > (std::numeric_limits<uint64_t>::max() - nodes_addr) / sizeof(LuaNode)) continue;
        const uint64_t node = nodes_addr + index * sizeof(LuaNode);
        uint64_t key_word = 0;
        uint32_t key_tag = 0;
        uint32_t value_tag = 0;
        uint64_t value_words[2] = {};
        if (!raw_decode_node(node, key_word, key_tag, value_tag, value_words)) continue;
        if (!raw_key_equals(key_word, key_tag, want, want_len)) continue;
        std::memcpy(&out.value, value_words, sizeof(out.value));
        out.value_tag = value_tag;
        out.node_addr = node;
        out.key_addr = key_word;
        return true;
    }
    return false;
}

struct RawEntry {
    std::string key;
    TValue value{};
    uint32_t value_tag = 0;
    uint64_t key_addr = 0;
};

// Collect every live string-keyed hash entry of a client table, read-only.
// Skips empty slots (nil values) and non-string keys. Only plausible
// member names (1..128 bytes) are taken.
bool raw_collect_table_strings(LuaTable* table, std::vector<RawEntry>& out, size_t max_entries = 512) {
    out.clear();
    uint64_t nodes_addr = 0;
    size_t count = 0;
    if (!raw_table_nodes(table, nodes_addr, count)) return false;
    for (size_t index = 0; index < count; ++index) {
        if (index > (std::numeric_limits<uint64_t>::max() - nodes_addr) / sizeof(LuaNode)) continue;
        const uint64_t node = nodes_addr + index * sizeof(LuaNode);
        uint64_t key_word = 0;
        uint32_t key_tag = 0;
        uint32_t value_tag = 0;
        uint64_t value_words[2] = {};
        if (!raw_decode_node(node, key_word, key_tag, value_tag, value_words)) continue;
        if (key_tag != LUA_TSTRING || value_tag == LUA_TNIL) continue;
        const uint64_t string = key_word;
        if (!string || string > std::numeric_limits<uint64_t>::max() - 0x18 - 128 ||
            !readable(string, 0x18)) {
            continue;
        }
        uint32_t len = 0;
        if (!read_value(string + 0x14, len) || len == 0 || len > 128) continue;
        if (!readable(string, 0x18 + len)) continue;
        char text[129] = {};
        if (!read_block(string + 0x18, text, len)) continue;
        RawEntry entry;
        entry.key.assign(text, len);
        std::memcpy(&entry.value, value_words, sizeof(entry.value));
        entry.value_tag = value_tag;
        entry.key_addr = key_word;
        out.push_back(std::move(entry));
        if (out.size() >= max_entries) break;
    }
    return true;
}

struct TaskBindingDiag {
    std::string probe;
    uint64_t client_task = 0;
    size_t entries = 0;
    bool spawn_raw_found = false;
    uint32_t spawn_raw_tag = 0;
    uint64_t spawn_addr = 0;
    bool spawn_api = false;
};

// Resolve the client `task` table in the root gt by CONTENT (raw scan),
// copy every string-keyed member TValue verbatim into a vendored-created
// shadow table, and bind that shadow as `task` in the thread's sandbox
// proxy gt. The root gt and the client task table are never written;
// only vendored-owned tables (the sandbox proxy and the shadow) change.
//
// Why a shadow (evidence, PIDs 19248/21628/2184 + 19024/8024/11656):
// vendored API lookup on the CLIENT task table misses its
// CLIENT-interned member keys -- after the task table itself was bound
// into the proxy (thread_direct=table, ensure=copied), lua_getfield
// (task, "spawn") still reported task.spawn unavailable. Vendored
// luaH_getstr (ltable.cpp) requires a hash bucket decoded from the
// vendored TString hash AND pointer identity with the vendored-interned
// key (following the gnext chain); at least one of those does not hold
// for client-created tables/keys (root_direct=missing while the raw
// content scan finds `task` in the root gt). Copying a raw TValue into a
// vendored table under a vendored-interned key is CONFIRMED to make
// lookup succeed. The shadow extends that copy to every member, so both
// the C-API scheduling calls here and bytecode GETIMPORT task.<member>
// in pump/run chunks (executed by the client VM -- vendored
// luau_execute forwards to Roblox::Luau_Execute) resolve member keys
// interned through the same vendored path as the chunk constants.
bool bind_task_shadow(lua_State* root, lua_State* thread, TaskBindingDiag* diag) {
    TaskBindingDiag local;
    auto fail = [&](const char* token) {
        local.probe = token;
        if (diag) *diag = local;
        return false;
    };
    if (!thread || !thread->gt) return fail("no-thread-gt");
    if (!root || !root->gt) return fail("no-root-gt");
    if (thread->gt->readonly) return fail("distinct-gt-readonly");

    RawField task_field;
    if (!raw_find_table_string(root->gt, "task", task_field)) return fail("raw-missing");
    if (task_field.value_tag != LUA_TTABLE) {
        local.probe = "raw-not-table tag=" + std::to_string(task_field.value_tag);
        if (diag) *diag = local;
        return false;
    }
    local.client_task = reinterpret_cast<uint64_t>(task_field.value.value.gc);
    auto* client_task = reinterpret_cast<LuaTable*>(task_field.value.value.gc);
    std::vector<RawEntry> entries;
    if (!raw_collect_table_strings(client_task, entries)) return fail("raw-task-nodes-unreadable");
    local.entries = entries.size();
    for (const RawEntry& entry : entries) {
        if (entry.key == "spawn") {
            local.spawn_raw_found = true;
            local.spawn_raw_tag = entry.value_tag;
            local.spawn_addr = reinterpret_cast<uint64_t>(entry.value.value.gc);
            break;
        }
    }
    if (entries.empty()) return fail("raw-task-empty");

    const int top_before = lua_gettop(thread);
    lua_createtable(thread, 0, 0);  // shadow table
    for (const RawEntry& entry : entries) {
        if (thread->top >= thread->stack_last) {
            lua_settop(thread, top_before);
            return fail("stack-full");
        }
        *thread->top++ = entry.value;
        lua_setfield(thread, -2, entry.key.c_str());
    }
    lua_setglobal(thread, "task");  // pops the shadow into the proxy gt
    lua_getglobal(thread, "task");
    const bool bound = lua_istable(thread, -1);
    if (bound) {
        lua_getfield(thread, -1, "spawn");
        local.spawn_api = lua_isfunction(thread, -1);
        lua_pop(thread, 1);
    }
    lua_pop(thread, 1);
    if (!bound) {
        lua_settop(thread, top_before);
        return fail("shadow-readback-missed");
    }
    local.probe = "shadow";
    if (diag) *diag = local;
    return true;
}

// Raw member lookup inside the client task table (root gt -> task table ->
// member), by content only. Returns false when the table or the member
// cannot be found/read; tag/addr describe the raw value when found.
bool raw_task_member(const char* field, TValue& out, uint32_t& tag, uint64_t& addr) {
    std::memset(&out, 0, sizeof(out));
    tag = 0;
    addr = 0;
    if (!g_root || !g_root->gt || !field) return false;
    RawField task_field;
    if (!raw_find_table_string(g_root->gt, "task", task_field) ||
        task_field.value_tag != LUA_TTABLE) {
        return false;
    }
    auto* task_table = reinterpret_cast<LuaTable*>(task_field.value.value.gc);
    RawField member;
    if (!raw_find_table_string(task_table, field, member)) return false;
    out = member.value;
    tag = member.value_tag;
    addr = reinterpret_cast<uint64_t>(member.value.value.gc);
    return true;
}

// A client C-function pointer must land in committed executable pages
// inside the client image. Heap/data addresses (the signature of a
// layout-misread function pointer) are rejected before any call.
bool pointer_in_client_image(uint64_t p) {
    if (!p || !g_config.target_base) return false;
    if (p < g_config.target_base || p >= g_config.target_base + 0x20000000ULL) return false;
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<LPCVOID>(p), &info, sizeof(info))) return false;
    const DWORD exec_mask = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                            PAGE_EXECUTE_WRITECOPY;
    return info.State == MEM_COMMIT && (info.Protect & exec_mask) != 0 &&
           (info.Protect & PAGE_GUARD) == 0;
}

// Schedule the closure on top of T's stack (entry invariant: closure is
// the top element) through task.<field>. Lookup phases, smallest first:
//  1. normal vendored API lookup (works when keys are vendored-consistent);
//  2. shadow binding (bind_task_shadow) then API lookup on the shadow;
//  3. raw member TValue pushed directly (bypasses hash bucket, pointer
//     identity, chain and metatable handling on the client table).
// Failure reports exactly which phase/lookups saw what (probe=...).
// S8.30: client precall/PREPVARARGS read Proto+4 as the fixed-arg
// count (nil-fill width and vararg computation) and Proto+5 as the
// is_vararg gate, while vendored headers write is_vararg@+4 and
// numparams@+5 (census guess, section 8.11). Swap the two bytes on
// every proto of a client-executed chunk after luau_load. Vendored
// execution never runs these protos (luau_execute forwards to the
// client), so the swap cannot disturb the vendored side.
void client_swap_proto_header(Proto* proto) {
    if (!proto) return;
    uint8_t* bytes = reinterpret_cast<uint8_t*>(proto);
    const uint8_t is_vararg = bytes[4];
    const uint8_t numparams = bytes[5];
    bytes[4] = numparams;
    bytes[5] = is_vararg;
    for (int i = 0; i < proto->sizep; ++i) {
        client_swap_proto_header(proto->p[i]);
    }
}

bool schedule_closure(lua_State* T, const char* field, std::string& error) {
    const int base = lua_gettop(T);
    bool have_function = false;
    std::string probe;

    lua_getglobal(T, "task");
    if (lua_istable(T, -1)) {
        lua_getfield(T, -1, field);
        if (lua_isfunction(T, -1)) {
            have_function = true;
        } else {
            lua_pop(T, 1);
        }
    }

    if (!have_function) {
        lua_settop(T, base);
        TaskBindingDiag diag;
        if (bind_task_shadow(g_root, T, &diag)) {
            probe = diag.probe;
            lua_getglobal(T, "task");
            if (lua_istable(T, -1)) {
                lua_getfield(T, -1, field);
                if (lua_isfunction(T, -1)) {
                    have_function = true;
                } else {
                    lua_pop(T, 1);
                }
            }
        } else {
            probe = diag.probe;
        }
    }

    if (!have_function) {
        lua_settop(T, base);
        TValue raw_value;
        uint32_t raw_tag = 0;
        uint64_t raw_addr = 0;
        if (raw_task_member(field, raw_value, raw_tag, raw_addr)) {
            (void)raw_addr;  // address kept for log correlation; tag gates the push
            if (raw_tag == LUA_TFUNCTION && T->top < T->stack_last) {
                *T->top++ = raw_value;
                have_function = true;
                probe += " raw=function";
            } else {
                probe += " raw=non-function tag=" + std::to_string(raw_tag);
            }
        } else {
            probe += " raw=missing";
        }
        if (!have_function) {
            lua_settop(T, base);
            error = std::string("Roblox's task.") + field +
                    " is not available on this thread. (probe=" + probe + ")";
            return false;
        }
    }

    // Pre-call validation (PIDs 21200/8208 crashes, latest-session dump):
    // shadow/raw lookup resolves task.<field> as a function, but calling
    // it through the vendored precall crashed the client at a heap RIP.
    // The dumped spawn closure (0x20424f2b650) showed: q20 == &field
    // (VMValue3-encoded NULL cont), q28 = plain image pointer, q18 =
    // heap pointer -- i.e. the client C-closure layout is rotated vs
    // the old vendored one (f@+0x28, debugname TString*@+0x18), now
    // ported in lobject.h. Validate the +0x28 candidate (executable
    // client-image page) and the +0x18 TString sanity before calling;
    // otherwise fail clean with the dump instead of crashing Roblox.
    // This is the falsification test for that layout hypothesis: if
    // f28 is not executable-image or +0x18 is not a plausible TString,
    // the call is still blocked and the dump says why.
    {
        TValue* fn = T->top - 1;
        char invoke_buf[640] = {};
        if (ttisfunction(fn)) {
            const uint64_t closure_addr = reinterpret_cast<uint64_t>(fn->value.gc);
            uint8_t raw[0x38] = {};
            const bool readable_ok = closure_addr && readable(closure_addr, sizeof(raw)) &&
                                     read_block(closure_addr, raw, sizeof(raw));
            uint64_t q[7] = {};
            if (readable_ok) std::memcpy(q, raw, sizeof(q));
            const uint8_t is_c = readable_ok ? raw[0x03] : 0;
            const uint64_t f_ptr = readable_ok ? q[5] : 0;  // +0x28 candidate f
            const bool f_in_image = readable_ok && is_c != 0 && pointer_in_client_image(f_ptr);
            // +0x18 candidate debugname TString: len@+0x14, data@+0x18.
            uint32_t dbg_len = 0;
            bool dbg_printable = false;
            if (readable_ok && q[3] && readable(q[3], 0x18) &&
                read_value(q[3] + 0x14, dbg_len) && dbg_len <= 64) {
                char text[65] = {};
                if (readable(q[3], 0x18 + dbg_len) && read_block(q[3] + 0x18, text, dbg_len)) {
                    dbg_printable = true;
                    for (uint32_t i = 0; i < dbg_len; ++i) {
                        const unsigned char ch = static_cast<unsigned char>(text[i]);
                        if (ch < 32 || ch >= 127) dbg_printable = false;
                    }
                }
            } else {
                dbg_len = 0;
            }
            std::snprintf(invoke_buf, sizeof(invoke_buf),
                          "initializing: task invoke field=%s closure=0x%llx readable=%d isC=%u "
                          "f28=0x%llx f_in_image=%d dbg_len=%u dbg_print=%d "
                          "q8=0x%llx q10=0x%llx q18=0x%llx q20=0x%llx q28=0x%llx q30=0x%llx",
                          field, static_cast<unsigned long long>(closure_addr),
                          readable_ok ? 1 : 0, static_cast<unsigned>(is_c),
                          static_cast<unsigned long long>(f_ptr), f_in_image ? 1 : 0,
                          static_cast<unsigned>(dbg_len), dbg_printable ? 1 : 0,
                          static_cast<unsigned long long>(q[1]),
                          static_cast<unsigned long long>(q[2]),
                          static_cast<unsigned long long>(q[3]),
                          static_cast<unsigned long long>(q[4]),
                          static_cast<unsigned long long>(q[5]),
                          static_cast<unsigned long long>(q[6]));
            emit("status", "", invoke_buf);
            // Thread/ExtraSpace state the client spawn will read on T:
            // ci/stack pointers plus child-vs-parent ExtraSpace qwords
            // (PID 17548 crashed inside client spawn; this distinguishes
            // incomplete ExtraSpace inheritance from thread-field issues).
            {
                char thread_buf[512] = {};
                uint64_t child_q[4] = {};
                uint64_t parent_q[4] = {};
                auto* child_extra = T->userdata;
                auto* parent_extra = g_root ? g_root->userdata : nullptr;
                auto read_q = [](RobloxExtraSpace* base, uint64_t* out) {
                    if (base && readable(reinterpret_cast<uint64_t>(base), 0x20)) {
                        std::memcpy(out, base, 0x20);
                    }
                };
                read_q(child_extra, child_q);
                read_q(parent_extra, parent_q);
                const bool env_eq = g_root && clvalue(fn)->env == g_root->gt;
                std::snprintf(thread_buf, sizeof(thread_buf),
                              "initializing: task invoke-thread T=0x%llx ci=0x%llx base=0x%llx top=0x%llx "
                              "last=0x%llx gt=0x%llx ud=0x%llx env_eq_rootgt=%d "
                              "extra_child=%llx,%llx,%llx,%llx extra_parent=%llx,%llx,%llx,%llx",
                              static_cast<unsigned long long>(reinterpret_cast<uint64_t>(T)),
                              static_cast<unsigned long long>(reinterpret_cast<uint64_t>(T->ci)),
                              static_cast<unsigned long long>(reinterpret_cast<uint64_t>(T->base)),
                              static_cast<unsigned long long>(reinterpret_cast<uint64_t>(T->top)),
                              static_cast<unsigned long long>(reinterpret_cast<uint64_t>(T->stack_last)),
                              static_cast<unsigned long long>(reinterpret_cast<uint64_t>(T->gt)),
                              static_cast<unsigned long long>(reinterpret_cast<uint64_t>(child_extra)),
                              env_eq ? 1 : 0,
                              static_cast<unsigned long long>(child_q[0]),
                              static_cast<unsigned long long>(child_q[1]),
                              static_cast<unsigned long long>(child_q[2]),
                              static_cast<unsigned long long>(child_q[3]),
                              static_cast<unsigned long long>(parent_q[0]),
                              static_cast<unsigned long long>(parent_q[1]),
                              static_cast<unsigned long long>(parent_q[2]),
                              static_cast<unsigned long long>(parent_q[3]));
                emit("status", "", thread_buf);
                // CallInfo + stack slots + ExtraSpace caps/identity:
                // PID 17548-menu crashed inside client spawn reading a
                // closure isC byte through a garbage pointer
                // (movzx [rax+3], fault_addr wild) -- the signature of
                // client code reading ci->func at a permuted offset.
                // Dump the raw ci/stack qwords so the permutation can
                // be identified by matching known values (func slot
                // addr = top-16, base = top-8, etc).
                char ci_buf[512] = {};
                uint64_t ci_q[6] = {};
                uint64_t slot_q[6] = {};
                if (T->ci && readable(reinterpret_cast<uint64_t>(T->ci), sizeof(ci_q))) {
                    std::memcpy(ci_q, T->ci, sizeof(ci_q));
                }
                if (T->base && readable(reinterpret_cast<uint64_t>(T->base), sizeof(slot_q))) {
                    std::memcpy(slot_q, T->base, sizeof(slot_q));
                }
                uint64_t child_caps = 0, child_ident = 0, parent_caps = 0, parent_ident = 0;
                if (child_extra && readable(reinterpret_cast<uint64_t>(child_extra) + 0x38, 0x10)) {
                    std::memcpy(&child_caps, reinterpret_cast<uint8_t*>(child_extra) + 0x38, 8);
                    std::memcpy(&child_ident, reinterpret_cast<uint8_t*>(child_extra) + 0x40, 8);
                }
                if (parent_extra && readable(reinterpret_cast<uint64_t>(parent_extra) + 0x38, 0x10)) {
                    std::memcpy(&parent_caps, reinterpret_cast<uint8_t*>(parent_extra) + 0x38, 8);
                    std::memcpy(&parent_ident, reinterpret_cast<uint8_t*>(parent_extra) + 0x40, 8);
                }
                std::snprintf(ci_buf, sizeof(ci_buf),
                              "initializing: task invoke-ci ci=%llx,%llx,%llx,%llx,%llx,%llx slots=%llx,%llx,%llx,%llx,%llx,%llx caps_child=%llx caps_parent=%llx ident_child=%llx ident_parent=%llx",
                              static_cast<unsigned long long>(ci_q[0]),
                              static_cast<unsigned long long>(ci_q[1]),
                              static_cast<unsigned long long>(ci_q[2]),
                              static_cast<unsigned long long>(ci_q[3]),
                              static_cast<unsigned long long>(ci_q[4]),
                              static_cast<unsigned long long>(ci_q[5]),
                              static_cast<unsigned long long>(slot_q[0]),
                              static_cast<unsigned long long>(slot_q[1]),
                              static_cast<unsigned long long>(slot_q[2]),
                              static_cast<unsigned long long>(slot_q[3]),
                              static_cast<unsigned long long>(slot_q[4]),
                              static_cast<unsigned long long>(slot_q[5]),
                              static_cast<unsigned long long>(child_caps),
                              static_cast<unsigned long long>(parent_caps),
                              static_cast<unsigned long long>(child_ident),
                              static_cast<unsigned long long>(parent_ident));
                emit("status", "", ci_buf);
                // Client-created reference frame: g_root's active ci
                // qwords (client-set values) identify the client
                // CallInfo permutation directly, the same way the
                // spawn closure dump identified the Closure layout.
                // Also dump T's second frame slot (the frame vendored
                // precall is about to write) whose p/savedpc-area
                // qwords are uninitialized allocation leftovers.
                char ci2_buf[512] = {};
                uint64_t root_ci[6] = {};
                uint64_t frame1[6] = {};
                if (g_root && g_root->ci && readable(reinterpret_cast<uint64_t>(g_root->ci), sizeof(root_ci))) {
                    std::memcpy(root_ci, g_root->ci, sizeof(root_ci));
                }
                if (T->base_ci && readable(reinterpret_cast<uint64_t>(T->base_ci) + 0x30, sizeof(frame1))) {
                    std::memcpy(frame1, reinterpret_cast<uint8_t*>(T->base_ci) + 0x30, sizeof(frame1));
                }
                std::snprintf(ci2_buf, sizeof(ci2_buf),
                              "initializing: task invoke-ci2 rootci=%llx,%llx,%llx,%llx,%llx,%llx rootbase=%llx roottop=%llx rootstack=%llx frame1=%llx,%llx,%llx,%llx,%llx,%llx",
                              static_cast<unsigned long long>(root_ci[0]),
                              static_cast<unsigned long long>(root_ci[1]),
                              static_cast<unsigned long long>(root_ci[2]),
                              static_cast<unsigned long long>(root_ci[3]),
                              static_cast<unsigned long long>(root_ci[4]),
                              static_cast<unsigned long long>(root_ci[5]),
                              static_cast<unsigned long long>(g_root ? reinterpret_cast<uint64_t>(g_root->base) : 0),
                              static_cast<unsigned long long>(g_root ? reinterpret_cast<uint64_t>(g_root->top) : 0),
                              static_cast<unsigned long long>(g_root ? reinterpret_cast<uint64_t>(g_root->stack) : 0),
                              static_cast<unsigned long long>(frame1[0]),
                              static_cast<unsigned long long>(frame1[1]),
                              static_cast<unsigned long long>(frame1[2]),
                              static_cast<unsigned long long>(frame1[3]),
                              static_cast<unsigned long long>(frame1[4]),
                              static_cast<unsigned long long>(frame1[5]));
                emit("status", "", ci2_buf);
                // Active client Lua frame census: scan registry array
                // threads for one whose ci != base_ci (mid-execution);
                // its qwords distinguish savedpc (code ptr) / p (Proto*)
                // / packed ints among the three zero slots in the idle
                // dump. Racy snapshot of a running thread -- diagnostic only.
                char ci3_buf[512] = {};
                uint64_t act_ci[6] = {};
                uint64_t act_base = 0, act_top = 0, act_stack = 0;
                bool act_found = false;
                if (g_root && g_root->global) {
                    LuaTable* reg = hvalue(&g_root->global->registry);
                    if (reg && reg->array) {
                        const int limit = reg->sizearray < 64 ? reg->sizearray : 64;
                        for (int i = 0; i < limit && !act_found; ++i) {
                            TValue* slot = &reg->array[i];
                            if (!ttisthread(slot)) continue;
                            lua_State* th = thvalue(slot);
                            if (!th || !th->ci || th->ci == th->base_ci) continue;
                            if (!readable(reinterpret_cast<uint64_t>(th->ci), sizeof(act_ci))) continue;
                            std::memcpy(act_ci, th->ci, sizeof(act_ci));
                            act_base = reinterpret_cast<uint64_t>(th->base);
                            act_top = reinterpret_cast<uint64_t>(th->top);
                            act_stack = reinterpret_cast<uint64_t>(th->stack);
                            act_found = true;
                        }
                    }
                }
                std::snprintf(ci3_buf, sizeof(ci3_buf),
                              "initializing: task invoke-ci3 active=%d actci=%llx,%llx,%llx,%llx,%llx,%llx actbase=%llx acttop=%llx actstack=%llx",
                              act_found ? 1 : 0,
                              static_cast<unsigned long long>(act_ci[0]),
                              static_cast<unsigned long long>(act_ci[1]),
                              static_cast<unsigned long long>(act_ci[2]),
                              static_cast<unsigned long long>(act_ci[3]),
                              static_cast<unsigned long long>(act_ci[4]),
                              static_cast<unsigned long long>(act_ci[5]),
                              static_cast<unsigned long long>(act_base),
                              static_cast<unsigned long long>(act_top),
                              static_cast<unsigned long long>(act_stack));
                emit("status", "", ci3_buf);
            }
            if (!readable_ok || is_c == 0 || !f_in_image) {
                lua_settop(T, base);
                error = std::string("Roblox's task.") + field +
                        " resolved but failed pre-call validation (not calling it). (" +
                        invoke_buf + ")";
                return false;
            }
        }
    }

    // Stack is now [closure, fn] or [closure, task, fn]; drop the table
    // and arrange [fn, closure] for the call.
    if (lua_gettop(T) == base + 2) lua_remove(T, -2);
    lua_insert(T, -2);

    // Boundary emits (S8.27): the memset build died silently inside
    // this pcall with no VEH line. Enter/return markers plus the
    // l_alive/l_pump first-entry emits localize the death point in
    // the client-executed chunk on the next run.
    emit("status", "", "initializing: task invoke-call");
    const int status = lua_pcall(T, 1, 0, 0);
    emit("status", "", std::string("initializing: task invoke-returned status=") +
                             std::to_string(status));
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

    // NOTE: the vendored cb.userthread check was removed — with the
    // 0.750 global_State permutation the cb offset is unverified, and
    // threads we create via the vendored lua_newthread never pass
    // through the client callback anyway (their userdata is null and
    // gets configured from the parent below).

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

    // Copy the ENTIRE parent block, not just Shared/Capabilities/
    // Identity: the struct also carries Actor/Script weak_ptrs and
    // InstanceDefiningCapabilities, which client code (task.spawn
    // included) plausibly dereferences -- a zeroed field is a null
    // chase waiting to happen (PID 17548 crashed inside client spawn).
    // Identity/Capabilities are overridden afterwards by
    // set_thread_capabilities at both call sites.
    std::memcpy(block, parent, kExtraSpaceSize);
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
        // A real opcode permutation table is (near-)bijective: require
        // >=248 distinct bytes. The old >=8 check passed arbitrary data,
        // which would only surface later as the client VM executing
        // garbage opcodes from our chunks.
        if (distinct < 248) {
            error = "The opcode lookup table does not look like an opcode permutation (distinct=" +
                    std::to_string(distinct) + ").";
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

// --- Snapshot-based layout validation ---
// Discovery reads one 0x90-byte snapshot per surviving candidate and runs
// every structural check against that buffer, so validation costs one
// guarded read instead of ~15 read_value/VirtualQuery calls. Three layouts
// are recognised:
//  * vendored 0.749 (pump-compatible: the vendored VM headers match it);
//  * 0.750 generic (Vexor validated dump for version-70bb79661b974de9:
//    lua_State.global@0x70, lua_State.ci@0x78, global_State.mainthread
//    searched generically with 0x3E8 known; live probes place
//    ExtraSpace/userdata at +0x68 and Shared.scriptContext at +0x28);
//  * lfdyn current (tt@+0, global@0x18, ci@0x08, userdata@0x80).
// The generic check identifies fields by role (mainthread self-backlink
// in global_State, userdata->shared->ScriptContext ownership chain, an
// ordered stack quadruple, a CallInfo bracket around ci@0x78) rather
// than by assuming a full field permutation, and records the offsets it
// found in g_found_layout_diag for the header-port step.

constexpr size_t kStateSnapshotSize = 0x90;

std::chrono::steady_clock::time_point g_warmup_deadline{};
bool g_warmup_deadline_set = false;
bool g_found_pump_compatible = false;
bool g_sig_rejection_reported = false;
std::string g_found_layout_diag;

bool scan_aborted() {
    if (g_shutdown.load()) return true;
    return g_warmup_deadline_set && std::chrono::steady_clock::now() >= g_warmup_deadline;
}

bool plausible_state_ptr(uint64_t p) {
    if (p < 0x10000 || p >= 0x800000000000ULL || (p & 7) != 0) return false;
    // Heap states never live inside the client image; rejecting the image
    // range kills most garbage plaintexts without a syscall.
    if (g_config.target_base && p >= g_config.target_base &&
        p < g_config.target_base + 0x20000000ULL) return false;
    return true;
}

bool snapshot_qword(const uint8_t* buf, size_t size, uint32_t off, uint64_t& out) {
    if (off + sizeof(uint64_t) > size) return false;
    std::memcpy(&out, buf + off, sizeof(out));
    return true;
}

bool read_state_snapshot(uint64_t addr, uint8_t* buf, size_t size) {
    return plausible_state_ptr(addr) && read_block(addr, buf, size);
}

bool header_ok_snapshot(const uint8_t* buf, size_t size) {
    if (size >= 4 && buf[1] == LUA_TTHREAD && buf[3] <= LUA_BREAK) return true;
    if (size >= 1 && buf[0] == LUA_TTHREAD) return true;
    if (size > 8 && buf[8] == LUA_TTHREAD) return true;
    return false;
}

std::string hex_off(uint64_t v) {
    char tmp[32];
    std::snprintf(tmp, sizeof(tmp), "0x%llx", static_cast<unsigned long long>(v));
    return tmp;
}

bool belongs_from_snapshot(const uint8_t* buf, size_t size, uint64_t script_context,
                           uint32_t* found_uoff, uint32_t* found_soff) {
    auto try_uoff = [&](uint32_t uoff) -> bool {
        uint64_t userdata = 0;
        if (!snapshot_qword(buf, size, uoff, userdata) || !plausible_state_ptr(userdata)) return false;
        uint64_t shared = 0;
        if (!read_value(userdata + 0x18, shared) || !plausible_state_ptr(shared)) return false;
        uint8_t sbuf[0x48];
        if (!read_block(shared, sbuf, sizeof(sbuf))) return false;
        for (uint32_t soff = 0; soff + sizeof(uint64_t) <= sizeof(sbuf); soff += 8) {
            uint64_t owner = 0;
            snapshot_qword(sbuf, sizeof(sbuf), soff, owner);
            if (owner == script_context) {
                if (found_uoff) *found_uoff = uoff;
                if (found_soff) *found_soff = soff;
                return true;
            }
        }
        return false;
    };
    const uint32_t priority[] = {0x68, 0x10, 0x80, 0x78, 0x48, 0x70, 0x28};
    for (const uint32_t uoff : priority) {
        if (try_uoff(uoff)) return true;
    }
    for (uint32_t uoff = 0x08; uoff + sizeof(uint64_t) <= size; uoff += 8) {
        bool listed = false;
        for (const uint32_t p : priority) listed = listed || p == uoff;
        if (!listed && try_uoff(uoff)) return true;
    }
    return false;
}

bool find_mainthread_slot(uint64_t global, uint64_t self, uint32_t& found_off) {
    if (!plausible_state_ptr(global)) return false;
    uint8_t gbuf[0x600];
    if (read_block(global, gbuf, sizeof(gbuf))) {
        for (uint32_t off = 0; off + sizeof(uint64_t) <= sizeof(gbuf); off += 8) {
            uint64_t v = 0;
            snapshot_qword(gbuf, sizeof(gbuf), off, v);
            if (v == self) {
                found_off = off;
                return true;
            }
        }
        return false;
    }
    const uint32_t known[] = {0x3E8, 0x70, 0x2E8};
    for (const uint32_t off : known) {
        uint64_t v = 0;
        if (read_value(global + off, v) && v == self) {
            found_off = off;
            return true;
        }
    }
    return false;
}

bool vendored_layout_ok(const uint8_t* buf, size_t size) {
    // Updated to the ported 0.750 lua_State layout (lstate.h): the
    // vendored VM now compiles against these offsets, so a candidate
    // passing them is pump-compatible. Mainthread equality is not
    // required (0.750 global_State mainthread field is not plaintext-
    // discoverable yet; GCthreshold/totalbytes sanity is kept).
    if (size < 0x90) return false;
    if (!(buf[1] == LUA_TTHREAD && (buf[3] == LUA_OK || buf[3] == LUA_YIELD))) return false;
    uint64_t global = 0, stack = 0, stack_base = 0, top_value = 0, stack_last = 0;
    uint64_t ci = 0, base_ci = 0, gt = 0, userdata = 0;
    if (!snapshot_qword(buf, size, 0x18, global) || !snapshot_qword(buf, size, 0x40, stack) ||
        !snapshot_qword(buf, size, 0x20, stack_base) || !snapshot_qword(buf, size, 0x38, top_value) ||
        !snapshot_qword(buf, size, 0x28, stack_last) || !snapshot_qword(buf, size, 0x50, ci) ||
        !snapshot_qword(buf, size, 0x30, base_ci) || !snapshot_qword(buf, size, 0x68, gt) ||
        !snapshot_qword(buf, size, 0x60, userdata)) return false;
    if (!global || !stack || !stack_base || !top_value || !stack_last || !ci || !base_ci || !gt || !userdata) return false;
    if (!(stack <= stack_base && stack_base <= top_value && top_value <= stack_last)) return false;
    uint64_t gc_threshold = 0, total_bytes = 0;
    if (!read_value(global, gc_threshold) || !read_value(global + 0x08, total_bytes)) return false;
    return gc_threshold != 0 && total_bytes != 0;
}

bool lfdyn_layout_ok(const uint8_t* buf, size_t size, uint64_t base, uint64_t script_context) {
    (void)base;
    if (size < 0x88) return false;
    if (buf[0] != LUA_TTHREAD || buf[3] > LUA_BREAK) return false;
    uint64_t global = 0, userdata = 0, gt = 0;
    uint64_t stack = 0, stack_last = 0, top_value = 0, stack_base = 0;
    uint64_t ci = 0, base_ci = 0, end_ci = 0;
    if (!snapshot_qword(buf, size, 0x18, global) || !snapshot_qword(buf, size, 0x80, userdata) ||
        !snapshot_qword(buf, size, 0x68, gt) || !global || !userdata || !gt) return false;
    if (!snapshot_qword(buf, size, 0x30, stack) || !snapshot_qword(buf, size, 0x10, stack_last) ||
        !snapshot_qword(buf, size, 0x20, top_value) || !snapshot_qword(buf, size, 0x28, stack_base) ||
        !snapshot_qword(buf, size, 0x08, ci) || !snapshot_qword(buf, size, 0x78, base_ci) ||
        !snapshot_qword(buf, size, 0x70, end_ci)) return false;
    if (!stack || stack_last < stack || stack_last - stack > 64ull * 1024 * 1024 ||
        stack_base < stack || top_value < stack_base || top_value > stack_last) return false;
    if (!base_ci || ci < base_ci || end_ci < ci || end_ci - base_ci > 16ull * 1024 * 1024 ||
        (ci - base_ci) % 48 != 0) return false;
    if (!belongs_from_snapshot(buf, size, script_context, nullptr, nullptr)) return false;
    uint64_t mainthread = 0;
    if (!read_value(global + 0x2E8, mainthread) || !mainthread) return false;
    uint8_t main_tt = 0;
    return read_value(mainthread, main_tt) && main_tt == LUA_TTHREAD;
}

bool layout_0750_ok(const uint8_t* buf, size_t size, uint64_t base, uint64_t script_context) {
    if (size < 0x80 || !header_ok_snapshot(buf, size)) return false;
    uint64_t global = 0;
    {
        // Global-candidate fields: 0x70 (T-coords / Vexor), 0x68 (E-coords).
        // Census const fields are at +0x08/+0x18/+0x68 (E-coords); the
        // backlink loop below tries all of them.
        const uint32_t goffs_try[2] = {0x70, 0x68};
        for (const uint32_t goff : goffs_try) {
            uint64_t gv = 0;
            if (snapshot_qword(buf, size, goff, gv) && plausible_state_ptr(gv)) { global = gv; break; }
        }
    }
    if (!global) return false;
    // Vexor lists ci@0x78, but census samples (PID 9656) show +0x78 is a
    // packed-small-int field (const 0 in thread candidates), so do not
    // anchor on it: accept any CallInfo bracket (base_ci <= ci <= end_ci,
    // (ci-base_ci)%48==0) among the snapshot qwords.
    struct Qv { uint32_t off; uint64_t v; };
    Qv qs[24];
    size_t nq = 0;
    for (uint32_t off = 0x08; off + sizeof(uint64_t) <= size && nq < 24; off += 8) {
        uint64_t v = 0;
        snapshot_qword(buf, size, off, v);
        if (plausible_state_ptr(v)) qs[nq++] = {off, v};
    }
    bool ci_ok = false;
    uint32_t ci_base_off = 0, ci_end_off = 0;
    for (size_t i = 0; i < nq && !ci_ok; ++i)
        for (size_t j = 0; j < nq && !ci_ok; ++j) {
            if (qs[j].v < qs[i].v || qs[j].v - qs[i].v > 16ull * 1024 * 1024 || (qs[j].v - qs[i].v) % 48 != 0) continue;
            for (size_t k = 0; k < nq; ++k) {
                if (qs[k].v >= qs[j].v && qs[k].v - qs[i].v <= 16ull * 1024 * 1024) {
                    ci_ok = true;
                    ci_base_off = qs[i].off;
                    ci_end_off = qs[k].off;
                    break;
                }
            }
        }
    if (!ci_ok) return false;
    bool stack_ok = false;
    uint32_t quad[4] = {0, 0, 0, 0};
    for (size_t a = 0; a < nq && !stack_ok; ++a)
        for (size_t b = 0; b < nq && !stack_ok; ++b)
            for (size_t c = 0; c < nq && !stack_ok; ++c)
                for (size_t d = 0; d < nq && !stack_ok; ++d) {
                    if (b == a || c == a || c == b || d == a || d == b || d == c) continue;
                    const uint64_t lo = qs[a].v, m1 = qs[b].v, m2 = qs[c].v, hi = qs[d].v;
                    if (lo <= m1 && m1 <= m2 && m2 <= hi && hi > lo && hi - lo <= 64ull * 1024 * 1024) {
                        stack_ok = true;
                        quad[0] = qs[a].off; quad[1] = qs[b].off; quad[2] = qs[c].off; quad[3] = qs[d].off;
                    }
                }
    if (!stack_ok) return false;
    uint32_t mt_off = 0;
    uint32_t global_off = 0;
    bool backlink_ok = false;
    {
        const uint32_t goffs_try[4] = {0x70, 0x68, 0x18, 0x08};
        for (const uint32_t goff : goffs_try) {
            uint64_t gv = 0;
            if (!snapshot_qword(buf, size, goff, gv) || !plausible_state_ptr(gv)) continue;
            uint32_t off = 0;
            if (find_mainthread_slot(gv, base, off)) {
                backlink_ok = true;
                mt_off = off;
                global_off = goff;
                break;
            }
        }
    }
    if (!backlink_ok) return false;
    uint32_t uoff = 0, soff = 0;
    if (!belongs_from_snapshot(buf, size, script_context, &uoff, &soff)) return false;
    g_found_layout_diag = "0.750 layout: global@" + hex_off(global_off) + " mainthread@global+" + hex_off(mt_off) +
                          " userdata@" + hex_off(uoff) + " shared.ScriptContext@" + hex_off(soff) +
                          " stack@" + hex_off(quad[0]) + " base@" + hex_off(quad[1]) +
                          " top@" + hex_off(quad[2]) + " stack_last@" + hex_off(quad[3]) +
                          " base_ci@" + hex_off(ci_base_off) + " end_ci@" + hex_off(ci_end_off);
    return true;
}

// Holder-thread acceptance (0.750 census, PID 23260): threads reachable
// from the SC+0x768 holder store their ExtraSpace at +0x60 with the E-base
// header (tt@+0 == LUA_TTHREAD, status@+3 <= LUA_BREAK). The ownership
// chain ExtraSpace(+0x60) -> +0x18 Shared -> +0x28 == this ScriptContext
// is specific enough on its own; no mainthread backlink is required here
// (holder threads may be coroutines — the warmup pump gate reports the
// layout diagnostic instead of scheduling on a mismatched layout).
bool holder_thread_ok(const uint8_t* buf, size_t size, uint64_t script_context) {
    if (size < 0x88) return false;
    if (!(buf[0] == LUA_TTHREAD && buf[3] <= LUA_BREAK) && !header_ok_snapshot(buf, size)) return false;
    uint64_t userdata = 0;
    if (!snapshot_qword(buf, size, 0x60, userdata) || !plausible_state_ptr(userdata)) return false;
    uint64_t shared = 0;
    if (!read_value(userdata + 0x18, shared) || !plausible_state_ptr(shared)) return false;
    uint64_t owner = 0;
    if (!read_value(shared + 0x28, owner) || owner != script_context) return false;
    uint64_t f08 = 0, f18 = 0, f68 = 0;
    snapshot_qword(buf, size, 0x08, f08);
    snapshot_qword(buf, size, 0x18, f18);
    snapshot_qword(buf, size, 0x68, f68);
    g_found_layout_diag = "0.750 holder thread: header tt@+0 status@+3 ExtraSpace@+0x60 shared@+0x18 ScriptContext@+0x28 const@+0x08=" +
                          hex_off(f08) + " @+0x18=" + hex_off(f18) + " @+0x68=" + hex_off(f68);
    return true;
}

enum class LayoutKind { None, Vendored, Generic0750, Lfdyn };

lua_State* accept_candidate_snapshot(uint64_t addr, const uint8_t* buf, size_t size, uint64_t script_context) {
    LayoutKind kind = LayoutKind::None;
    if (vendored_layout_ok(buf, size)) {
        kind = LayoutKind::Vendored;
    } else if (layout_0750_ok(buf, size, addr, script_context)) {
        kind = LayoutKind::Generic0750;
    } else if (lfdyn_layout_ok(buf, size, addr, script_context)) {
        kind = LayoutKind::Lfdyn;
    }
    if (kind == LayoutKind::None) return nullptr;
    g_found_pump_compatible = kind == LayoutKind::Vendored;
    if (kind == LayoutKind::Lfdyn && g_found_layout_diag.empty()) {
        g_found_layout_diag = "lfdyn layout: global@0x18 ci@0x08 userdata@0x80 mainthread@global+0x2e8";
    }
    return reinterpret_cast<lua_State*>(addr);
}

lua_State* probe_state_pointer_slot(uint64_t base_addr, uint32_t field_off, uint64_t script_context) {
    if (!field_off) return nullptr;
    uint64_t raw = 0;
    if (!read_value(base_addr + field_off, raw) || !plausible_state_ptr(raw)) return nullptr;
    uint8_t buf[kStateSnapshotSize];
    if (!read_state_snapshot(raw, buf, sizeof(buf)) || !header_ok_snapshot(buf, sizeof(buf))) return nullptr;
    return accept_candidate_snapshot(raw, buf, sizeof(buf), script_context);
}

lua_State* scan_for_lua_state(uint64_t script_context, const std::function<void()>& progress) {
    if (!script_context) return nullptr;
    if (g_config.sc_lua_state) {
        if (lua_State* s = probe_state_pointer_slot(script_context, g_config.sc_lua_state, script_context)) return s;
    }
    // Bulk snapshot of the ScriptContext: slot reads come from memory, not
    // syscalls. Candidate validation is snapshot-based (see above).
    constexpr uint32_t kScanSpan = 0x2000;
    alignas(8) uint64_t sc_block[kScanSpan / sizeof(uint64_t)]{};
    const bool sc_bulk = read_block(script_context, sc_block, sizeof(sc_block));
    auto read_sc = [&](uint32_t off, uint64_t& value) -> bool {
        if (sc_bulk) { value = sc_block[off / sizeof(uint64_t)]; return true; }
        return read_value(script_context + off, value);
    };
    uint8_t buf[kStateSnapshotSize];
    bool reported_rejection = false;
    auto try_candidate = [&](uint64_t plain, const char* what, uint32_t off) -> lua_State* {
        if (!plausible_state_ptr(plain)) return nullptr;
        if (!read_state_snapshot(plain, buf, sizeof(buf))) return nullptr;
        if (!header_ok_snapshot(buf, sizeof(buf))) return nullptr;
        if (lua_State* found = accept_candidate_snapshot(plain, buf, sizeof(buf), script_context)) return found;
        if (!reported_rejection) {
            reported_rejection = true;
            emit("status", "", std::string("initializing: candidate rejected (") + what + " slot +" + std::to_string(off) + ")");
        }
        return nullptr;
    };
    // Holder walk (0.750, census PID 23260): SC+0x768 (and +0x770, same
    // object) reference a holder whose 0x80-stride elements store thread
    // pointers at +0x00/+0x40 in plaintext. This is the only SC-reachable
    // path that validated live: slot decrypts over SC[0..0x2000] found
    // nothing by known-plaintext solve against the holder threads.
    {
        uint64_t holder = 0;
        if (read_sc(0x768, holder) && plausible_state_ptr(holder)) {
            uint8_t hbuf[0x1000];
            if (read_block(holder, hbuf, sizeof(hbuf))) {
                const uint32_t foffs[2] = {0x00, 0x40};
                for (uint32_t eoff = 0; eoff + 0x48 <= sizeof(hbuf); eoff += 0x80) {
                    if (scan_aborted()) return nullptr;
                    if ((eoff & 0x3FF) == 0) Sleep(1);
                    for (const uint32_t foff : foffs) {
                        uint64_t cand = 0;
                        snapshot_qword(hbuf, sizeof(hbuf), eoff + foff, cand);
                        if (!plausible_state_ptr(cand)) continue;
                        if (!read_state_snapshot(cand, buf, sizeof(buf))) continue;
                        if (!header_ok_snapshot(buf, sizeof(buf))) continue;
                        if (holder_thread_ok(buf, sizeof(buf), script_context)) {
                            // Holder threads may be coroutines whose gt lacks
                            // the task library; resolve the main thread via
                            // registry array slot 0 (LUA_RIDX_MAINTHREAD)
                            // and root the pump there (census PID 20868:
                            // main gt holds task@node14 = hash&127 ✓).
                            uint64_t global = 0;
                            snapshot_qword(buf, sizeof(buf), 0x18, global);
                            uint64_t regtab = 0, regarr = 0, maincand = 0;
                            if (plausible_state_ptr(global) && read_value(global + 0x620, regtab) &&
                                plausible_state_ptr(regtab) && read_value(regtab + 0x18, regarr) &&
                                plausible_state_ptr(regarr) && read_value(regarr, maincand) &&
                                plausible_state_ptr(maincand) && maincand != cand &&
                                read_state_snapshot(maincand, buf, sizeof(buf)) &&
                                header_ok_snapshot(buf, sizeof(buf)) &&
                                holder_thread_ok(buf, sizeof(buf), script_context)) {
                                if (lua_State* mainstate = accept_candidate_snapshot(maincand, buf, sizeof(buf), script_context)) {
                                    emit("status", "", "initializing: main thread resolved via registry");
                                    return mainstate;
                                }
                                emit("status", "", "initializing: main thread resolved via registry (unvalidated layout)");
                                g_found_pump_compatible = false;
                                return reinterpret_cast<lua_State*>(maincand);
                            }
                            emit("status", "", "initializing: registry main-thread resolution failed, using holder thread");
                            if (!read_state_snapshot(cand, buf, sizeof(buf))) continue;
                            if (lua_State* found = accept_candidate_snapshot(cand, buf, sizeof(buf), script_context)) return found;
                            holder_thread_ok(buf, sizeof(buf), script_context);
                            g_found_pump_compatible = false;
                            return reinterpret_cast<lua_State*>(cand);
                        }
                        if (lua_State* found = accept_candidate_snapshot(cand, buf, sizeof(buf), script_context)) return found;
                        if (!reported_rejection) {
                            reported_rejection = true;
                            emit("status", "", std::string("initializing: candidate rejected (holder slot +") + std::to_string(eoff + foff) + ")");
                        }
                    }
                }
            }
        }
    }
    // NOTE: plain/decrypt/xor-low slot scans are intentionally skipped
    // (dead code below): they never validated a thread on any 0.750
    // census (decrypt matrix = 0 hits, known-plaintext slot solve = 0),
    // and their busy loops get the warmup thread externally terminated
    // within seconds (PID 12304: tid vanished before the first
    // heartbeat while the service thread stayed alive). Discovery is
    // holder-walk-only; failed attempts sleep in the warmup loop.
    return nullptr;
    // Plaintext pointers stored directly in ScriptContext.
    for (uint32_t off = 0; off + sizeof(uint64_t) <= kScanSpan; off += 8) {
        if (scan_aborted()) return nullptr;
        if ((off & 0x3FF) == 0) { if (progress) progress(); Sleep(1); }
        uint64_t direct = 0;
        if (!read_sc(off, direct) || !direct) continue;
        if (lua_State* found = try_candidate(direct, "plain", off)) return found;
    }
    // Encrypted slot, slot-address keying only (lfdyn KiGetLuaState): two
    // 32-bit halves keyed by the slot address, four ops. This is the scheme
    // working executors use; the previous 24-candidates/slot matrix
    // (base/off keyings + full-width ops) found nothing extra on any client
    // and multiplied Hyperion-visible reads ~6x.
    {
        constexpr uint32_t kDecryptSpan = 0x1000;
        for (uint32_t off = 0; off + sizeof(uint64_t) <= kDecryptSpan; off += 8) {
            if ((off & 0xFF) == 0) {
                if (scan_aborted()) return nullptr;
                Sleep(1);  // pace the worker: mostly-blocked threads survive; busy payload execution gets terminated (PID 8380 log)
            }
            if ((off & 0x3FF) == 0) { if (progress) progress(); Sleep(1); }
            uint64_t stored = 0;
            if (!read_sc(off, stored) || !stored) continue;
            const uint64_t addr = script_context + off;
            const uint32_t ka = static_cast<uint32_t>(addr);
            const uint32_t kb = static_cast<uint32_t>(addr >> 32);
            const uint32_t e0 = static_cast<uint32_t>(stored);
            const uint32_t e1 = static_cast<uint32_t>(stored >> 32);
            const uint64_t plains[4] = {
                (static_cast<uint64_t>(e1 - kb) << 32) | (e0 - ka),
                (static_cast<uint64_t>(kb + e1) << 32) | (ka + e0),
                (static_cast<uint64_t>(kb ^ e1) << 32) | (ka ^ e0),
                (static_cast<uint64_t>(kb - e1) << 32) | (ka - e0),
            };
            for (const uint64_t plain : plains) {
                if (lua_State* found = try_candidate(plain, "decrypt", off)) return found;
            }
        }
    }
    // XOR-low32 decode (RbxStu PointerOffsetEncryption: low 32 bits of the
    // slot address key both halves) + accessor subobjects (slot at +24).
    {
        auto try_xorlow = [&](uint64_t slot_addr, uint64_t stored_value, const char* what, uint32_t off) -> lua_State* {
            const uint32_t key = static_cast<uint32_t>(slot_addr);
            const uint64_t plain = (static_cast<uint64_t>(static_cast<uint32_t>(stored_value >> 32) ^ key) << 32) |
                                   (static_cast<uint32_t>(stored_value) ^ key);
            return try_candidate(plain, what, off);
        };
        for (uint32_t off = 0; off + sizeof(uint64_t) <= 0x2000; off += 8) {
            if ((off & 0xFF) == 0 && scan_aborted()) return nullptr;
            if ((off & 0xFF) == 0) Sleep(1);
            uint64_t stored = 0;
            if (!read_sc(off, stored) || !stored) continue;
            if (lua_State* found = try_xorlow(script_context + off, stored, "xorlow", off)) return found;
        }
        for (uint32_t off = 0; off + sizeof(uint64_t) <= kScanSpan; off += 8) {
            if ((off & 0xFF) == 0 && scan_aborted()) return nullptr;
            if ((off & 0xFF) == 0) Sleep(1);
            uint64_t holder = 0;
            if (!read_sc(off, holder) || !plausible_state_ptr(holder) || holder == script_context) continue;
            uint64_t stored = 0;
            if (!read_value(holder + 24, stored) || !stored) continue;
            if (lua_State* found = try_xorlow(holder + 24, stored, "xorlow-accessor", off)) return found;
        }
    }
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
            // Deadline/shutdown checks: this loop previously had none, so
            // one slow scan here ran past the 60s warmup deadline with no
            // heartbeat at all (PID 13568 stalled at "locating...", plan 6).
            if ((i & 0xFF) == 0 && scan_aborted()) return 0;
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
    if (faulted || !state) return nullptr;
    uint8_t buf[kStateSnapshotSize];
    const uint64_t addr = reinterpret_cast<uint64_t>(state);
    if (!read_state_snapshot(addr, buf, sizeof(buf)) || !header_ok_snapshot(buf, sizeof(buf))) return nullptr;
    return accept_candidate_snapshot(addr, buf, sizeof(buf), script_context);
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
                            if ((index & 0xFF) == 0 && scan_aborted()) return 0;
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
    bool& reported_rejection = g_sig_rejection_reported;
    const uint64_t base = g_config.target_base;
    if (!base) return nullptr;
    if (g_sigscan_tried) {
        for (const uint64_t fn : g_sigscan_hits) {
            if (scan_aborted()) return nullptr;
            bool faulted = false;
            lua_State* st = exeki_call_get_lua_state_guarded(fn, script_context, &faulted);
            if (faulted || !st) continue;
            {
                const uint64_t addr = reinterpret_cast<uint64_t>(st);
                uint8_t snap[kStateSnapshotSize];
                if (read_state_snapshot(addr, snap, sizeof(snap)) && header_ok_snapshot(snap, sizeof(snap))) {
                    if (lua_State* accepted = accept_candidate_snapshot(addr, snap, sizeof(snap), script_context)) return accepted;
                }
            }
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
            if (scan_aborted()) return nullptr;
            if ((++chunk_index & 15) == 0) {
                std::this_thread::yield();
                if (progress) progress();
            }
            const size_t want = static_cast<size_t>(std::min<uint64_t>(64 * 1024, text_size - done));
            const uint64_t chunk_addr = text_addr + done;
            // Read one pattern-length past the chunk so a signature straddling
            // the boundary is not missed; hits are only counted at i < want.
            const size_t read_want = static_cast<size_t>(std::min<uint64_t>(
                std::min(static_cast<uint64_t>(want) + pat.bytes.size(), text_size - done),
                static_cast<uint64_t>(buffer.size())));
            bool filled = read_block(chunk_addr, buffer.data(), read_want);
            if (!filled) {
                // Page-wise fallback: zero-fill unreadable pages (masked
                // compare cannot false-match across them in practice).
                std::memset(buffer.data(), 0, read_want);
                for (size_t page = 0; page < read_want; page += 0x1000) {
                    const size_t page_len = std::min<size_t>(0x1000, read_want - page);
                    read_block(chunk_addr + page, buffer.data() + page, page_len);
                }
                filled = true;
            }
            if (filled && read_want >= pat.bytes.size()) {
                for (size_t i = 0; i < want && i + pat.bytes.size() <= read_want; ++i) {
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
        if (scan_aborted()) return nullptr;
        bool faulted = false;
        lua_State* st = exeki_call_get_lua_state_guarded(fn, script_context, &faulted);
        if (faulted || !st) continue;
        {
            const uint64_t addr = reinterpret_cast<uint64_t>(st);
            uint8_t snap[kStateSnapshotSize];
            if (read_state_snapshot(addr, snap, sizeof(snap)) && header_ok_snapshot(snap, sizeof(snap))) {
                if (lua_State* accepted = accept_candidate_snapshot(addr, snap, sizeof(snap), script_context)) return accepted;
            }
        }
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
    if (!script_context || scan_aborted()) return nullptr;
    g_found_pump_compatible = false;
    g_found_layout_diag.clear();

    // 1) Read-only deterministic discovery first (profile slot, plaintext,
    //    slot-keyed decrypt, xor-low). No client code is called on this
    //    path, so it cannot hang inside a wrong getter or fault a frame.
    if (lua_State* scanned = scan_for_lua_state(script_context, progress)) return scanned;

    // 2) Client getter, guarded. Only attempted when the profile supplies a
    //    nonzero RVA; SEH contains faults from stale RVAs. (For 0.750 the
    //    profile RVA is 0, so this is a no-op there.)
    //
    // NOTE: the signature-scan getter path (try_signature_getters) is
    // intentionally NOT called from warmup any more. Live log (PID 8380,
    // build 043be04): the warmup thread was externally terminated ~13s
    // into attempt 1 during the busy .text-scan/getter phases — its tid
    // vanished with no final emit while the service thread stayed alive.
    // A synchronous call into an arbitrary .text candidate (or a ~100MB
    // scan) keeps the worker executing mapped payload code continuously,
    // which is exactly the pattern Hyperion kills. Read-only discovery
    // plus Sleep-paced attempts keep the worker mostly blocked, which
    // survived in earlier builds. Re-enable only from a hijacked legit
    // thread, never from the timer-queue warmup worker.
    if (g_config.require_bypass && readable(script_context + g_config.require_bypass, 1)) {
        *reinterpret_cast<volatile uint8_t*>(script_context + g_config.require_bypass) = 1;
    }
    return call_get_lua_state_guarded(script_context);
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

int l_alive(lua_State* L) {
    // S8.27 boundary marker: proves client precallC reached the
    // chunk's first host call. Remove once spawn is verified.
    static std::atomic<bool> entered{false};
    if (!entered.exchange(true)) {
        emit("status", "", "initializing: pump chunk entered l_alive");
    }
    lua_pushboolean(L, !g_shutdown.load());
    return 1;
}

int l_pump(lua_State* L) {
    (void)L;
    // S8.27 boundary marker: proves the chunk executed through
    // __exeki_alive + pcall(__exeki_pump) under the client VM.
    // Remove once spawn is verified.
    static std::atomic<bool> entered{false};
    if (!entered.exchange(true)) {
        emit("status", "", "initializing: pump chunk entered l_pump");
    }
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
        // Bytecode was compiled at enqueue time on the service thread;
        // the fallback keeps any non-enqueue construction working.
        const std::string bytecode =
            state->bytecode.empty() ? compile_chunk(wrap_source(state->source)) : state->bytecode;
        state->source.clear();
        state->source.shrink_to_fit();

        const int original_top = lua_gettop(g_root);
        lua_State* T = lua_newthread(g_root);
        if (!T) {
            fail_run(state, "error", "Roblox refused to create a Lua execution thread.");
            return 0;
        }
        std::memset(reinterpret_cast<uint8_t*>(T) + 0x80, 0, 0x10);  // 0.750 reserved slots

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
        client_swap_proto_header(closure->l.p);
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

// Pump fault recorder: schedule_pump runs vendored VM code against the
// client global/thread objects; a wrong ported offset faults there and
// kills the process with no payload-log trace. This VEH (active only
// around schedule_pump) appends the faulting stage + RIP to
// %TEMP%\exeki-fault.log before the process dies.
const char* g_pump_stage = "";
volatile bool g_pump_fault_active = false;
bool g_pump_veh_installed = false;
// S8.44: record budget. The recorder runs in first-chance VEH context on
// arbitrary client threads; unbounded fopen-per-fault turned PID 19152's
// fault burst (149 lines/1s) into a handler stall/hang. Budget caps IO.
std::atomic<int> g_fault_records{0};
constexpr int kMaxFaultRecords = 25;

// Disarm on every warmup failure exit. Without this the permanent VEH
// stayed active with stage frozen at "spawn", so the next unrelated
// in-game C++ exception was logged as a pump spawn fault (fault-log
// noise through PID 17616, wrong tid/stage attribution).
void disarm_pump_faults() {
    g_pump_fault_active = false;
    g_pump_stage = "";
}

LONG CALLBACK pump_fault_handler(EXCEPTION_POINTERS* info) {
    if (!g_pump_fault_active || !info || !info->ExceptionRecord || !info->ContextRecord) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    // VC++ EH (0xE06D7363) and thread-exit (0x406D1388) exceptions are
    // routine process noise and are not logged. Hardware faults ARE
    // logged but no longer disarm the recorder: the old one-shot
    // disarm let an unrelated first fault (e.g. run2's setglobals
    // line) consume the only log slot and silently lose the real
    // fatal spawn crash. Every hardware fault while armed is recorded
    // with pid + wall-clock time so lines can be attributed across
    // back-to-back attaches. See log §8.24.
    const unsigned long code = static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode);
    // S8.44: record only genuine hardware faults, budgeted. Breakpoints
    // (0x80000003), DBG_* and other routine client exceptions previously
    // flooded the log and stalled faulting threads in fopen (PID 19152).
    if (code != 0xC0000005ul && code != 0xC000001Dul) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (g_fault_records.fetch_add(1, std::memory_order_relaxed) >= kMaxFaultRecords) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    // For AVs, ExceptionInformation[1] is the faulting address -- the
    // difference between a null/garbage deref (small/wild address) and
    // an instruction-fetch fault. RIP alone could not distinguish them
    // (PID 17548). Also snapshot 16 bytes at RIP when readable.
    uint64_t fault_addr = 0;
    if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        info->ExceptionRecord->NumberParameters >= 2) {
        fault_addr = static_cast<uint64_t>(info->ExceptionRecord->ExceptionInformation[1]);
    }
    char rip_bytes[40] = {};
    uint64_t rip_alloc_base = 0;
    {
        const uint64_t rip = info->ContextRecord->Rip;
        MEMORY_BASIC_INFORMATION mbi{};
        if (rip && VirtualQuery(reinterpret_cast<LPCVOID>(rip), &mbi, sizeof(mbi))) {
            rip_alloc_base = reinterpret_cast<uint64_t>(mbi.AllocationBase);
        }
        // S8.44: no direct RIP dereference -- the page can become
        // guard/noaccess between VirtualQuery and read, faulting the
        // handler itself (recursion/storm). rip_bytes stays "none".
    }
    const char* temp = std::getenv("TEMP");
    char path[280] = {};
    if (temp && *temp) {
        std::snprintf(path, sizeof(path), "%s\\exeki-fault.log", temp);
    } else {
        std::snprintf(path, sizeof(path), "C:\\Windows\\Temp\\exeki-fault.log");
    }
    SYSTEMTIME now{};
    GetLocalTime(&now);
    if (FILE* file = std::fopen(path, "a")) {
        std::fprintf(file, "pump-fault pid=%lu time=%02d:%02d:%02d stage=%s code=0x%08lX rip=0x%llX rsp=0x%llX tid=%lu fault_addr=0x%llX alloc=0x%llX rip_bytes=%s\n",
                     static_cast<unsigned long>(GetCurrentProcessId()),
                     static_cast<int>(now.wHour),
                     static_cast<int>(now.wMinute),
                     static_cast<int>(now.wSecond),
                     g_pump_stage ? g_pump_stage : "?",
                     static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode),
                     static_cast<unsigned long long>(info->ContextRecord->Rip),
                     static_cast<unsigned long long>(info->ContextRecord->Rsp),
                     static_cast<unsigned long>(GetCurrentThreadId()),
                     static_cast<unsigned long long>(fault_addr),
                     static_cast<unsigned long long>(rip_alloc_base),
                     rip_bytes[0] ? rip_bytes : "none");
        std::fclose(file);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// S8.33: dump the client global_State list fields the client VM's
// NEWCLOSURE upvalue tail inserts into ([global+0x98] head, sentinel
// at [global+0x80]). Pid 16804 (build 586b196) AV'd at client RVA
// 0x24896DA (mov [rax+0x10],rbx; rax=[global+0x98]==0) on a scheduler
// thread after invoke-call. Dumping after each pump step pinpoints
// which vendored-API step zeroes the head (if any) vs. pre-existing.
static void dump_global_lists(const char* tag, lua_State* th) {
    if (!th || !th->global) {
        emit("status", "", std::string("initializing: gdump ") + tag + " noglobal");
        return;
    }
    uint8_t* g = reinterpret_cast<uint8_t*>(th->global);
    auto q = [&](int off) {
        uint64_t v = 0;
        std::memcpy(&v, g + off, 8);
        return static_cast<unsigned long long>(v);
    };
    char buf[512] = {};
    std::snprintf(buf, sizeof(buf),
                  "initializing: gdump %s g=%llx th=%llx f40=%llx q80=%llx q88=%llx q90=%llx q98=%llx q1f0=%llx q330=%llx q688=%llx",
                  tag, static_cast<unsigned long long>(reinterpret_cast<uint64_t>(g)),
                  static_cast<unsigned long long>(reinterpret_cast<uint64_t>(th)),
                  q(0x40), q(0x80), q(0x88), q(0x90), q(0x98), q(0x1f0), q(0x330), q(0x688));
    emit("status", "", buf);
}

bool schedule_pump(lua_State* L, std::string& error) {
    // S8.28: loop-only chunk spawned directly (no wrapper closure,
    // no string/error branch, no constants) so its opcode set stays
    // within the recovered encoder mapping: GETGLOBAL, CALL,
    // JUMPIFNOT, JUMPBACK, RETURN. __exeki_pump is a host C function
    // with internal error handling; __exeki_wait is a copy of the
    // client task.wait function installed below (avoids GETTABLEKS).
    // S8.31: return-form so the spawned closure is the inner
    // non-vararg function (extracted host-side below), skipping the
    // main chunk's PREPVARARGS prologue that dies under the client
    // VM before the first host call.
    // S8.40 Step B2 control diagnostic: single CALL to a
    // client-native C closure (__exeki_wait = client's own
    // task.wait, f inside the client image). Step B (payload
    // __exeki_alive()) died 2/2 silently before entered l_alive.
    // Survival here incriminates payload-image f pointers
    // (call-target validation or C-closure header mismatch);
    // identical death incriminates CALL163/precall generally.
    // S8.41 Step B3: B2 survived to ready (PID 9532); inner kept,
    // cldump below diffs payload vs client C-closure headers.
    // S8.42 Step B4: diff showed stacksize/preload bytes swapped
    // vs client; lobject.h declaration order fixed this commit.
    // Inner back to Step B single payload CALL (__exeki_alive()).
    // S8.43 Step B5: B4 header bytes matched yet still died before
    // l_alive; f-swap patch below points alive f at task.wait's
    // image f to discriminate call-target validation vs env/q0/q8.
    static const char* pump_source =
        "return function()\n"
        "    return __exeki_alive()\n"
        "end\n";

    dump_global_lists("start", L);
    const int original_top = lua_gettop(L);
    lua_State* T = lua_newthread(L);
    if (!T) {
        error = "Roblox refused to create the scheduler thread.";
        return false;
    }
    std::memset(reinterpret_cast<uint8_t*>(T) + 0x80, 0, 0x10);  // 0.750 reserved slots
    dump_global_lists("newthread", T);
    g_pump_stage = "anchor";
    emit("status", "", "initializing: pump step newthread ok");

    int reference = LUA_REFNIL;
    if (!anchor_thread(L, reference)) {
        lua_settop(L, original_top);
        error = "Could not anchor the scheduler thread.";
        return false;
    }
    g_pump_stage = "configure";
    emit("status", "", "initializing: pump step anchor ok");
    dump_global_lists("anchor", T);

    if (!configure_extra_space(L, T, error)) {
        lua_settop(L, original_top);
        return false;
    }
    g_pump_stage = "sandbox";
    emit("status", "", "initializing: pump step configure ok");
    set_thread_capabilities(T);
    luaL_sandboxthread(T);
    g_pump_stage = "setglobals";
    emit("status", "", "initializing: pump step sandbox ok");
    dump_global_lists("sandbox", T);

    set_global(T, "__exeki_pump", l_pump, nullptr);
    set_global(T, "__exeki_status", l_status, nullptr);
    set_global(T, "__exeki_alive", l_alive, nullptr);
    dump_global_lists("setglobals", T);

    // Discriminator for task lookup: root API lookup, root raw content
    // scan, shadow binding result (entries copied, raw spawn member,
    // spawn readback through the shadow) and pump-thread API lookup.
    // The build stamp distinguishes the tested artifact from the
    // commit being inspected (probe/code mismatch, plan item 2).
    {
        lua_getglobal(L, "task");
        const bool root_task_direct = lua_istable(L, -1);
        lua_pop(L, 1);
        RawField root_raw_field;
        const bool root_raw_found = L->gt && raw_find_table_string(L->gt, "task", root_raw_field);
        const char* root_raw_state = !root_raw_found ? "missing"
            : (root_raw_field.value_tag == LUA_TTABLE ? "table" : "non-table");
        TaskBindingDiag diag;
        bind_task_shadow(L, T, &diag);
        lua_getglobal(T, "task");
        const bool thread_task_direct = lua_istable(T, -1);
        lua_pop(T, 1);
        const char* spawn_raw_state = !diag.spawn_raw_found ? "missing"
            : (diag.spawn_raw_tag == LUA_TFUNCTION ? "function" : "non-function");
        emit("status", "",
             std::string("initializing: task probe root_direct=") +
                 (root_task_direct ? "table" : "missing") +
                 " root_raw=" + root_raw_state +
                 " client_task=" + hex_off(diag.client_task) +
                 " spawn_raw=" + spawn_raw_state +
                 " spawn_tag=" + std::to_string(diag.spawn_raw_tag) +
                 " spawn_addr=" + hex_off(diag.spawn_addr) +
                 " thread_direct=" + (thread_task_direct ? "table" : "missing") +
                 " ensure=" + diag.probe +
                 " entries=" + std::to_string(diag.entries) +
                 " spawn_api=" + (diag.spawn_api ? "function" : "missing") +
                 " build=" __DATE__ " " __TIME__);
    }

    // S8.29 boundary markers: pid 15300 died silently in this window.
    g_pump_stage = "waitcopy";
    emit("status", "", "initializing: task wait-copy enter");
    // Copy client task.wait into T globals as __exeki_wait (S8.28):
    // the shadow probe above bound the client task table on T.
    lua_getglobal(T, "task");
    if (lua_istable(T, -1)) {
        lua_getfield(T, -1, "wait");
        if (lua_isfunction(T, -1)) {
            lua_setglobal(T, "__exeki_wait");
        } else {
            lua_pop(T, 1);
        }
    }
    lua_pop(T, 1);
    emit("status", "", "initializing: task wait-copy done");

    g_pump_stage = "compile";
    emit("status", "", "initializing: pump step compile enter");
    const std::string bytecode = compile_chunk(pump_source);
    g_pump_stage = "load";
    emit("status", "", "initializing: pump step compile ok");
    const int load_status = luau_load(T, "=exeki-boot", bytecode.data(), bytecode.size(), 0);
    lua_settop(L, original_top);
    if (load_status != LUA_OK) {
        const char* value = lua_tostring(T, -1);
        error = value ? value : "Luau rejected the scheduler chunk.";
        lua_pop(T, 1);
        return false;
    }
    g_pump_stage = "spawn";
    emit("status", "", "initializing: pump step load ok");
    dump_global_lists("loadok", T);

    Closure* closure = clvalue(T->top - 1);
    if (!closure || !closure->l.p) {
        lua_pop(T, 1);
        error = "Luau produced an invalid scheduler closure.";
        return false;
    }
    client_swap_proto_header(closure->l.p);
    set_proto_capabilities(closure->l.p);

    // S8.31: replace the loaded main closure on T's stack with its
    // inner non-vararg function closure, so the client VM never
    // executes the main chunk's LOP_PREPVARARGS prologue (unmapped
    // PREPVARARGS identification is only probable; every c511772
    // run died silently before l_alive). The inner function's first
    // instruction is GETGLOBAL __exeki_alive.
    emit("status", "", std::string("initializing: pump main sizep=") +
                             std::to_string(closure->l.p->sizep));
    if (closure->l.p->sizep > 0 && closure->l.p->p[0]) {
        Proto* inner = closure->l.p->p[0];
        lua_pop(T, 1);
        Closure* inner_cl = luaF_newLclosure(T, inner->nups, T->gt, inner);
        setclvalue(T, T->top, inner_cl);
        T->top++;
        closure = inner_cl;
        emit("status", "", "initializing: pump inner extracted");
        // S8.35: dump inner proto opening words (client-encoded stream
        // exactly as the client VM will execute it) for post-mortem
        // dispatch simulation if the chunk still dies silently.
        {
            char pbuf[512] = {};
            int pn = std::snprintf(pbuf, sizeof(pbuf),
                                   "initializing: pump inner words size=%d nups=%d:",
                                   inner->sizecode, inner->nups);
            const int lim = inner->sizecode < 12 ? inner->sizecode : 12;
            for (int wi = 0; wi < lim && pn > 0 && pn < (int)sizeof(pbuf); ++wi) {
                pn += std::snprintf(pbuf + pn, sizeof(pbuf) - pn, " %08x",
                                    (unsigned)reinterpret_cast<const uint32_t*>(inner->code)[wi]);
            }
            emit("status", "", pbuf);
            // S8.38: dump inner k tags + closure header bytes to
            // discriminate GETIMPORT/GETGLOBAL cache state and
            // precall-visible layout at the death point.
            char kbuf[512] = {};
            int kn = std::snprintf(kbuf, sizeof(kbuf), "initializing: pump inner ktags:");
            const int klim = inner->sizek < 8 ? inner->sizek : 8;
            for (int ki = 0; ki < klim && kn > 0 && kn < (int)sizeof(kbuf); ++ki) {
                uint32_t tag = 0;
                std::memcpy(&tag, reinterpret_cast<const uint8_t*>(inner->k) + ki * 16 + 12, 4);
                kn += std::snprintf(kbuf + kn, sizeof(kbuf) - kn, " k%d:t%u", ki, tag);
            }
            emit("status", "", kbuf);
            char cbuf[512] = {};
            int cn = std::snprintf(cbuf, sizeof(cbuf), "initializing: pump inner clbytes:");
            const uint8_t* clb = reinterpret_cast<const uint8_t*>(inner_cl);
            for (int bi = 0; bi < 32 && cn > 0 && cn < (int)sizeof(cbuf); ++bi) {
                cn += std::snprintf(cbuf + cn, sizeof(cbuf) - cn, " %02x", clb[bi]);
            }
            emit("status", "", cbuf);
        }
    }

    // S8.41 Step B3 diagnostic: raw C-closure header diff, payload
    // (__exeki_alive) vs client-native (__exeki_wait), dumped before
    // spawn so the surviving B2 inner still reaches ready. Client
    // pattern (spawn dump): q18 TString*, q20 == &field (encoded
    // NULL cont), q28 image f. Headers identical except f/env ->
    // call-target validation; any other field diff -> fix the
    // vendored initializer for that field.
    {
        auto dump_cclosure = [&](const char* gname, const char* tag) {
            lua_getglobal(T, gname);
            if (!lua_isfunction(T, -1)) {
                emit("status", "", std::string("initializing: cldump ") + tag + " not-function");
                lua_pop(T, 1);
                return;
            }
            TValue* slot = T->top - 1;
            const uint64_t addr = reinterpret_cast<uint64_t>(slot->value.gc);
            uint8_t raw[0x38] = {};
            uint64_t q[7] = {};
            const bool ok = addr && readable(addr, sizeof(raw)) && read_block(addr, raw, sizeof(raw));
            if (ok) std::memcpy(q, raw, sizeof(q));
            char buf[640] = {};
            std::snprintf(buf, sizeof(buf),
                          "initializing: cldump %s addr=0x%llx ok=%d isC=%u pre=%u stk=%u nup=%u q0=0x%llx q8=0x%llx env=0x%llx q18=0x%llx q20=0x%llx f20=0x%llx q28=0x%llx img=%d",
                          tag, static_cast<unsigned long long>(addr), ok ? 1 : 0,
                          ok ? raw[3] : 0, ok ? raw[4] : 0, ok ? raw[5] : 0, ok ? raw[6] : 0,
                          static_cast<unsigned long long>(q[0]), static_cast<unsigned long long>(q[1]),
                          static_cast<unsigned long long>(q[2]), static_cast<unsigned long long>(q[3]),
                          static_cast<unsigned long long>(q[4]),
                          static_cast<unsigned long long>(addr + 0x20),
                          static_cast<unsigned long long>(q[5]),
                          (ok && pointer_in_client_image(q[5])) ? 1 : 0);
            emit("status", "", buf);
            lua_pop(T, 1);
        };
        dump_cclosure("__exeki_alive", "alive(payload)");
        dump_cclosure("__exeki_wait", "wait(client)");
        // S8.42: verify q28 assignment landed at +0x28 (vs &l_alive).
        {
            auto fp = &l_alive;
            static_assert(sizeof(fp) == sizeof(uint64_t), "function pointer size");
            uint64_t expected_f = 0;
            std::memcpy(&expected_f, &fp, sizeof(expected_f));
            char fbuf[128] = {};
            std::snprintf(fbuf, sizeof(fbuf), "initializing: cldump alive-expected-f=0x%llx",
                          static_cast<unsigned long long>(expected_f));
            emit("status", "", fbuf);
        }
        // S8.43 Step B5 f-swap discriminator: point __exeki_alive's
        // f (+0x28) at task.wait's client-image f. Survival ->
        // precall accepts our header/env/gclist and gates only on
        // f in client image (call-target validation CONFIRMED ->
        // invert-control redesign). Death -> env or q0/q8 field
        // incriminated; extended cldump above shows the diff.
        {
            uint64_t image_f = 0;
            lua_getglobal(T, "__exeki_wait");
            if (lua_isfunction(T, -1)) {
                const uint64_t waddr = reinterpret_cast<uint64_t>((T->top - 1)->value.gc);
                if (waddr && readable(waddr + 0x28, sizeof(image_f))) {
                    read_block(waddr + 0x28, &image_f, sizeof(image_f));
                }
            }
            lua_pop(T, 1);
            uint64_t old_f = 0;
            lua_getglobal(T, "__exeki_alive");
            if (lua_isfunction(T, -1) && image_f) {
                const uint64_t aaddr = reinterpret_cast<uint64_t>((T->top - 1)->value.gc);
                if (aaddr && readable(aaddr + 0x28, sizeof(old_f))) {
                    read_block(aaddr + 0x28, &old_f, sizeof(old_f));
                    std::memcpy(reinterpret_cast<void*>(aaddr + 0x28), &image_f, sizeof(image_f));
                }
            }
            lua_pop(T, 1);
            char pbuf2[256] = {};
            std::snprintf(pbuf2, sizeof(pbuf2),
                          "initializing: cldump alive-f-patched from=0x%llx to=0x%llx",
                          static_cast<unsigned long long>(old_f),
                          static_cast<unsigned long long>(image_f));
            emit("status", "", pbuf2);
        }
    }

    // Post-load task/spawn state (plan item 1): after luau_load interned
    // the chunk constants, does the pump thread still resolve the
    // shadow-bound task table and its spawn member through the API?
    {
        lua_getglobal(T, "task");
        const bool post_load_task = lua_istable(T, -1);
        bool post_load_spawn = false;
        if (post_load_task) {
            lua_getfield(T, -1, "spawn");
            post_load_spawn = lua_isfunction(T, -1);
            lua_pop(T, 1);
        }
        lua_pop(T, 1);
        emit("status", "",
             std::string("initializing: task probe post-load task=") +
                 (post_load_task ? "table" : "missing") +
                 " spawn=" + (post_load_spawn ? "function" : "missing"));
    }

    dump_global_lists("preinvoke", T);
    if (!schedule_closure(T, "spawn", error)) return false;
    return true;
}

void warmup_loop() {
    using clock = std::chrono::steady_clock;
    const clock::time_point deadline = clock::now() + std::chrono::seconds(60);

    const clock::time_point started_at = clock::now();
    // Internal deadline: every scan/getter loop checks scan_aborted(), so a
    // slow attempt can no longer run past the 60s budget (the old code only
    // checked the deadline between attempts, producing 145s hangs).
    g_warmup_deadline = deadline;
    g_warmup_deadline_set = true;
    // Install the pump VEH at warmup entry (stage=scan) so faults during
    // find_script_context/find_lua_state are recorded too — previously
    // the handler only installed at schedule_pump, and scan-phase deaths
    // (e.g. PID 12396 stopping at attempt 5) left no trace at all.
    g_pump_stage = "scan";
    g_pump_fault_active = true;
    g_fault_records.store(0, std::memory_order_relaxed); // S8.44 per-attach budget
    if (!g_pump_veh_installed) {
        AddVectoredExceptionHandler(1, pump_fault_handler);
        g_pump_veh_installed = true;
    }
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
        // Attempt-start marker (throttled like the heartbeats): separates
        // "died inside find_script_context" from "died inside
        // find_lua_state" in the payload log (plan item 6; PID 13568
        // previously stopped at the initial locating line with no
        // attempt/elapsed record at all).
        {
            const clock::time_point attempt_now = clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(attempt_now - last_heartbeat).count() >= 2) {
                last_heartbeat = attempt_now;
                const auto attempt_elapsed =
                    std::chrono::duration_cast<std::chrono::seconds>(attempt_now - started_at).count();
                emit("status", "",
                     std::string("initializing: locating ScriptContext/Lua state (attempt ") +
                         std::to_string(attempt) + ", " + std::to_string(attempt_elapsed) + "s)...");
            }
        }
        const uint64_t script_context = find_script_context();
        if (script_context) {
            report_progress();
            lua_State* state = find_lua_state(script_context, report_progress);
            if (state) {
                if (!g_found_pump_compatible) {
                    // State found under a non-vendored layout (e.g. 0.750):
                    // the vendored VM would read/write the wrong fields and
                    // corrupt the client. Fail closed with the inferred
                    // offsets instead — they are the header-port input.
                    emit("status", "",
                         std::string("error: located the Lua state (") + g_found_layout_diag +
                             "), but it does not validate against the vendored VM headers' layout. "
                             "Refusing to schedule the pump on a mismatched layout (it would corrupt the client). "
                             "Port vendor/luau VM/src/lstate.h + global_State/mainthread to the offsets above and reattach.");
                    disarm_pump_faults();
                    return;
                }
                emit("status", "", "initializing: scheduling Lua pump...");

                g_root = state;
                std::string error;
                g_pump_stage = "newthread";
                g_pump_fault_active = true;
                // VEH installed once at warmup entry (stage=scan); kept
                // armed at stage=runtime after success to capture later
                // client-thread faults from our pump.
                const bool pumped = schedule_pump(state, error);
                if (pumped) {
                    g_pump_stage = "runtime";
                    g_ready.store(true);
                    emit("status", "", "ready");
                    return;
                }
                g_root = nullptr;
                disarm_pump_faults();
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
            const auto deadline_elapsed =
                std::chrono::duration_cast<std::chrono::seconds>(now - started_at).count();
            emit("status", "",
                 std::string("error: could not locate the Roblox Lua state (attempt ") +
                     std::to_string(attempt) + ", " + std::to_string(deadline_elapsed) +
                     "s, deadline reached). Join a game and attach again.");
            disarm_pump_faults();
            return;
        }
        for (int tick = 0; tick < 20 && !g_shutdown.load(); ++tick) {
            Sleep(50);
        }
    }
    // Shutdown exit (g_shutdown set while scanning): record the stop
    // point, then disarm so leftover stage/active state cannot
    // misattribute later in-game exceptions.
    {
        const auto shutdown_elapsed =
            std::chrono::duration_cast<std::chrono::seconds>(clock::now() - started_at).count();
        emit("status", "",
             std::string("initializing: scan stopped by shutdown (attempt ") +
                 std::to_string(attempt) + ", " + std::to_string(shutdown_elapsed) + "s).");
    }
    disarm_pump_faults();
}

}  // namespace

bool HostInitialize(const LaunchArgs& args, std::shared_ptr<Pipe> pipe, HostEmitter emitter, std::string& error) {
    if (g_warmup_started) {
        error = "The executor host is already initialized.";
        return false;
    }

    g_config.target_base = args.target_base;
    // A zero profile offset means "absent/unverified", not RVA 0: keep the
    // field zero so validators fail closed instead of pointing at the image
    // base (whose header bytes could pass the opcode distinct-count check).
    const auto from_rva = [&args](uint64_t offset) {
        return offset ? args.target_base + offset : uint64_t{0};
    };
    g_config.nil_object = from_rva(args.offset_nilobject);
    g_config.dummy_node = from_rva(args.offset_dummynode);
    g_config.opcode_table = from_rva(args.offset_opcode_table);
    g_config.get_lua_state = from_rva(args.offset_get_lua_state);
    g_config.whjs_vtable = from_rva(args.offset_whjs_vtable);
    g_config.task_scheduler = from_rva(args.offset_task_scheduler);
    g_config.luau_execute = from_rva(args.offset_luau_execute);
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
    g_sig_rejection_reported = false;
    g_found_pump_compatible = false;
    g_found_layout_diag.clear();
    g_warmup_deadline_set = false;
    // Fault recorder from here on (service + warmup), not just warmup:
    // service-loop faults before warmup previously left no trace.
    g_pump_stage = "service";
    g_pump_fault_active = true;
    g_fault_records.store(0, std::memory_order_relaxed); // S8.44 per-attach budget
    if (!g_pump_veh_installed) {
        AddVectoredExceptionHandler(1, pump_fault_handler);
        g_pump_veh_installed = true;
    }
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
    disarm_pump_faults();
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
    // Compile here, on the pipe service thread, not later in l_pump on
    // the client scheduler thread: compiler CPU must not jank the game
    // thread, and compile errors surface immediately as enqueue errors.
    try {
        state->bytecode = compile_chunk(wrap_source(source));
    } catch (const std::exception& exception) {
        error = std::string("Compile failed: ") + exception.what();
        return false;
    } catch (...) {
        error = "Compile failed.";
        return false;
    }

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

// Called from the vendored loader (lvmload.cpp) at section boundaries so
// a fault inside luau_load names the exact section in exeki-fault.log
// and the payload log shows the last section entered.
extern "C" void exeki_pump_stage(const char* stage) {
    exeki::g_pump_stage = stage;
    exeki::emit("status", "", std::string("initializing: pump step ") + (stage ? stage : "?"));
}
