// Isolated harness for vendored-VM sandbox/proxy and shadow-table semantics.
//
// This does NOT exercise the live Roblox client (that verification needs
// a fresh-process attach; see docs/Attach-Debugging-Log.md). It checks
// the vendored VM assumptions the payload's task-shadow binding relies
// on, against tables created entirely by the vendored VM:
//
//  1. luaL_sandboxthread proxy inheritance: a thread sandboxed after a
//     global `task` table was set resolves `task` and `task.spawn`
//     through the proxy __index chain.
//  2. Pointer-identity key miss: luaH_getstr with a byte-identical but
//     distinct TString object misses a present entry, while the
//     interned key hits. This reproduces, in miniature, the failure
//     class seen live (vendored lookup missing on client-created
//     tables, PIDs 21628/2184) without claiming to identify which of
//     bucket/identity/chain diverges in the client.
//  3. Shadow build: collecting string-keyed entries from a source table
//     by raw node walk, copying each TValue verbatim into a new table,
//     binding it as `task` in a sandboxed thread, then calling the
//     copied `spawn` through normal API lookup succeeds.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "lua.h"
#include "lualib.h"
#include "lobject.h"
#include "lstate.h"
#include "ltable.h"
#include "lstring.h"

#include <Roblox/Offsets.hpp>

namespace {

int g_failures = 0;
int g_spawn_calls = 0;
int g_spawn_arg = 0;

void check(bool condition, const char* name) {
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", name);
    if (!condition) ++g_failures;
}

int recording_spawn(lua_State* L) {
    ++g_spawn_calls;
    g_spawn_arg = static_cast<int>(lua_tointeger(L, 1));
    return 0;
}

int recording_noop(lua_State* L) {
    (void)L;
    return 0;
}

alignas(16) TValue local_nil_value{};
alignas(16) LuaNode local_dummy_node{};

void test_proxy_inheritance(lua_State* L) {
    lua_settop(L, 0);
    g_spawn_calls = 0;
    g_spawn_arg = 0;

    lua_newtable(L);
    lua_pushcfunction(L, &recording_spawn, "spawn");
    lua_setfield(L, -2, "spawn");
    lua_pushcfunction(L, &recording_noop, "wait");
    lua_setfield(L, -2, "wait");
    lua_setglobal(L, "task");

    lua_State* T = lua_newthread(L);
    luaL_sandboxthread(T);

    lua_getglobal(T, "task");
    check(lua_istable(T, -1), "proxy: sandboxed thread resolves task table");
    lua_getfield(T, -1, "spawn");
    check(lua_isfunction(T, -1), "proxy: task.spawn resolves through proxy");
    lua_remove(T, -2);
    lua_pushinteger(T, 42);
    check(lua_pcall(T, 1, 0, 0) == LUA_OK, "proxy: task.spawn callable");
    check(g_spawn_calls == 1 && g_spawn_arg == 42, "proxy: spawn received its argument");
    lua_settop(L, 0);
}

void test_duplicate_key_miss(lua_State* L) {
    lua_settop(L, 0);

    lua_newtable(L);
    lua_pushcfunction(L, &recording_noop, "spawn");
    lua_setfield(L, -2, "spawn");

    TString* real = luaS_new(L, "spawn");
    const size_t bytes = sizestring(5);
    char* dup_storage = static_cast<char*>(std::malloc(bytes));
    check(dup_storage != nullptr, "duplicate-key: allocation");
    if (!dup_storage) {
        lua_pop(L, 1);
        return;
    }
    std::memcpy(dup_storage, real, bytes);
    auto* dup = reinterpret_cast<TString*>(dup_storage);

    LuaTable* table = hvalue(L->top - 1);
    check(luaH_getstr(table, real) != luaO_nilobject, "duplicate-key: interned key hits");
    check(luaH_getstr(table, dup) == luaO_nilobject,
          "duplicate-key: distinct TString object with equal content misses");

    std::free(dup_storage);
    lua_pop(L, 1);
}

void test_shadow_from_raw_scan(lua_State* L) {
    lua_settop(L, 0);
    g_spawn_calls = 0;
    g_spawn_arg = 0;

    // Source "client" task table, kept anchored on L's stack for the
    // whole test so the copied closures stay reachable.
    lua_newtable(L);
    lua_pushcfunction(L, &recording_spawn, "spawn");
    lua_setfield(L, -2, "spawn");
    lua_pushcfunction(L, &recording_noop, "wait");
    lua_setfield(L, -2, "wait");
    lua_pushcfunction(L, &recording_noop, "defer");
    lua_setfield(L, -2, "defer");

    LuaTable* source = hvalue(L->top - 1);
    std::vector<std::pair<std::string, TValue>> entries;
    const int node_count = sizenode(source);
    for (int i = 0; i < node_count; ++i) {
        LuaNode* node = gnode(source, i);
        if (!ttisstring(gkey(node)) || ttisnil(gval(node))) continue;
        entries.push_back({getstr(tsvalue(gkey(node))), *gval(node)});
    }
    check(entries.size() == 3, "shadow: raw node walk collected all members");

    lua_State* T = lua_newthread(L);
    luaL_sandboxthread(T);
    lua_createtable(T, 0, 0);  // shadow
    for (const auto& entry : entries) {
        *T->top++ = entry.second;
        lua_setfield(T, -2, entry.first.c_str());
    }
    lua_setglobal(T, "task");

    lua_getglobal(T, "task");
    check(lua_istable(T, -1), "shadow: task resolves in sandboxed thread");
    lua_getfield(T, -1, "spawn");
    check(lua_isfunction(T, -1), "shadow: copied spawn resolves by API lookup");
    lua_remove(T, -2);
    lua_pushinteger(T, 7);
    check(lua_pcall(T, 1, 0, 0) == LUA_OK, "shadow: copied spawn callable");
    check(g_spawn_calls == 1 && g_spawn_arg == 7, "shadow: spawn received its argument");

    lua_getglobal(T, "task");
    lua_getfield(T, -1, "wait");
    check(lua_isfunction(T, -1), "shadow: copied wait resolves");
    lua_pop(T, 2);
    lua_getglobal(T, "task");
    lua_getfield(T, -1, "defer");
    check(lua_isfunction(T, -1), "shadow: copied defer resolves");
    lua_pop(T, 2);

    lua_settop(L, 0);
}

}  // namespace

// lvmload.cpp calls this payload hook at loader section boundaries. The
// harness never loads chunks; provide a no-op so exeki-luau-vm links
// standalone (CI run 49100173710: LNK2019 in exeki-sandbox-test only).
extern "C" void exeki_pump_stage(const char* stage) {
    (void)stage;
}

int main() {
    local_nil_value.tt = LUA_TNIL;
    local_dummy_node.val.tt = LUA_TNIL;
    local_dummy_node.key.tt = LUA_TDEADKEY;
    ExekiLuau::SetRuntimeOffsets(reinterpret_cast<uintptr_t>(&local_nil_value),
                                 reinterpret_cast<uintptr_t>(&local_dummy_node), 0, 0);

    lua_State* L = luaL_newstate();
    check(L != nullptr, "state: vendored luaL_newstate");
    if (!L) return 2;

    test_proxy_inheritance(L);
    test_duplicate_key_miss(L);
    test_shadow_from_raw_scan(L);

    // No lua_close: process exit reclaims the standalone state, and
    // closing would only exercise teardown paths irrelevant here.
    std::printf("%s (%d failure(s))\n", g_failures == 0 ? "ALL PASS" : "FAILURES", g_failures);
    return g_failures == 0 ? 0 : 1;
}
