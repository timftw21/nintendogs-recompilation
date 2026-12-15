#pragma once
// nintendogs-tool frame (DESIGN.txt section 8): reads a frame capture (the snapshot format of knowledge/snapshot_format.txt, written by `run --capture` or `run --snapshot`) and takes it
// apart: both engines' per-line register state, the palette and OAM versions, every polygon with its attributes, the problems the CPU reference finds, and with --pixel the path of one
// pixel through the layers, the 3D polygons that reached it and the texels that coloured it.
//   frame <capture dir> [--polygons] [--lines]
//   frame <capture dir> --pixel top|bottom|a|b,x,y

#include <string>

#include "common/json.h"
#include "install/install.h"

namespace ndogs {

struct FrameOptions {
    std::string directory, pixel;
    bool polygons = false, lines = false;
};

int command_frame(const InstallPaths& paths, const FrameOptions& options, JsonWriter& result);

}  // namespace ndogs
