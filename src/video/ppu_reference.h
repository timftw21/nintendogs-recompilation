#pragma once
// The CPU reference for the two 2D engines and display capture (DESIGN.txt section 4; the brief of step 4 adds it to the one DESIGN asks for the 3D engine). A plain
// per-pixel implementation of GBATEK's rules, written to be read: the GPU composer (graphics/ppu_gpu.cpp) must equal it bit for bit on every frame (gx --check).

#include <string>
#include <vector>

#include "video/trace.h"
#include "video/types.h"

namespace ndogs::video {

// Composes both engines for one frame and, when `in.capture` is set, runs display capture into a copy of the VRAM. A feature the frame uses that is not implemented
// (the 3D layer before step 4's second phase, a bitmap OBJ with partial alpha, ...) is named in out.problems and the frame is not to be used.
void render_reference(const FrameInput& in, FrameOutput& out, Trace2D* trace2d = nullptr, Trace3D* trace3d = nullptr);

// Why the frame cannot be rendered exactly, from what the frame says before any pixel is composed (the input's own problems, a reserved BG mode, the 3D layer, a display mode or
// capture source that needs data the pipeline has not been given). Both composers refuse a frame that has any. Problems that depend on the pixels read are flagged while composing
// (FrameOutput::flags).
std::vector<std::string> frame_problems(const FrameInput& in);
// Whether the frame needs the 3D engine's image: engine A shows its 3D layer (BG0 with DISPCNT bit 3, or BG mode 6) on some line, or the capture takes the 3D screen.
bool frame_uses_3d(const FrameInput& in);
// The column of the 3D engine's image that column x of line y takes, on the screen and in a capture; from kWidth on it is transparent. GBATEK, DS 3D Final 2D Output: BG0HOFS scrolls the 3D layer through
// 512 columns, the image and then 256 transparent ones (melonDS GPU3D.cpp GetLine, which its capture uses too).
u32 column_3d(const FrameInput& in, u32 x, u32 y);

}  // namespace ndogs::video
