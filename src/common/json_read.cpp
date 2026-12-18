#include "common/json_read.h"

#include <charconv>
#include <unordered_set>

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
    unsigned code_unit() {
        if (t.size() - at < 4) bad("short \\u escape");
        unsigned v = 0;
        const char* end = t.data() + at + 4;
        const auto [p, ec] = std::from_chars(end - 4, end, v, 16);
        if (ec != std::errc{} || p != end) bad("invalid \\u escape");
        at += 4;
        return v;
    }
    void unicode(std::string& out) {
        unsigned v = code_unit();
        if (v >= 0xD800 && v <= 0xDBFF) {
            if (t.substr(at, 2) != "\\u") bad("missing low surrogate");
            at += 2;
            const unsigned low = code_unit();
            if (low < 0xDC00 || low > 0xDFFF) bad("invalid low surrogate");
            v = 0x10000 + ((v - 0xD800) << 10) + (low - 0xDC00);
        } else if (v >= 0xDC00 && v <= 0xDFFF) bad("unexpected low surrogate");
        if (v < 0x80) {
            out += static_cast<char>(v);
            return;
        }
        const int extra = v < 0x800 ? 1 : v < 0x10000 ? 2 : 3;
        const unsigned prefix = extra == 1 ? 0xC0 : extra == 2 ? 0xE0 : 0xF0;
        out += static_cast<char>(prefix | (v >> (6 * extra)));
        for (int i = extra - 1; i >= 0; --i) out += static_cast<char>(0x80 | ((v >> (6 * i)) & 0x3F));
    }
    double number() {
        const size_t start = at;
        auto consume = [&](char c) { return at < t.size() && t[at] == c && (++at, true); };
        auto digits = [&] {
            const size_t first = at;
            while (at < t.size() && t[at] >= '0' && t[at] <= '9') ++at;
            if (first == at) bad("expected a digit");
        };
        consume('-');
        if (!consume('0')) digits();
        if (consume('.')) digits();
        if (consume('e') || consume('E')) {
            if (!consume('-')) consume('+');
            digits();
        }
        double v = 0;
        const auto [p, ec] = std::from_chars(t.data() + start, t.data() + at, v);
        if (ec != std::errc{} || p != t.data() + at) bad("number out of range");
        return v;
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
                    case 'u': unicode(out); break;
                    case '"': case '\\': case '/': out += e; break;
                    default: bad("unknown escape");
                }
            } else {
                if (static_cast<u8>(c) < 0x20) bad("unescaped control character");
                const size_t n = utf8_scalar_size(t.substr(at - 1));
                if (!n) bad("invalid UTF-8");
                out.append(t.substr(at - 1, n));
                at += n - 1;
            }
        }
        if (at >= t.size()) bad("unfinished string");
        ++at;
        return out;
    }
    JsonValue value(unsigned depth = 0) {
        if (depth > 128) bad("too deeply nested");
        space();
        if (at >= t.size()) bad("unexpected end");
        JsonValue v;
        const char c = t[at];
        if (c == '{') {
            ++at;
            v.kind = JsonValue::Kind::object;
            if (take('}')) return v;
            std::unordered_set<std::string> keys;
            do {
                space();
                std::string key = string();
                if (!keys.insert(key).second) bad("duplicate object key");
                expect(':');
                v.object.emplace_back(std::move(key), value(depth + 1));
            } while (take(','));
            expect('}');
        } else if (c == '[') {
            ++at;
            v.kind = JsonValue::Kind::array;
            if (take(']')) return v;
            do v.array.push_back(value(depth + 1));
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
            v.number = number();
            v.kind = JsonValue::Kind::number;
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
