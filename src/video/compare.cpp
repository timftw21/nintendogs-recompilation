#include "video/compare.h"

#include <algorithm>
#include <format>

namespace ndogs::video {

Difference compare_outputs(const FrameOutput& a, const FrameOutput& b) {
    Difference d;
    for (int e = 0; e < 2; ++e)
        for (u32 i = 0; i < kWidth * kHeight; ++i) {
            if (a.screen[e][i] == b.screen[e][i]) continue;
            ++d.pixels[e];
            const int x = static_cast<int>(i % kWidth), y = static_cast<int>(i / kWidth);
            int* box = d.box[e];
            if (box[0] < 0) box[0] = box[2] = x, box[1] = box[3] = y;
            box[0] = std::min(box[0], x), box[1] = std::min(box[1], y), box[2] = std::max(box[2], x), box[3] = std::max(box[3], y);
            if (d.example_count < 8) d.examples[d.example_count++] = {e, static_cast<u32>(x), static_cast<u32>(y), a.screen[e][i], b.screen[e][i]};
        }
    for (u32 i = 0; i < kWidth * kHeight; ++i)
        if (a.pre_brightness[i] != b.pre_brightness[i]) ++d.pre_brightness;
    if (a.vram_after_capture.size() != b.vram_after_capture.size()) d.vram_bytes = static_cast<u32>(std::max(a.vram_after_capture.size(), b.vram_after_capture.size()));
    else
        for (size_t i = 0; i < a.vram_after_capture.size(); ++i)
            if (a.vram_after_capture[i] != b.vram_after_capture[i]) ++d.vram_bytes;
    if (a.render3d.size() != b.render3d.size()) d.render3d = static_cast<u32>(std::max(a.render3d.size(), b.render3d.size()));
    else
        for (size_t i = 0; i < a.render3d.size(); ++i)
            if (a.render3d[i] != b.render3d[i]) ++d.render3d;
    d.flags = a.flags != b.flags;
    d.problems = a.problems.empty() != b.problems.empty();
    d.sprite_limit = a.sprite_limit_lines[0] != b.sprite_limit_lines[0] || a.sprite_limit_lines[1] != b.sprite_limit_lines[1];
    return d;
}

std::string describe(const Difference& d) {
    std::string s = std::format("{} pixels of engine A, {} of engine B, {} of the composed screen before brightness, {} of the 3D image, {} VRAM bytes differ", d.pixels[0], d.pixels[1], d.pre_brightness, d.render3d, d.vram_bytes);
    if (d.flags) s += "; the problem flags differ";
    if (d.problems) s += "; one reports a problem";
    if (d.sprite_limit) s += "; the sprite limit counts differ";
    if (d.example_count) {
        const Difference::Example& e = d.examples[0];
        s += std::format("; first: engine {} ({}, {}): the reference has 0x{:08x}, the other 0x{:08x}", e.engine == 0 ? 'A' : 'B', e.x, e.y, e.reference, e.other);
    }
    return s;
}

void write_json(JsonWriter& json, const Difference& d) {
    json.begin_object().field("differs", d.any());
    json.field("pixels_engine_a", d.pixels[0]).field("pixels_engine_b", d.pixels[1]).field("pixels_before_brightness", d.pre_brightness).field("pixels_3d_image", d.render3d).field("vram_bytes_after_capture", d.vram_bytes);
    json.field("problem_flags_differ", d.flags).field("problem_presence_differs", d.problems).field("sprite_limit_counts_differ", d.sprite_limit);
    for (int e = 0; e < 2; ++e) {
        if (d.box[e][0] < 0) continue;
        json.key(e == 0 ? "bounding_box_engine_a" : "bounding_box_engine_b").begin_array();
        for (int k = 0; k < 4; ++k) json.value(d.box[e][k]);
        json.end_array();
    }
    json.key("first_differing_pixels").begin_array();
    for (u32 i = 0; i < d.example_count; ++i) {
        const Difference::Example& e = d.examples[i];
        json.begin_object().field("engine", e.engine == 0 ? "A" : "B").field("x", e.x).field("y", e.y).field("reference", std::format("0x{:08x}", e.reference)).field("other", std::format("0x{:08x}", e.other)).end_object();
    }
    json.end_array().end_object();
}

}  // namespace ndogs::video
