#include "common/json_read.h"

#include <cstdlib>

namespace ndogs {

namespace {

struct Reader {
    std::string_view t;
    size_t at = 0;

    [[noreturn]] void bad(const char* what) const { fail("JSON: {} at byte {}", what, at); }
    void space() {
        while (at < t.size() && (t[at] == ' ' || t[at] == '\t' || t[at] == '\r' || t[at] == '\n')) ++at;
    }
    bool take(char c) {
        space();
        if (at < t.size() && t[at] == c) return ++at, true;
        return false;
    }
    void expect(char c) {
        if (!take(c)) bad("a different character is expected");
    }
    std::string string() {
        expect('"');
        std::string out;
        while (at < t.size() && t[at] != '"') {
            char c = t[at++];
            if (c == '\\') {
                if (at >= t.size()) bad("unfinished escape");
                const char e = t[at++];
                switch (e) {
                    case 'n': out += '\n'; break;
                    case 't': out += '\t'; break;
                    case 'r': out += '\r'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'u': {
                        if (at + 4 > t.size()) bad("short \\u escape");
                        const unsigned v = static_cast<unsigned>(std::strtoul(std::string(t.substr(at, 4)).c_str(), nullptr, 16));
                        at += 4;
                        if (v < 0x80) out += static_cast<char>(v);
                        else if (v < 0x800) out += static_cast<char>(0xC0 | (v >> 6)), out += static_cast<char>(0x80 | (v & 0x3F));
                        else out += static_cast<char>(0xE0 | (v >> 12)), out += static_cast<char>(0x80 | ((v >> 6) & 0x3F)), out += static_cast<char>(0x80 | (v & 0x3F));
                        break;
                    }
                    default: out += e; break;   // " \ /
                }
            } else {
                out += c;
            }
        }
        if (at >= t.size()) bad("unfinished string");
        ++at;
        return out;
    }
    JsonValue value() {
        space();
        if (at >= t.size()) bad("unexpected end");
        JsonValue v;
        const char c = t[at];
        if (c == '{') {
            ++at;
            v.kind = JsonValue::Kind::object;
            if (take('}')) return v;
            do {
                space();
                std::string key = string();
                expect(':');
                v.object.emplace_back(std::move(key), value());
            } while (take(','));
            expect('}');
        } else if (c == '[') {
            ++at;
            v.kind = JsonValue::Kind::array;
            if (take(']')) return v;
            do v.array.push_back(value());
            while (take(','));
            expect(']');
        } else if (c == '"') {
            v.kind = JsonValue::Kind::string;
            v.string = string();
        } else if (t.substr(at, 4) == "true") {
            v.kind = JsonValue::Kind::boolean, v.boolean = true, at += 4;
        } else if (t.substr(at, 5) == "false") {
            v.kind = JsonValue::Kind::boolean, at += 5;
        } else if (t.substr(at, 4) == "null") {
            at += 4;
        } else {
            char* end = nullptr;
            const std::string s(t.substr(at, 32));
            v.number = std::strtod(s.c_str(), &end);
            if (end == s.c_str()) bad("a value is expected");
            v.kind = JsonValue::Kind::number;
            at += static_cast<size_t>(end - s.c_str());
        }
        return v;
    }
};

}  // namespace

JsonValue parse_json(std::string_view text) {
    Reader r{text};
    JsonValue v = r.value();
    r.space();
    if (r.at != text.size()) r.bad("trailing characters");
    return v;
}

}  // namespace ndogs
