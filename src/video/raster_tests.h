#pragma once
// Tests of the 3D pipeline (step 4 phase 2): hand-worked known answers for the geometry engine, a handful of rasteriser cases worked out from GBATEK's rules, and the differential test
// that holds the GPU rasteriser to the CPU reference on thousands of randomly built polygons that use every feature (all texture formats, toon, highlight, shadows, fog, edge marking,
// anti-aliasing, translucency, wireframe, the clear image, both depth modes). The differential test also runs the geometry engine, so the polygon lists are what the engine builds.

#include <functional>
#include <string>
#include <vector>

#include "common/selftest.h"
#include "video/types.h"
#include "video/video_tests.h"

namespace ndogs::video {

// Geometry engine known answers (gx --geometry and selftest). Each is reported to `check`.
void geometry_known_answer_tests(const CheckFn& check);
// Rasteriser known answers through `render` (reference or GPU).
void raster_known_answer_tests(const std::string& renderer, const VideoRenderer& render, const CheckFn& check);

struct DifferentialReport {
    u32 scenes = 0, polygons = 0, polygons_drawn_pixels = 0, differing_scenes = 0;
    u64 pixels_compared = 0, pixels_different = 0;
    // How many polygons of each kind the scenes held: the coverage of the test.
    u32 textured = 0, translucent = 0, wireframe = 0, shadow = 0, shadow_mask = 0, clipped_or_strip = 0, wbuffer_scenes = 0, aa_scenes = 0, edge_scenes = 0, fog_scenes = 0, toon_scenes = 0, highlight_scenes = 0,
        clear_image_scenes = 0, compressed = 0;
    std::string first_difference;
};
DifferentialReport raster_differential(const VideoRenderer& a, const VideoRenderer& b, u32 scenes, u32 first_seed);

}  // namespace ndogs::video
