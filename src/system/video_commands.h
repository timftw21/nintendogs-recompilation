#pragma once
// The commands that work on the 2D video pipeline without the CPUs (DESIGN.txt section 4, step 4): `replay` renders a video snapshot, `gx --check` holds the GPU composer to the
// CPU reference. Both are headless and offscreen and print JSON (the tool writes the copy to data/local/reports).

#include <functional>
#include <string>
#include <vector>

#include "common/json.h"
#include "install/install.h"

namespace ndogs {

struct GxOptions {
    bool check = false;
    bool geometry = false;                // the geometry engine's known answers and the rasteriser's, on the CPU reference
    bool bench_dirty = false;             // measure the ways of finding the VRAM pages the CPUs wrote
    u64 frames = 0;                       // also run the game this many frames with both composers and compare every frame
    std::vector<std::string> snapshots;   // video snapshot directories to render with both composers and compare
    bool vk_validation = false;
};

struct ReplayOptions {
    std::string directory;
    std::string renderer = "gpu";   // gpu or reference
    std::string screen = "both";    // both, top, bottom, a, b
    std::string layer = "all";      // all, bg0, bg1, bg2, bg3, obj, backdrop
    bool vk_validation = false;
};

// `live` runs the game for `frames` frames with both composers and fills its JSON (the tool passes the run command; empty when the tool was built without the game).
int command_gx(const InstallPaths& paths, const GxOptions& options, const std::function<int(u64 frames, bool validation, JsonWriter&)>& live, JsonWriter& result);
int command_replay(const InstallPaths& paths, const ReplayOptions& options, JsonWriter& result);

}  // namespace ndogs
