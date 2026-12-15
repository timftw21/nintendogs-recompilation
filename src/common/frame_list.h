#pragma once
// Frame lists for options such as --screenshots and --frames: a comma list of N, A-B and A-B/STEP (frame numbers count from 1, as VBlanks do).

#include <set>
#include <string>

#include "common/bytes.h"

namespace ndogs {

inline std::set<u64> parse_frame_list(const std::string& text, const char* option) {
    std::set<u64> frames;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find(',', at);
        if (end == std::string::npos) end = text.size();
        const std::string item = text.substr(at, end - at);
        at = end + 1;
        if (item.empty()) continue;
        const size_t dash = item.find('-'), slash = item.find('/');
        char* stop = nullptr;
        const u64 a = std::strtoull(item.c_str(), &stop, 0);
        u64 b = a, step = 1;
        bool ok = stop && a >= 1 && (*stop == 0 || *stop == '-');
        if (ok && dash != std::string::npos) {
            const std::string upper = item.substr(dash + 1, slash == std::string::npos ? std::string::npos : slash - dash - 1);
            b = std::strtoull(upper.c_str(), &stop, 0);
            ok = stop && *stop == 0 && !upper.empty() && b >= a;
            if (ok && slash != std::string::npos) {
                const std::string s = item.substr(slash + 1);
                step = std::strtoull(s.c_str(), &stop, 0);
                ok = stop && *stop == 0 && !s.empty() && step >= 1;
            }
        }
        if (!ok) fail("{}: '{}' is not a frame, a range A-B or a range with a step A-B/STEP (frames count from 1)", option, item);
        for (u64 f = a; f <= b; f += step) frames.insert(f);
    }
    return frames;
}

}  // namespace ndogs
