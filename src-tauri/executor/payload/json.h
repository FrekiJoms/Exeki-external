#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace exeki::json {

struct Value {
    bool is_number = false;
    uint64_t number = 0;
    std::string string;
};

bool parse_object(std::string_view text, std::map<std::string, Value>& out, std::string& error);
std::string escape(std::string_view value);

}  // namespace exeki::json
