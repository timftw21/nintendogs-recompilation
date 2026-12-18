#include "video/compare.h"

#include <algorithm>
#include <format>

namespace ndogs::video {

Difference compare_outputs(const FrameOutput& a, const FrameOutput& b) {
    Difference d;
    constexpr size_t pixels = kWidth * kHeight;
    for (int e = 0; e < 2; ++e) {
        if (a.screen[e].size() != pixels || b.screen[e].size() != pixels) d.invalid_size = true;
        const size_t common = std::min(a.screen[e].size(), b.screen[e].size());
        d.pixels[e] = static_cast<u32>(std::max(a.screen[e].size(), b.screen[e].size()) - common);
        for (size_t i = 0; i < common; ++i) {
            if (a.screen[e][i] == b.screen[e][i]) continue;
            ++d.pixels[e];
            const int x = static_cast<int>(i % kWidth), y = static_cast<int>(i / kWidth);
            int* box = d.box[e];
            if (box[0] < 0) box[0] = box[2] = x, box[1] = box[3] = y;
            box[0] = std::min(box[0], x), box[1] = std::min(box[1], y), box[2] = std::max(box[2], x), box[3] = std::max(box[3], y);
            if (d.example_count < 8) d.examples[d.example_count++] = {e, static_cast<u32>(x), static_cast<u32>(y), a.screen[e][i], b.screen[e][i]};
        }
    }
    auto differences = [&](const auto& x, const auto& y, size_t expected, bool optional) {
        if ((x.size() != expected && !(optional && x.empty())) || (y.size() != expected && !(optional && y.empty()))) d.invalid_size = true;
        const size_t common = std::min(x.size(), y.size());
        u32 count = static_cast<u32>(std::max(x.size(), y.size()) - common);
        for (size_t i = 0; i < common; ++i)
            if (x[i] != y[i]) ++count;
        return count;
    };
    d.pre_brightness = differences(a.pre_brightness, b.pre_brightness, pixels, false);
    d.vram_bytes = differences(a.vram_after_capture, b.vram_after_capture, kVramBytes, true);
    d.render3d = differences(a.render3d, b.render3d, pixels, true);
    d.flags = a.flags != b.flags;
    d.problems = a.problems.empty() != b.problems.empty();
    d.problem_text = !d.problems && a.problems != b.problems;
    d.sprite_limit = a.sprite_limit_lines[0] != b.sprite_limit_lines[0] || a.sprite_limit_lines[1] != b.sprite_limit_lines[1];
    return d;
}

std::string describe(const Difference& d) {
    std::string s = std::format("{} pixels on the top screen, {} on the bottom screen, {} of the composed screen before brightness, {} of the 3D image, {} VRAM bytes differ", d.pixels[0], d.pixels[1], d.pre_brightness, d.render3d, d.vram_bytes);
    if (d.flags) s += "; the problem flags differ";
    if (d.problems) s += "; one reports a problem";
    if (d.problem_text) s += ", different problems reported";
    if (d.invalid_size) s += ", invalid output size";
    if (d.sprite_limit) s += "; the sprite limit counts differ";
    if (d.example_count) {
        const Difference::Example& e = d.examples[0];
        s += std::format("; first: {} screen ({}, {}): the reference has 0x{:08x}, the other 0x{:08x}", e.screen == 0 ? "top" : "bottom", e.x, e.y, e.reference, e.other);
    }
    return s;
}

void write_json(JsonWriter& json, const Difference& d) {
    json.begin_object().field("differs", d.any());
    json.field("pixels_top", d.pixels[0]).field("pixels_bottom", d.pixels[1]).field("pixels_before_brightness", d.pre_brightness).field("pixels_3d_image", d.render3d).field("vram_bytes_after_capture", d.vram_bytes);
    json.field("problem_flags_differ", d.flags).field("problem_presence_differs", d.problems).field("problem_text_differs", d.problem_text).field("invalid_output_size", d.invalid_size).field("sprite_limit_counts_differ", d.sprite_limit);
    for (int e = 0; e < 2; ++e) {
        if (d.box[e][0] < 0) continue;
        json.key(e == 0 ? "bounding_box_top" : "bounding_box_bottom").begin_array();
        for (int k = 0; k < 4; ++k) json.value(d.box[e][k]);
        json.end_array();
    }
    json.key("first_differing_pixels").begin_array();
    for (u32 i = 0; i < d.example_count; ++i) {
        const Difference::Example& e = d.examples[i];
        json.begin_object().field("screen", e.screen == 0 ? "top" : "bottom").field("x", e.x).field("y", e.y).field("reference", std::format("0x{:08x}", e.reference)).field("other", std::format("0x{:08x}", e.other)).end_object();
    }
    json.end_array().end_object();
}

}  // namespace ndogs::video
