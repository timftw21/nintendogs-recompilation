#pragma once
// Pixel traces for `nintendogs-tool frame --pixel` (DESIGN.txt section 8): what the CPU reference decided for one pixel of one screen, layer by layer, and for the 3D engine's pixel under it,
// polygon by polygon. The reference fills these while it renders; nothing else reads them.

#include <string>
#include <vector>

#include "common/bytes.h"

namespace ndogs::video {

// One polygon's scanline reaching the traced 3D pixel, in the order the engine drew them.
struct Trace3DEvent {
    u32 polygon = 0;          // index in the frame's polygon list
    std::string what;         // what happened to the pixel
    u32 attr = 0, texparam = 0, texpal = 0;
    s32 z = 0, dst_z = 0;     // the polygon's depth at the pixel; the depth buffer's value it was tested against
    u32 vr = 0, vg = 0, vb = 0;   // the interpolated vertex colour, 6-bit
    s32 s = 0, t = 0;         // the interpolated texture coordinate (12.4 fixed point texels)
    u32 texel = 0, texel_alpha = 0;   // the texture lookup's 15-bit colour and 5-bit alpha (0 when the polygon is not textured)
    u32 colour = 0, alpha = 0;        // the polygon's pixel after texturing, lighting and blending with the vertex colour (6-bit r | g << 8 | b << 16), and its alpha (5-bit)
};

struct Trace3D {
    s32 x = 0, y = 0;                 // the traced pixel (the 3D engine's image has the screen's size)
    bool recorded = false;
    std::vector<Trace3DEvent> events;
    void reset() { recorded = false; events.clear(); final_pixel = 0; }
    u32 final_pixel = 0;              // the engine's output at the pixel: r | g << 8 | b << 16 | alpha << 24 (6-bit colour, 5-bit alpha)
};

// One engine's decision for one pixel.
struct Trace2D {
    int engine = 0;                   // 0 A, 1 B
    s32 x = 0, y = 0;
    bool recorded = false;
    u32 dispcnt = 0, window_control = 0, bldcnt = 0, bldalpha = 0, bldy = 0, master_bright = 0;
    struct Layer {
        const char* name = "";
        bool enabled = false;         // DISPCNT enables it (and, for the OBJ layer, a sprite covers the pixel)
        bool allowed = true;          // the window control lets it show at the pixel
        bool opaque = false;          // it has a pixel here
        u32 priority = 0, colour = 0; // BGxCNT priority (OBJ: the sprite's); the 6-bit colour
        bool semi = false;            // OBJ: semi-transparent or a bitmap sprite
        u32 eva = 0;                  // OBJ: a bitmap sprite's own blend weight (0: BLDALPHA's)
        u32 alpha3d = 0;              // BG0 of engine A as the 3D layer: the 3D pixel's alpha (0: transparent)
    } layers[6];                      // BG0-BG3, OBJ, backdrop
    int top = 5, second = 5;          // the two topmost layers (indices into `layers`)
    std::string decision;             // which rule produced the colour
    u32 composed = 0;                 // the 6-bit result before master brightness (r | g << 8 | b << 16)
    u32 final_pixel = 0;              // the 8-bit pixel after master brightness (0xAABBGGRR as the PNGs hold it)
};

}  // namespace ndogs::video
