#pragma once
// The pixel-level comparison of two composers' outputs for one frame (gx --check, run --check-video).

#include <string>

#include "common/json.h"
#include "video/types.h"

namespace ndogs::video {

struct Difference {
    u32 pixels[2] = {};          // differing pixels on the top and bottom screens
    u32 pre_brightness = 0;      // differing pixels of engine A's composed screen before brightness
    u32 vram_bytes = 0;          // differing bytes of the VRAM after capture
    u32 render3d = 0;            // differing pixels of the 3D engine's image
    bool flags = false, problems = false, problem_text = false, invalid_size = false, sprite_limit = false;
    // The bounding box of the differing pixels per screen: x0, y0, x1, y1 (inclusive), -1 when none.
    int box[2][4] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    struct Example {
        int screen = 0;
        u32 x = 0, y = 0, reference = 0, other = 0;
    };
    Example examples[8];
    u32 example_count = 0;
    bool any() const { return pixels[0] || pixels[1] || pre_brightness || vram_bytes || render3d || flags || problems || problem_text || invalid_size || sprite_limit; }
};

Difference compare_outputs(const FrameOutput& reference, const FrameOutput& other);
std::string describe(const Difference& d);
void write_json(JsonWriter& json, const Difference& d);

}  // namespace ndogs::video
