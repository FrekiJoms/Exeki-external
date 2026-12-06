#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "lua.h"
#include "lualib.h"
#include "luacode.h"

namespace {
constexpr std::size_t kMaxInput = 6 * 1024 * 1024 + 4096;
constexpr std::size_t kMaxOutput = 1024 * 1024;
std::string run_id;
std::size_t output_bytes = 0;
bool output_truncated = false;

std::string json_escape(std::string_view input) {
    std::string result;
    result.reserve(input.size() + 16);
    for (std::size_t index = 0; index < input.size();) {
        const unsigned char c = static_cast<unsigned char>(input[index]);
        switch (c) {
        case '"': result += "\\\""; ++index; continue;
        case '\\': result += "\\\\"; ++index; continue;
        case '\n': result += "\\n"; ++index; continue;
        case '\r': result += "\\r"; ++index; continue;
        case '\t': result += "\\t"; ++index; continue;
        default:
            if (c < 0x20) { result += '?'; ++index; continue; }
        }
        if (c < 0x80) { result += static_cast<char>(c); ++index; continue; }
        const std::size_t length = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
        bool valid = length > 0 && index + length <= input.size();
        for (std::size_t offset = 1; valid && offset < length; ++offset) {
            const unsigned char continuation = static_cast<unsigned char>(input[index + offset]);
            valid = continuation >= 0x80 && continuation <= 0xBF;
        }
        if (valid && length == 3) {
            const unsigned char second = static_cast<unsigned char>(input[index + 1]);
            valid = !(c == 0xE0 && second < 0xA0) && !(c == 0xED && second >= 0xA0);
        }
        if (valid && length == 4) {
            const unsigned char second = static_cast<unsigned char>(input[index + 1]);
            valid = !(c == 0xF0 && second < 0x90) && !(c == 0xF4 && second > 0x8F);
        }
        if (valid) { result.append(input.substr(index, length)); index += length; }
        else { result += "\\ufffd"; ++index; }
    }
    return result;
}

void emit(std::string_view kind, std::string_view message) {
    std::cout << "{\"run_id\":\"" << json_escape(run_id)
              << "\",\"kind\":\"" << kind << "\",\"text\":\""
              << json_escape(message) << "\"}" << std::endl;
}

void emit_output(std::string_view kind, std::string_view message) {
    const std::size_t remaining = output_bytes < kMaxOutput ? kMaxOutput - output_bytes : 0;
    if (message.size() > remaining) {
        if (!output_truncated) {
            output_truncated = true;
            emit("warning", "Output limit reached; remaining output was discarded.");
        }
        return;
    }
    output_bytes += message.size();
    emit(kind, message);
}

std::string json_string_field(std::string_view json, std::string_view field) {
    const std::string key = "\"" + std::string(field) + "\"";
    std::size_t pos = json.find(key);
    if (pos == std::string_view::npos) return {};
    pos = json.find(':', pos + key.size());
    if (pos == std::string_view::npos) return {};
    pos = json.find('"', pos + 1);
    if (pos == std::string_view::npos) return {};
    ++pos;
    std::string value;
    while (pos < json.size()) {
        const char c = json[pos++];
        if (c == '"') return value;
        if (c != '\\') { value += c; continue; }
        if (pos >= json.size()) return {};
        switch (json[pos++]) {
        case '"': value += '"'; break;
        case '\\': value += '\\'; break;
        case '/': value += '/'; break;
        case 'b': value += '\b'; break;
        case 'f': value += '\f'; break;
        case 'n': value += '\n'; break;
        case 'r': value += '\r'; break;
        case 't': value += '\t'; break;
        case 'u':
            // serde_json emits UTF-8 for ordinary Unicode characters. Control
            // characters arrive escaped; retain a visible placeholder for any
            // remaining escaped code point rather than corrupting the frame.
            if (pos + 4 <= json.size()) pos += 4;
            value += '?';
            break;
        default: return {};
        }
    }
    return {};
}

void open_library(lua_State* state, const char* name, lua_CFunction function) {
    lua_pushcfunction(state, function, name);
    lua_pushstring(state, name);
    lua_call(state, 1, 0);
}

int exeki_print(lua_State* state) {
    const int count = lua_gettop(state);
    std::string line;
    for (int index = 1; index <= count; ++index) {
        if (index > 1) line += '\t';
        std::size_t length = 0;
        const char* value = luaL_tolstring(state, index, &length);
        if (value && line.size() < kMaxOutput) line.append(value, std::min(length, kMaxOutput - line.size()));
        lua_pop(state, 1);
        if (line.size() >= kMaxOutput) break;
    }
    emit_output("output", line);
    return 0;
}

int exeki_warning(lua_State* state) {
    const int count = lua_gettop(state);
    std::string line;
    for (int index = 1; index <= count; ++index) {
        if (index > 1) line += '\t';
        std::size_t length = 0;
        const char* value = luaL_tolstring(state, index, &length);
        if (value && line.size() < kMaxOutput) line.append(value, std::min(length, kMaxOutput - line.size()));
        lua_pop(state, 1);
    }
    emit_output("warning", line);
    return 0;
}

int exeki_loadstring(lua_State* state) {
    size_t length = 0;
    const char* source = luaL_checklstring(state, 1, &length);
    const char* chunkname = luaL_optstring(state, 2, "=loadstring");

    size_t bytecode_size = 0;
    char* bytecode = luau_compile(source, length, nullptr, &bytecode_size);
    if (!bytecode) {
        lua_pushnil(state);
        lua_pushstring(state, "loadstring: compile failed");
        return 2;
    }
    if (bytecode_size == 0) {
        std::free(bytecode);
        lua_pushnil(state);
        lua_pushstring(state, "loadstring: compiler returned no bytecode");
        return 2;
    }

    const int load_status = luau_load(state, chunkname, bytecode, bytecode_size, 0);
    std::free(bytecode);
    if (load_status != 0) {
        // stack: [..., errmsg]
        lua_pushnil(state);
        lua_insert(state, -2);  // [..., nil, errmsg]
        return 2;
    }
    return 1;
}

int exeki_httpget_unavailable(lua_State* state) {
    luaL_error(state,
        "HttpGet is unavailable in the local Exeki sandbox (no network). "
        "Run the source directly, or use Roblox attach mode for in-client HTTP.");
    return 0;
}

void remove_global(lua_State* state, const char* name) {
    lua_pushnil(state);
    lua_setglobal(state, name);
}

bool run_source(const std::string& source) {
    lua_State* state = luaL_newstate();
    if (!state) { emit("runtime_error", "Could not create Luau VM."); return false; }

    open_library(state, "", luaopen_base);
    open_library(state, "table", luaopen_table);
    open_library(state, "string", luaopen_string);
    open_library(state, "math", luaopen_math);
    open_library(state, "utf8", luaopen_utf8);
    open_library(state, "bit32", luaopen_bit32);
    remove_global(state, "dofile");
    remove_global(state, "loadfile");
    remove_global(state, "require");
    lua_pushcfunction(state, exeki_print, "print");
    lua_setglobal(state, "print");
    lua_pushcfunction(state, exeki_warning, "warn");
    lua_setglobal(state, "warn");
    lua_pushcfunction(state, exeki_loadstring, "loadstring");
    lua_setglobal(state, "loadstring");
    lua_pushcfunction(state, exeki_loadstring, "load");
    lua_setglobal(state, "load");
    lua_pushcfunction(state, exeki_httpget_unavailable, "HttpGet");
    lua_setglobal(state, "HttpGet");
    lua_pushcfunction(state, exeki_httpget_unavailable, "httpget");
    lua_setglobal(state, "httpget");
    // Stub game table so the common `game:HttpGet(...)` pattern produces a clear
    // error instead of "attempt to index nil with 'HttpGet'" in sandbox mode.
    lua_newtable(state);
    lua_pushcfunction(state, exeki_httpget_unavailable, "HttpGet");
    lua_setfield(state, -2, "HttpGet");
    lua_pushcfunction(state, exeki_httpget_unavailable, "httpget");
    lua_setfield(state, -2, "httpget");
    lua_setglobal(state, "game");
    luaL_sandbox(state);

    lua_State* thread = lua_newthread(state);
    luaL_sandboxthread(thread);
    std::size_t bytecode_size = 0;
    char* bytecode = luau_compile(source.data(), source.size(), nullptr, &bytecode_size);
    if (!bytecode || bytecode_size == 0) {
        emit("compile_error", "Luau compiler returned no bytecode.");
        if (bytecode) std::free(bytecode);
        lua_close(state);
        return false;
    }

    const int load_result = luau_load(thread, "@exeki", bytecode, bytecode_size, 0);
    std::free(bytecode);
    if (load_result != 0) {
        std::size_t length = 0;
        const char* error = lua_tolstring(thread, -1, &length);
        emit("compile_error", error ? std::string_view(error, length) : "Unable to load compiled Luau.");
        lua_close(state);
        return false;
    }

    const int result = lua_pcall(thread, 0, 0, 0);
    if (result != 0) {
        std::size_t length = 0;
        const char* error = lua_tolstring(thread, -1, &length);
        emit("runtime_error", error ? std::string_view(error, length) : "Luau execution failed.");
        lua_close(state);
        return false;
    }
    lua_close(state);
    return true;
}
} // namespace

int main() {
    std::string request;
    if (!std::getline(std::cin, request)) return 2;
    if (request.size() > kMaxInput) return 3;
    run_id = json_string_field(request, "run_id");
    const std::string source = json_string_field(request, "source");
    if (run_id.empty() || request.find("\"version\":1") == std::string::npos || request.find("\"kind\":\"run\"") == std::string::npos) {
        emit("runtime_error", "Invalid worker request or unsupported protocol version.");
        emit("completed", "");
        return 4;
    }
    const bool success = run_source(source);
    emit("completed", success ? "Script finished." : "Script ended with an error.");
    return success ? 0 : 1;
}
