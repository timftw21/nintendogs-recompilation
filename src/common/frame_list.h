#pragma once
// Frame lists for options such as --screenshots and --frames: a comma list of N, A-B and A-B/STEP (frame numbers count from 1, as VBlanks do).

#include <charconv>
#include <set>
#include <string>

#include "common/bytes.h"

namespace ndogs {

inline std::set<u64> parse_frame_list(const std::string& text, const char* option) {
    std::set<u64> frames;
    // Account for tree nodes and bound the combined work of all ranges, including repeats.
    u64 remaining = (1ull << 28) / 64;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find(',', at);
        if (end == std::string::npos) end = text.size();
        const std::string item = text.substr(at, end - at);
        at = end + 1;
        if (item.empty() || end + 1 == text.size()) fail_usage("{}: empty frame list item", option);
        const size_t dash = item.find('-'), slash = item.find('/');
        auto number = [&](std::string_view field) {
            const bool hex = field.starts_with("0x") || field.starts_with("0X");
            if (hex) field.remove_prefix(2);
            u64 n = 0;
            const auto [p, ec] = std::from_chars(field.data(), field.data() + field.size(), n, hex ? 16 : 10);
            if (ec != std::errc{} || p != field.data() + field.size() || !n) fail_usage("{}: invalid frame list item '{}'", option, item);
            return n;
        };
        const std::string_view range(item);
        const u64 a = number(range.substr(0, dash));
        const u64 b = dash == item.npos ? a : number(range.substr(dash + 1, slash - dash - 1));
        const u64 step = slash == item.npos ? 1 : number(range.substr(slash + 1));
        if (b < a || (b - a) / step >= remaining) fail_usage("{}: reversed or oversized frame range '{}'", option, item);
        remaining -= 1 + (b - a) / step;
        for (u64 f = a;; f += step) {
            frames.insert(f);
            if (step > b - f) break;
        }
    }
    return frames;
}

}  // namespace ndogs
