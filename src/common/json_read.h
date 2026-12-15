#pragma once
// A small JSON reader for the hand-kept catalogues (knowledge/references.json): objects keep their key order, numbers are doubles, and errors name the byte offset.

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/bytes.h"

namespace ndogs {

struct JsonValue {
    enum class Kind { null, boolean, number, string, array, object };
    Kind kind = Kind::null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<JsonValue> array;
    std::vector<std::pair<std::string, JsonValue>> object;

    const JsonValue* find(std::string_view key) const {
        for (const auto& [k, v] : object)
            if (k == key) return &v;
        return nullptr;
    }
    bool is_null() const { return kind == Kind::null; }
    std::string str(std::string_view key, std::string fallback = {}) const {
        const JsonValue* v = find(key);
        return v && v->kind == Kind::string ? v->string : fallback;
    }
    double num(std::string_view key, double fallback = 0) const {
        const JsonValue* v = find(key);
        return v && v->kind == Kind::number ? v->number : fallback;
    }
    const std::vector<JsonValue>& list(std::string_view key) const {
        static const std::vector<JsonValue> none;
        const JsonValue* v = find(key);
        return v && v->kind == Kind::array ? v->array : none;
    }
};

// Parses a complete JSON document; throws Failure naming the offset on bad input.
JsonValue parse_json(std::string_view text);

}  // namespace ndogs
