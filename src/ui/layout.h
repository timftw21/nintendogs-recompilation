#pragma once
// Screen layouts (DESIGN.txt section 13): where the two physical screens go in a window and back. Pure geometry with no SDL or Vulkan in it, so that the forward transform (what the
// presenter draws) and the inverse (which screen pixel a pointer is over, for the stylus) are one definition and nintendogs-tool selftest checks them against each other.
//
// Content coordinates are native pixels: the arrangement of the screens before rotation and scaling, in units of one DS pixel (256x192 a screen). A layout is
//   vertical    top above bottom (the DS), `gap` pixels between
//   horizontal  side by side, the top screen left (or right with `horizontal_top_right`), `gap` between
//   focus       the large screen at native size and the small one at half size beside it (`gap` between); the bottom screen is large unless `focus_top`
//   single      one screen (the bottom unless `single_top`)
//   separate    each screen alone in its own window (`window` 0 shows the top, 1 the bottom)
// Rotation turns the whole arrangement by `rotation` quarter turns clockwise, then it is scaled to fit the window (aspect kept), by whole factors with `integer_scale`
// (never below 1 unless the content does not fit), and centred. A screen's placement maps its pixel (u, v), 0 <= u < 256 and 0 <= v < 192, to the window point
// origin + u * axis_u + v * axis_v: the axes are axis aligned, a rotated screen has them swapped.

#include <string>

#include "common/bytes.h"

namespace ndogs {

enum class LayoutKind : u8 { vertical, horizontal, focus, single, separate };
enum class ScreenFilter : u8 { nearest, sharp_bilinear, bilinear };

struct LayoutSettings {
    LayoutKind kind = LayoutKind::vertical;
    int rotation = 0;                 // quarter turns clockwise, 0-3
    int gap = 0;                      // native pixels between the screens
    bool horizontal_top_right = false;
    bool focus_top = false;           // focus: the top screen is the large one
    bool single_top = false;          // single: the top screen is shown
    bool integer_scale = false;
    ScreenFilter filter = ScreenFilter::nearest;
    int window = 0;                   // separate windows: which screen this window shows (0 top, 1 bottom)
};

struct ScreenPlacement {
    bool visible = false;
    float origin[2] = {0, 0}, axis_u[2] = {0, 0}, axis_v[2] = {0, 0};
    float scale = 0;                  // window pixels per native pixel
};

struct Layout {
    ScreenPlacement screen[2];        // [0] the physical top screen, [1] the physical bottom (touch) screen
    float scale = 0;                  // the factor the content was scaled by
    int window_width = 0, window_height = 0;
};

Layout compute_layout(int window_width, int window_height, const LayoutSettings& settings);
// The size of the arrangement in native pixels after rotation (what a window shows at scale 1): the unit the default window size is a multiple of.
void layout_content_size(const LayoutSettings& settings, int& width, int& height);

// The screen pixel under a window point (x and y in 0..256 and 0..192, fractional), or false when the point is outside the screen's rectangle.
bool window_to_screen(const ScreenPlacement& placement, float wx, float wy, float& sx, float& sy);
// The window point of a screen pixel's position (u, v are in native pixels; the pixel (x, y)'s centre is (x + 0.5, y + 0.5)).
void screen_to_window(const ScreenPlacement& placement, float u, float v, float& wx, float& wy);
// Like window_to_screen but for a stylus that is held down: the point is clamped into the rectangle, as a stylus cannot leave the screen.
void window_to_screen_clamped(const ScreenPlacement& placement, float wx, float wy, float& sx, float& sy);

// Where a pointer is, in window pixels, for the functions above. The presenter shows at each window pixel what lies under its centre, so a pointer that names a pixel stands for that pixel's
// centre (its corner belongs to the neighbour in a rotated layout, and often at a fractional scale). `units` is the position in SDL's window units, `density` the pixels per unit.
float mouse_pixel(float units, float density);
// The same for a finger, which SDL gives as 0 (the window's first pixel) to 1 (its last) of `pixels`.
float finger_pixel(float normalised, int pixels);
// The rectangle, in window units, of the pixels that show the screen: where the mouse is kept when it is confined.
struct WindowRect {
    int x = 0, y = 0, width = 0, height = 0;
};
WindowRect screen_window_rect(const ScreenPlacement& placement, float density_x, float density_y);

// The next layout in the hotkey cycle (vertical, horizontal, focus, single, separate), and the text for settings and messages.
LayoutKind next_layout(LayoutKind kind);
const char* layout_name(LayoutKind kind);
const char* filter_name(ScreenFilter filter);

}  // namespace ndogs
