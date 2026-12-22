#include "ui/layout.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace ndogs {

namespace {

struct Box {
    bool visible = false;
    float ox = 0, oy = 0;   // content position of the screen's (0, 0)
    float s = 1;            // content pixels per native pixel (1, or 0.5 for the small screen of a focus layout)
};

}  // namespace

Layout compute_layout(int window_width, int window_height, const LayoutSettings& st) {
    Layout out;
    out.window_width = window_width;
    out.window_height = window_height;
    constexpr float kW = 256, kH = 192;
    const float gap = static_cast<float>(std::max(0, st.gap));
    Box box[2];   // content placement of the top and the bottom screen
    float cw = kW, ch = kH;
    switch (st.kind) {
        case LayoutKind::vertical:
            box[0] = {true, 0, 0, 1};
            box[1] = {true, 0, kH + gap, 1};
            ch = 2 * kH + gap;
            break;
        case LayoutKind::horizontal:
            if (st.horizontal_top_right) {
                box[1] = {true, 0, 0, 1};
                box[0] = {true, kW + gap, 0, 1};
            } else {
                box[0] = {true, 0, 0, 1};
                box[1] = {true, kW + gap, 0, 1};
            }
            cw = 2 * kW + gap;
            break;
        case LayoutKind::focus: {
            const int large = st.focus_top ? 0 : 1, small = 1 - large;
            box[large] = {true, 0, 0, 1};
            box[small] = {true, kW + gap, 0, 0.5f};
            cw = kW + gap + kW / 2;
            break;
        }
        case LayoutKind::single:
            box[st.single_top ? 0 : 1] = {true, 0, 0, 1};
            break;
        case LayoutKind::separate:
            box[st.window == 0 ? 0 : 1] = {true, 0, 0, 1};
            break;
    }
    // Rotation of the content by quarter turns clockwise: a point (x, y) in a content of size (cw, ch) goes to (ch - y, x) for one turn, and so on.
    const int r = ((st.rotation % 4) + 4) % 4;
    const bool odd = (r & 1) != 0;
    const float rw = odd ? ch : cw, rh = odd ? cw : ch;
    auto rotate_point = [&](float x, float y, float& ox, float& oy) {
        switch (r) {
            case 0: ox = x, oy = y; break;
            case 1: ox = ch - y, oy = x; break;
            case 2: ox = cw - x, oy = ch - y; break;
            default: ox = y, oy = cw - x; break;
        }
    };
    auto rotate_vector = [&](float x, float y, float& ox, float& oy) {
        switch (r) {
            case 0: ox = x, oy = y; break;
            case 1: ox = -y, oy = x; break;
            case 2: ox = -x, oy = -y; break;
            default: ox = y, oy = -x; break;
        }
    };
    float scale = std::min(static_cast<float>(window_width) / rw, static_cast<float>(window_height) / rh);
    if (!(scale > 0)) scale = 0;
    if (st.integer_scale && scale >= 1) scale = std::floor(scale);
    const float offx = (static_cast<float>(window_width) - rw * scale) * 0.5f, offy = (static_cast<float>(window_height) - rh * scale) * 0.5f;
    const float snap_x = st.integer_scale && scale >= 1 ? std::floor(offx) : offx, snap_y = st.integer_scale && scale >= 1 ? std::floor(offy) : offy;
    out.scale = scale;
    for (int i = 0; i < 2; ++i) {
        if (!box[i].visible || scale <= 0) continue;
        ScreenPlacement& p = out.screen[i];
        p.visible = true;
        p.scale = scale * box[i].s;
        // The screen's corner (0, 0) and its two edge vectors in the content, rotated, then scaled into the window.
        float ox, oy, ux, uy, vx, vy;
        rotate_point(box[i].ox, box[i].oy, ox, oy);
        rotate_vector(box[i].s, 0, ux, uy);
        rotate_vector(0, box[i].s, vx, vy);
        // The origin of the unrotated corner may have turned into another corner of the rotated rectangle: the rectangle's own (0, 0) is the corner the axes start from.
        // Rotating the corner point (0, 0) gives that corner, since the rectangle turns with the content.
        p.origin[0] = snap_x + ox * scale, p.origin[1] = snap_y + oy * scale;
        p.axis_u[0] = ux * scale, p.axis_u[1] = uy * scale;
        p.axis_v[0] = vx * scale, p.axis_v[1] = vy * scale;
        // Per-pixel axes: they are the content axes per native pixel.
        (void)kW;
    }
    return out;
}

void layout_content_size(const LayoutSettings& st, int& width, int& height) {
    const int gap = std::max(0, st.gap);
    int w = 256, h = 192;
    switch (st.kind) {
        case LayoutKind::vertical: h = 2 * 192 + gap; break;
        case LayoutKind::horizontal: w = 2 * 256 + gap; break;
        case LayoutKind::focus: w = 256 + gap + 128; break;
        default: break;
    }
    if (st.rotation & 1) std::swap(w, h);
    width = w, height = h;
}

void screen_to_window(const ScreenPlacement& p, float u, float v, float& wx, float& wy) {
    wx = p.origin[0] + u * p.axis_u[0] + v * p.axis_v[0];
    wy = p.origin[1] + u * p.axis_u[1] + v * p.axis_v[1];
}

namespace {

bool solve(const ScreenPlacement& p, float wx, float wy, float& u, float& v) {
    if (!p.visible || !std::isfinite(wx) || !std::isfinite(wy)) return false;
    const float dx = wx - p.origin[0], dy = wy - p.origin[1];
    const float uu = p.axis_u[0] * p.axis_u[0] + p.axis_u[1] * p.axis_u[1], vv = p.axis_v[0] * p.axis_v[0] + p.axis_v[1] * p.axis_v[1];
    if (uu <= 0 || vv <= 0) return false;
    u = (dx * p.axis_u[0] + dy * p.axis_u[1]) / uu;
    v = (dx * p.axis_v[0] + dy * p.axis_v[1]) / vv;
    return true;
}

}  // namespace

bool window_to_screen(const ScreenPlacement& p, float wx, float wy, float& sx, float& sy) {
    float u, v;
    if (!solve(p, wx, wy, u, v)) return false;
    // axis vectors are per native pixel, so u and v are already in native pixels (u * |axis| is the window distance).
    if (u < 0 || v < 0 || u >= 256.0f || v >= 192.0f) return false;
    sx = u, sy = v;
    return true;
}

void window_to_screen_clamped(const ScreenPlacement& p, float wx, float wy, float& sx, float& sy) {
    float u = 0, v = 0;
    solve(p, wx, wy, u, v);
    sx = std::clamp(u, 0.0f, 255.999f);
    sy = std::clamp(v, 0.0f, 191.999f);
}

float mouse_pixel(float units, float density) { return std::floor(units * density) + 0.5f; }

float finger_pixel(float normalised, int pixels) { return normalised * static_cast<float>(std::max(0, pixels - 1)) + 0.5f; }

WindowRect screen_window_rect(const ScreenPlacement& p, float density_x, float density_y) {
    float x0, y0, x1, y1;
    screen_to_window(p, 0, 0, x0, y0);
    screen_to_window(p, 256, 192, x1, y1);
    // The pixels whose centres are between the edges, then the units that name them.
    auto interval = [](float a, float b, float density) {
        const float first = std::ceil(std::min(a, b) - 0.5f), end = std::ceil(std::max(a, b) - 0.5f);
        return std::pair{static_cast<int>(std::ceil(first / density)), static_cast<int>(std::ceil(end / density))};
    };
    const auto [x, right] = interval(x0, x1, density_x);
    const auto [y, bottom] = interval(y0, y1, density_y);
    return {x, y, std::max(1, right - x), std::max(1, bottom - y)};
}

LayoutKind next_layout(LayoutKind kind) {
    switch (kind) {
        case LayoutKind::vertical: return LayoutKind::horizontal;
        case LayoutKind::horizontal: return LayoutKind::focus;
        case LayoutKind::focus: return LayoutKind::single;
        case LayoutKind::single: return LayoutKind::separate;
        default: return LayoutKind::vertical;
    }
}

const char* layout_name(LayoutKind kind) {
    switch (kind) {
        case LayoutKind::vertical: return "vertical";
        case LayoutKind::horizontal: return "horizontal";
        case LayoutKind::focus: return "focus";
        case LayoutKind::single: return "single";
        default: return "separate";
    }
}

const char* filter_name(ScreenFilter f) { return f == ScreenFilter::nearest ? "nearest" : f == ScreenFilter::sharp_bilinear ? "sharp bilinear" : "bilinear"; }

}  // namespace ndogs
