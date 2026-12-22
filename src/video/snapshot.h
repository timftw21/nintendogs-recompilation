#pragma once
// Reads a video snapshot (version 2, written by system/observe.cpp, described in knowledge/snapshot_format.txt) back into the FrameInput the frame was composed from, so that a
// frame can be rendered again without the CPUs: `replay` and `gx --check` do.

#include <filesystem>
#include <memory>

#include "video/types.h"

namespace ndogs::video {

struct LoadedSnapshot {
    std::unique_ptr<FrameInput> input;
    u64 frame = 0, cycle = 0;
    std::string directory;
    u32 log_writes = 0, visible_writes = 0;   // the register log's records, and those of 2D registers on the visible lines
};

// Throws Failure naming the file that is missing or wrong, or a version other than 2.
LoadedSnapshot load_video_snapshot(const std::filesystem::path& directory);

}  // namespace ndogs::video
