#pragma once
// nintendogs-tool compare (DESIGN.txt section 8): image comparison per screen at 256x192 with masks and tolerances, and the reference catalogue (knowledge/references.json, DESIGN.txt
// section 6). Three forms:
//   compare A.png B.png [--tolerance n] [--out dir]           two screens, pixel by pixel
//   compare --refs knowledge/references.json --ours dir [--scene id,..] [--out dir]
//                                                              each catalogued reference against our frames: aligned on the scene (see references.cpp), compared per screen
//   compare --sheet dir --frames list --out file.png [--cols n]  a contact sheet of frames written by `run --screenshots`
// Each prints JSON (and data/local/reports/compare.json); exit 0: every comparison matches, 1: one differs or cannot be aligned, 2: usage.

#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "common/json.h"
#include "install/install.h"

namespace ndogs {

struct CompareOptions {
    std::vector<std::string> images;
    std::string refs, ours, out, scenes, sheet, frames, script, rect;   // rect: two images: only the rectangle x,y,w,h counts (the rest is masked)
    int tolerance = 0, cols = 4;
    bool reference_frames = false;   // --reference-frames: write the catalogue's reference frame numbers to <out>/reference_frames.txt (tools/melonds-frames --frames @file)
};

int command_compare(const InstallPaths& paths, const CompareOptions& options, JsonWriter& result);

// The frames of our run that the catalogue's scenes for `script` (empty: all) want as images: the union of their search windows (used by `run --screenshots refs`).
std::set<u64> reference_windows(const std::filesystem::path& refs, const std::string& script);

}  // namespace ndogs
