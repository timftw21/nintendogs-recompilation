#pragma once
// The 3D rendering engine's CPU reference (DESIGN.txt section 4, step 4 phase 2): the polygon list a SWAP_BUFFERS handed over, drawn into a 256x192 image of 6-bit colour and 5-bit
// alpha (r | g << 8 | b << 16 | a << 24), the form the 2D engine reads it in. The GPU rasteriser (graphics/raster3d_gpu.cpp, shaders/r3d_*.comp) must equal it bit for bit.

#include <vector>

#include "video/gx.h"
#include "video/trace.h"
#include "video/types.h"

namespace ndogs::video {

// Draws the frame. Textures and the clear image are read through `in`'s VRAM and its page map at scanline 0 (the texture and texture palette regions).
// When `pages_read` is given, the 4 KiB pages of the VRAM array the texture, texture palette and clear image reads touched are marked in it (bit i of word i / 64), as the 2D side does
// (FrameOutput::vram_pages_read): VRAM written on those pages while the frame's lines go by makes the frame's picture uncertain.
void render_3d_reference(const std::vector<gx::Polygon>& polygons, const gx::RenderRegisters& regs, const FrameInput& in, std::vector<u32>& out, u64* pages_read = nullptr, Trace3D* trace = nullptr);

// The shadow stencil state across scanlines. melonDS carries the stencil row and a "the last polygon was a shadow mask" flag from one scanline to the next (GPU3D_Soft.cpp
// RenderShadowMaskScanline: the row is cleared only when the previous polygon drawn was not a mask), and both composers here clear the row at the start of every scanline (the GPU
// rasteriser draws scanlines independently, and what the hardware does is not known). The flag depends only on the polygon list, so the lines where the two models can differ are found
// from the list alone: a scanline whose first shadow mask comes while the flag is still set from an earlier scanline (melonDS would not clear the row, and the mask would add to the
// stale stencil of two scanlines before), and a scanline where a shadow polygon is drawn before any mask of that scanline (melonDS would read that stale row).
struct ShadowCarry {
    u32 polygons = 0;                 // shadow masks and shadow polygons in the list
    u32 lines_with_carried_mask = 0;  // lines whose first mask comes with the flag set from an earlier line
    u32 lines_reading_stale_row = 0;  // lines where a shadow polygon comes before every mask of the line
    s32 first_line = -1;
    bool any() const { return lines_with_carried_mask + lines_reading_stale_row != 0; }
};
ShadowCarry shadow_stencil_carry(const std::vector<gx::Polygon>& polygons);

// What a frame of 3D needs from the 2D side to decide whether it can be drawn (nothing yet: every feature the hardware has is drawn).
}  // namespace ndogs::video
