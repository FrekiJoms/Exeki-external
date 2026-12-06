#include "json.h"

#include <cctype>
#include <cstdio>
#include <limits>

namespace exeki::json {
namespace {

void append_utf8(std::string& out, uint32_t codepoint) {
    if (codepoint <= 0x7F) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}

bool parse_hex4(std::string_view text, size_t& cursor, uint32_t& value) {
    if (cursor + 4 > text.size()) return false;
    value = 0;
    for (int index = 0; index < 4; ++index) {
        const char ch = text[cursor++];
        value <<= 4;
        if (ch >= '0' && ch <= '9') value |= static_cast<uint32_t>(ch - '0');
        else if (ch >= 'a' && ch <= 'f') value |= static_cast<uint32_t>(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') value |= static_cast<uint32_t>(ch - 'A' + 10);
        else return false;
    }
    return true;
}

bool parse_string(std::string_view text, size_t& cursor, std::string& value, std::string& error) {
    if (cursor >= text.size() || text[cursor] != '"') {
        error = "expected a string";
        return false;
    }
    ++cursor;
    value.clear();
    while (cursor < text.size()) {
        const char ch = text[cursor++];
        if (ch == '"') return true;
        if (static_cast<unsigned char>(ch) < 0x20) {
            error = "control character in string";
            return false;
        }
        if (ch != '\\') {
            value.push_back(ch);
            continue;
        }
        if (cursor >= text.size()) {
            error = "truncated escape";
            return false;
        }
        const char escaped = text[cursor++];
        switch (escaped) {
            case '"': value.push_back('"'); break;
            case '\\': value.push_back('\\'); break;
            case '/': value.push_back('/'); break;
            case 'b': value.push_back('\b'); break;
            case 'f': value.push_back('\f'); break;
            case 'n': value.push_back('\n'); break;
            case 'r': value.push_back('\r'); break;
            case 't': value.push_back('\t'); break;
            case 'u': {
                uint32_t codepoint = 0;
                if (!parse_hex4(text, cursor, codepoint)) {
                    error = "invalid \\u escape";
                    return false;
                }
                if (codepoint >= 0xD800 && codepoint <= 0xDBFF) {
                    if (cursor + 2 > text.size() || text[cursor] != '\\' || text[cursor + 1] != 'u') {
                        error = "unpaired surrogate";
                        return false;
                    }
                    cursor += 2;
                    uint32_t low = 0;
                    if (!parse_hex4(text, cursor, low) || low < 0xDC00 || low > 0xDFFF) {
                        error = "invalid low surrogate";
                        return false;
                    }
                    codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00);
                } else if (codepoint >= 0xDC00 && codepoint <= 0xDFFF) {
                    error = "unpaired surrogate";
                    return false;
                }
                append_utf8(value, codepoint);
                break;
            }
            default:
                error = "unknown escape";
                return false;
        }
    }
    error = "unterminated string";
    return false;
}

bool parse_number(std::string_view text, size_t& cursor, uint64_t& value, std::string& error) {
    const size_t start = cursor;
    if (cursor < text.size() && text[cursor] == '-') {
        error = "negative numbers are not supported";
        return false;
    }
    uint64_t result = 0;
    bool any = false;
    while (cursor < text.size() && std::isdigit(static_cast<unsigned char>(text[cursor]))) {
        any = true;
        const uint64_t digit = static_cast<uint64_t>(text[cursor] - '0');
        if (result > (std::numeric_limits<uint64_t>::max() - digit) / 10) {
            error = "number overflow";
            return false;
        }
        result = result * 10 + digit;
        ++cursor;
    }
    if (!any) {
        error = "expected a number";
        return false;
    }
    if (cursor < text.size() && (text[cursor] == '.' || text[cursor] == 'e' || text[cursor] == 'E')) {
        error = "only integer numbers are supported";
        return false;
    }
    (void)start;
    value = result;
    return true;
}

void skip_whitespace(std::string_view text, size_t& cursor) {
    while (cursor < text.size() && (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '\r' || text[cursor] == '\n')) {
        ++cursor;
    }
}

}  // namespace

bool parse_object(std::string_view text, std::map<std::string, Value>& out, std::string& error) {
    out.clear();
    size_t cursor = 0;
    skip_whitespace(text, cursor);
    if (cursor >= text.size() || text[cursor] != '{') {
        error = "expected an object";
        return false;
    }
    ++cursor;
    skip_whitespace(text, cursor);
    if (cursor < text.size() && text[cursor] == '}') {
        ++cursor;
        skip_whitespace(text, cursor);
        return cursor == text.size();
    }

    while (cursor < text.size()) {
        std::string key;
        if (!parse_string(text, cursor, key, error)) return false;
        skip_whitespace(text, cursor);
        if (cursor >= text.size() || text[cursor] != ':') {
            error = "expected ':'";
            return false;
        }
        ++cursor;
        skip_whitespace(text, cursor);

        Value value;
        if (cursor < text.size() && text[cursor] == '"') {
            value.is_number = false;
            if (!parse_string(text, cursor, value.string, error)) return false;
        } else {
            value.is_number = true;
            if (!parse_number(text, cursor, value.number, error)) return false;
        }
        out[key] = std::move(value);

        skip_whitespace(text, cursor);
        if (cursor >= text.size()) {
            error = "unterminated object";
            return false;
        }
        if (text[cursor] == ',') {
            ++cursor;
            skip_whitespace(text, cursor);
            continue;
        }
        if (text[cursor] == '}') {
            ++cursor;
            skip_whitespace(text, cursor);
            if (cursor != text.size()) {
                error = "trailing data after object";
                return false;
            }
            return true;
        }
        error = "expected ',' or '}'";
        return false;
    }
    error = "unterminated object";
    return false;
}

std::string escape(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 16);
    for (const char ch : value) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(ch)));
                    out += buffer;
                } else {
                    out.push_back(ch);
                }
        }
    }
    return out;
}

}  // namespace exeki::json
