// Self tests of the window side that need no window (DESIGN.txt sections 8, 13 and 14): the layouts' forward and inverse transforms, the stylus's interpolation and tap rules, the pacer's
// clock mapping, the live input ring and the save writer. Every expected value is computed here by hand from the definitions in the headers, never from the code under test.

#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <thread>

#include <imgui.h>
#include <imgui_internal.h>

#include "common/file.h"
#include "common/local_time.h"
#include "common/selftest.h"
#include "system/host.h"
#include "system/live_input.h"
#include "system/machine.h"
#include "system/pacer.h"
#include "system/save_file.h"
#include "system/devices.h"
#include "ui/layout.h"
#include "ui/mic_capture.h"
#include "ui/overlay.h"
#include "ui/pen_track.h"
#include "ui/play_end.h"
#include "ui/pointer.h"
#include "ui/settings.h"

namespace ndogs {

namespace {

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

// The window point and back for a handful of pixels of a placement.
bool round_trips(const ScreenPlacement& p) {
    if (!p.visible) return true;
    const int xs[] = {0, 1, 100, 128, 254, 255}, ys[] = {0, 1, 95, 190, 191};
    for (int x : xs)
        for (int y : ys) {
            float wx, wy, sx, sy;
            screen_to_window(p, static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, wx, wy);
            if (!window_to_screen(p, wx, wy, sx, sy) || !near(sx, static_cast<float>(x) + 0.5f) || !near(sy, static_cast<float>(y) + 0.5f)) return false;
        }
    return true;
}

}  // namespace

void ui_selftests(const CheckFn& check) {
    // ---- layouts: forward and inverse transforms (DESIGN.txt section 13)
    {
        u32 combos = 0, bad_round_trip = 0, overlaps = 0, non_integer = 0, outside = 0;
        const LayoutKind kinds[] = {LayoutKind::vertical, LayoutKind::horizontal, LayoutKind::focus, LayoutKind::single, LayoutKind::separate};
        const int sizes[][2] = {{1280, 720}, {640, 960}, {500, 300}, {2560, 1440}};
        for (LayoutKind kind : kinds)
            for (int rotation = 0; rotation < 4; ++rotation)
                for (int gap : {0, 6, 21})
                    for (bool integer : {false, true})
                        for (int variant = 0; variant < 2; ++variant)
                            for (const auto& size : sizes) {
                                LayoutSettings st;
                                st.kind = kind, st.rotation = rotation, st.gap = gap, st.integer_scale = integer;
                                st.horizontal_top_right = st.focus_top = st.single_top = variant == 1;
                                st.window = variant;
                                const Layout l = compute_layout(size[0], size[1], st);
                                ++combos;
                                for (int i = 0; i < 2; ++i) {
                                    if (!round_trips(l.screen[i])) ++bad_round_trip;
                                    if (l.screen[i].visible) {
                                        for (int corner = 0; corner < 4; ++corner) {
                                            float wx, wy;
                                            screen_to_window(l.screen[i], (corner & 1) ? 256.0f : 0.0f, (corner & 2) ? 192.0f : 0.0f, wx, wy);
                                            if (wx < -0.01f || wy < -0.01f || wx > static_cast<float>(size[0]) + 0.01f || wy > static_cast<float>(size[1]) + 0.01f) ++outside;
                                        }
                                    }
                                }
                                if (integer && l.scale >= 1 && !near(l.scale, std::floor(l.scale))) ++non_integer;
                                // No window point belongs to both screens.
                                for (int x = 0; x < size[0]; x += 37)
                                    for (int y = 0; y < size[1]; y += 29) {
                                        float a, b;
                                        if (window_to_screen(l.screen[0], static_cast<float>(x), static_cast<float>(y), a, b) && window_to_screen(l.screen[1], static_cast<float>(x), static_cast<float>(y), a, b)) ++overlaps;
                                    }
                            }
        check(std::format("layouts: {} combinations (every layout, all four rotations, gaps 0, 6 and 21, integer scaling or not, both variants, four window sizes): every screen pixel's window point maps back to the pixel", combos), bad_round_trip == 0);
        check("layouts: a screen's four corners are inside the window, and no window point is on both screens", outside == 0 && overlaps == 0);
        {
            bool sizes_agree = true;
            for (LayoutKind kind : kinds)
                for (int rotation = 0; rotation < 4; ++rotation)
                    for (int gap : {0, 9}) {
                        LayoutSettings st;
                        st.kind = kind, st.rotation = rotation, st.gap = gap;
                        int w = 0, h = 0;
                        layout_content_size(st, w, h);
                        const Layout l = compute_layout(w, h, st);   // a window of exactly the content size shows it at scale 1
                        sizes_agree = sizes_agree && near(l.scale, 1.0f);
                    }
            check("layouts: a window of the content's size shows every layout at scale 1", sizes_agree);
        }
        check("layouts: integer scaling gives a whole scale factor whenever the content fits at least once", non_integer == 0);
    }
    {
        // A click presses the DS pixel the window shows there. A mouse gives whole window pixels and the presenter samples each at its centre: the pixel shown is worked out here from the screen's
        // edges in the window (and the quarter turns), the one pressed goes the way the player's does. Centres on the edge between two DS pixels are left out: either is right.
        u64 compared = 0, wrong = 0, missed = 0, outside_pressed = 0, bad_rect = 0;
        const int sizes[][2] = {{512, 768}, {768, 512}, {256, 384}, {401, 603}, {1280, 719}};
        for (LayoutKind kind : {LayoutKind::vertical, LayoutKind::focus, LayoutKind::single})
            for (int rotation = 0; rotation < 4; ++rotation)
                for (bool integer : {false, true})
                    for (const auto& size : sizes) {
                        LayoutSettings st;
                        st.kind = kind, st.rotation = rotation, st.integer_scale = integer;
                        const ScreenPlacement& p = compute_layout(size[0], size[1], st).screen[1];
                        float ax, ay, bx, by;
                        screen_to_window(p, 0, 0, ax, ay), screen_to_window(p, 256, 192, bx, by);
                        const float left = std::min(ax, bx), right = std::max(ax, bx), top = std::min(ay, by), bottom = std::max(ay, by);
                        const float s = (right - left) / ((rotation & 1) ? 192.0f : 256.0f);
                        const WindowRect rect = screen_window_rect(p, 1, 1);
                        for (int y = 0; y < size[1]; ++y)
                            for (int x = 0; x < size[0]; ++x) {
                                const float cx = static_cast<float>(x) + 0.5f, cy = static_cast<float>(y) + 0.5f;
                                const float u = (rotation == 0 ? cx - left : rotation == 1 ? cy - top : rotation == 2 ? right - cx : bottom - cy) / s;
                                const float v = (rotation == 0 ? cy - top : rotation == 1 ? right - cx : rotation == 2 ? bottom - cy : cx - left) / s;
                                if (near(u, std::round(u), 0.01f) || near(v, std::round(v), 0.01f)) continue;
                                const bool shown = u > 0 && u < 256 && v > 0 && v < 192;
                                float sx = 0, sy = 0;
                                const bool pressed = window_to_screen(p, mouse_pixel(static_cast<float>(x), 1), mouse_pixel(static_cast<float>(y), 1), sx, sy);
                                compared += shown;
                                if (shown != pressed) ++(shown ? missed : outside_pressed);
                                else if (shown && (std::floor(sx) != std::floor(u) || std::floor(sy) != std::floor(v))) ++wrong;
                                if (shown != (x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height)) ++bad_rect;
                            }
                    }
        check(std::format("layouts: a click on each of {} window pixels of the touch screen presses the DS pixel shown there, in every rotation and at fractional scales ({} another, {} nothing), and none outside it presses ({})", compared, wrong, missed, outside_pressed),
              compared > 1000000 && !wrong && !missed && !outside_pressed);
        check("layouts: the rectangle that confines the mouse holds exactly the window pixels that show the touch screen", bad_rect == 0);
        check("layouts: at two pixels a unit a mouse position names the pixel at its corner, and a finger at 0 and at 1 is on the window's first and last pixel",
              near(mouse_pixel(10, 2), 20.5f) && near(mouse_pixel(10.5f, 2), 21.5f) && near(finger_pixel(0, 640), 0.5f) && near(finger_pixel(1, 640), 639.5f));
    }
    {
        // Known answers. Vertical, window 256x384 at scale 1: the top screen above the bottom.
        LayoutSettings st;
        Layout l = compute_layout(256, 384, st);
        float x, y;
        screen_to_window(l.screen[0], 0, 0, x, y);
        check("layout vertical: the top screen's corner is the window's origin, the bottom's is 192 below it", near(x, 0) && near(y, 0) && (screen_to_window(l.screen[1], 0, 0, x, y), near(x, 0) && near(y, 192)));
        st.gap = 10;
        l = compute_layout(256, 394, st);
        screen_to_window(l.screen[1], 0, 0, x, y);
        check("layout vertical with a gap of 10: the bottom screen starts at 202", near(y, 202));
        float sx, sy;
        check("layout vertical with a gap: a click in the gap (y = 197) is on neither screen", !window_to_screen(l.screen[0], 100, 197, sx, sy) && !window_to_screen(l.screen[1], 100, 197, sx, sy));
        check("layout vertical: a click on the top screen is not on the touch (bottom) screen, one on the bottom screen is, at its pixel", !window_to_screen(l.screen[1], 100, 50, sx, sy) && window_to_screen(l.screen[1], 100.5f, 202 + 20.5f, sx, sy) && near(sx, 100.5f) && near(sy, 20.5f));
        // Rotation by one quarter turn clockwise, window 384x256 (the rotated content size), scale 1: the top screen goes to the right half, its x axis pointing down and its y axis left.
        LayoutSettings r1;
        r1.rotation = 1;
        l = compute_layout(384, 256, r1);
        float a, b;
        screen_to_window(l.screen[0], 0, 0, x, y);
        screen_to_window(l.screen[0], 256, 0, a, b);
        float c, d;
        screen_to_window(l.screen[1], 0, 0, c, d);
        check("layout rotated by 90 degrees: the top screen's corner (0,0) is at (384,0) and its x axis runs down to (384,256); the bottom screen starts at (192,0)", near(x, 384) && near(y, 0) && near(a, 384) && near(b, 256) && near(c, 192) && near(d, 0));
        LayoutSettings r2;
        r2.rotation = 2;
        l = compute_layout(256, 384, r2);
        screen_to_window(l.screen[0], 0, 0, x, y);
        check("layout rotated by 180 degrees: the top screen is at the bottom, upside down: its corner (0,0) is at (256,384)", near(x, 256) && near(y, 384));
        // Horizontal: window 512x192, the top screen on the left; the right-hand variant swaps them.
        LayoutSettings h;
        h.kind = LayoutKind::horizontal;
        l = compute_layout(512, 192, h);
        screen_to_window(l.screen[1], 0, 0, x, y);
        check("layout horizontal: the bottom screen is on the right at x = 256", near(x, 256) && near(y, 0));
        h.horizontal_top_right = true;
        l = compute_layout(512, 192, h);
        screen_to_window(l.screen[0], 0, 0, x, y);
        check("layout horizontal with the top screen on the right: it starts at x = 256", near(x, 256));
        // Focus: the large bottom screen at native size, the small top screen at half size beside it: window 384x192.
        LayoutSettings f;
        f.kind = LayoutKind::focus;
        l = compute_layout(384, 192, f);
        screen_to_window(l.screen[1], 0, 0, x, y);
        screen_to_window(l.screen[0], 256, 192, a, b);
        float e, g;
        screen_to_window(l.screen[0], 0, 0, e, g);
        check("layout focus: the bottom screen is large at the origin, the top is half size at x = 256 and ends at (384, 96)", near(x, 0) && near(y, 0) && near(e, 256) && near(g, 0) && near(a, 384) && near(b, 96));
        f.focus_top = true;
        l = compute_layout(384, 192, f);
        screen_to_window(l.screen[0], 0, 0, x, y);
        check("layout focus with the swap: the top screen is the large one at the origin", near(x, 0) && near(y, 0) && l.screen[1].visible && near(l.screen[1].scale, 0.5f));
        // Single and separate windows.
        LayoutSettings s;
        s.kind = LayoutKind::single;
        l = compute_layout(256, 192, s);
        check("layout single: the bottom screen alone, filling the window; with the swap, the top", !l.screen[0].visible && l.screen[1].visible && near(l.screen[1].scale, 1) && (s.single_top = true, compute_layout(256, 192, s).screen[0].visible));
        LayoutSettings sep;
        sep.kind = LayoutKind::separate;
        sep.window = 0;
        const Layout w0 = compute_layout(512, 384, sep);
        sep.window = 1;
        const Layout w1 = compute_layout(512, 384, sep);
        check("layout separate windows: window 0 shows the top screen only (scale 2), window 1 the bottom screen only", w0.screen[0].visible && !w0.screen[1].visible && !w1.screen[0].visible && w1.screen[1].visible && near(w0.screen[0].scale, 2));
        // Scaling: aspect kept and centred; integer scaling floors the factor; below 1 it stays fractional.
        LayoutSettings sc;
        Layout fit = compute_layout(1000, 1000, sc);   // content 256x384: scale min(1000/256, 1000/384) = 2.604
        sc.integer_scale = true;
        Layout whole = compute_layout(1000, 1000, sc);
        screen_to_window(whole.screen[0], 0, 0, x, y);
        check("scaling: fit keeps the aspect (2.604 for 256x384 in 1000x1000), integer scaling uses 2 and centres the picture (x = 244, y = 116)", near(fit.scale, 1000.0f / 384.0f, 1e-3f) && near(whole.scale, 2) && near(x, 244) && near(y, 116));
        check("scaling: a window smaller than the content keeps a fractional scale even with integer scaling", near(compute_layout(128, 192, sc).scale, 0.5f));
    }
    // ---- the stylus: interpolation and the tap rules (DESIGN.txt section 14)
    {
        PenTrack t;
        t.push({100, 0, 0, true});
        t.push({200, 100, 50, true});
        PenSample s = t.sample(150);
        check("stylus: a sample between two events with the pen down reads the position interpolated at its own time (halfway: 50, 25)", s.down && near(s.x, 50) && near(s.y, 25));
        s = t.sample(150 + PenTrack::kBurstCycles + 10);
        check("stylus: a later sample is interpolated again (a drag keeps its speed), and one after the last event holds its position", s.down && near(s.x, 100, 40.0f) && (s = t.sample(10000), s.down && near(s.x, 100) && near(s.y, 50)));
    }
    {
        // A press and a lift far enough apart pass as they are.
        const u64 d = 1000, u = d + PenTrack::kMinDownCycles + 5000;
        PenTrack t;
        t.push({d, 10, 20, true});
        t.push({u, 10, 20, false});
        PenSample at_down = t.sample(d + 5), held = t.sample(u - 100), lifted = t.sample(u + PenTrack::kBurstCycles);
        check("stylus: a press is seen at its position, held until the lift, and the lift is seen as the pen up", at_down.down && near(at_down.x, 10) && near(at_down.y, 20) && held.down && !lifted.down);
    }
    {
        // A tap shorter than the game's sampling interval (here 200 cycles): the lift is delayed so that the touch lasts kMinDownCycles, and the stylus stays where it was.
        PenTrack t;
        t.push({1000, 77, 88, true});
        t.push({1200, 99, 99, false});
        const bool line_ok = t.pen_down(1500) && t.pen_down(1000 + PenTrack::kMinDownCycles - 1) && !t.pen_down(1000 + PenTrack::kMinDownCycles + 1);
        const PenSample during = t.sample(1000 + PenTrack::kMinDownCycles - 10);
        const PenSample after = t.sample(1000 + PenTrack::kMinDownCycles + PenTrack::kBurstCycles + 1);
        check("stylus: a tap that ends within kMinDownCycles still lasts that long, at the place it happened, and is then lifted", during.down && near(during.x, 77) && near(during.y, 88) && !after.down);
        check("stylus: the pen line shows the shortened tap too (low while it lasts, high after)", line_ok);
    }
    {
        // A lift followed at once by a new touch: the touch starts kMinUpCycles after the lift, so that the lift can be sampled.
        const u64 up = 5 * PenTrack::kMinDownCycles;
        PenTrack t;
        t.push({1000, 5, 5, true});
        t.push({up, 5, 5, false});
        t.push({up + 300, 9, 9, true});
        const PenSample gap = t.sample(up + PenTrack::kMinUpCycles - 10);
        const PenSample again = t.sample(up + PenTrack::kMinUpCycles + PenTrack::kBurstCycles + 10);
        check("stylus: a lift and a new touch 300 cycles later: the pen is up for kMinUpCycles first, then down at the new place", !gap.down && again.down && near(again.x, 9) && near(again.y, 9));
    }
    {
        PenTrack t;
        t.push({100, 40, 40, true});
        const PenSample first = t.sample(200);
        const PenSample again = t.sample(200 + 1000);
        check("stylus: conversions within one burst (X, Y, pressure of one sample) all get the same answer", first.down && again.down && near(first.x, again.x));
        PenTrack u;
        u.push({500, 1, 1, true});
        check("stylus: the pen line is high before the touch and low from it", !u.pen_down(100) && u.pen_down(600));
    }
    {
        // An event the host stamped earlier than a sample the game has already taken counts from that sample on, and events stay in time order.
        PenTrack t;
        t.push({1000, 10, 10, true});
        const PenSample s = t.sample(5000);
        t.push({3000, 20, 20, true});   // stamped before the sample at 5000: it counts from there
        const PenSample later = t.sample(5000 + PenTrack::kBurstCycles + 1);
        check("stylus: an event stamped before a sample that was already taken does not rewrite it, and later samples see it", s.down && near(s.x, 10) && later.down && near(later.x, 20));
    }
    {
        // Interpolation uses only the pen-down events on both sides: a lift between two touches does not drag the pen across the screen.
        const u64 u = 3 * PenTrack::kMinDownCycles, again = u + 4 * PenTrack::kMinUpCycles;
        PenTrack t;
        t.push({100, 0, 0, true});
        t.push({u, 0, 0, false});
        t.push({again, 255, 191, true});
        const PenSample mid = t.sample(u + PenTrack::kMinUpCycles);
        const PenSample last = t.sample(again + 10);
        check("stylus: between a lift and the next touch there is no interpolation across the lift: the pen is up, then down at the new place", !mid.down && last.down && near(last.x, 255, 0.5f));
        PenTrack lone;
        lone.push({100, 3, 3, false});
        check("stylus: a lift of a stylus that is not down changes nothing", !lone.sample(1000).down);
    }
    {
        // The ARM7's sampling as the game's own SDK does it (trace of the scripted run, tests/scripts/first_set.txt): once a frame, at scanline 192, it reads the pen line (EXTKEYIN bit 6) and,
        // when it is low, converts X and Y six times each, then reads the pen line again 5,440 cycles after the first read; the sample is valid when both reads are low and the conversions
        // read the stylus down. The human-speed cases below are judged by that protocol, at every phase of the frame.
        constexpr u64 kFrame = 560190, kRecheck = 5440;
        auto valid_samples = [&](const PenTrack& proto, u64 phase, u64 from, u64 to, std::vector<PenSample>* seen = nullptr) {
            PenTrack t = proto;
            int valid = 0;
            for (u64 at = from + phase; at < to; at += kFrame) {
                const bool low = t.pen_down(at);
                if (!low) continue;
                const PenSample first = t.sample(at);
                const bool again = t.pen_down(at + kRecheck);
                if (seen) seen->push_back(first);
                if (first.down && again) ++valid;
            }
            return valid;
        };
        // A one-frame tap (down at 1 frame, up 560190 cycles later): at every phase of the sampling at least one valid sample, and the stylus is where it was pressed.
        PenTrack one;
        one.push({kFrame, 40, 60, true});
        one.push({2 * kFrame, 40, 60, false});
        int worst = 99;
        for (u64 phase = 0; phase < kFrame; phase += kFrame / 64) worst = std::min(worst, valid_samples(one, phase, 0, 6 * kFrame));
        check(std::format("stylus: a one-frame tap is sampled at every phase of the game's once-a-frame sampling ({} valid sample at the worst phase)", worst), worst >= 1);
        // A quick double tap: 2 frames down, 2 up, 2 down. Two touches with a lift between, at every phase.
        PenTrack twice;
        twice.push({kFrame, 40, 60, true});
        twice.push({3 * kFrame, 40, 60, false});
        twice.push({5 * kFrame, 40, 60, true});
        twice.push({7 * kFrame, 40, 60, false});
        int first_touch = 99, second_touch = 99, gap_seen = 99;
        for (u64 phase = 0; phase < kFrame; phase += kFrame / 64) {
            first_touch = std::min(first_touch, valid_samples(twice, phase, 0, 4 * kFrame - 2 * kRecheck));
            second_touch = std::min(second_touch, valid_samples(twice, phase, 4 * kFrame + 1, 8 * kFrame));
            // the lift between them: an instant where the line is high
            PenTrack t = twice;
            int highs = 0;
            for (u64 at = phase; at < 8 * kFrame; at += kFrame) {
                if (at > 3 * kFrame + kRecheck && at < 5 * kFrame && !t.pen_down(at)) ++highs;
                t.sample(at);
            }
            gap_seen = std::min(gap_seen, highs);
        }
        check(std::format("stylus: a quick double tap (2 frames down, 2 up, 2 down) reads as two touches with a lift between them at every phase ({} and {} valid samples, the lift seen {} time(s) at the worst phase)", first_touch, second_touch, gap_seen), first_touch >= 1 && second_touch >= 1 && gap_seen >= 1);
        // A touch that follows a lift too soon (2 frames down, a half frame up, 2 down) is delayed so that the lift can be sampled: the second touch starts a full 2 frames after the lift.
        PenTrack soon;
        soon.push({kFrame, 40, 60, true});
        soon.push({3 * kFrame, 40, 60, false});
        soon.push({3 * kFrame + kFrame / 2, 90, 90, true});
        check("stylus: a touch that follows a lift within kMinUpCycles starts when they are over (the lift is long enough to be sampled), at the new place", !soon.pen_down(3 * kFrame + kFrame) && !soon.pen_down(3 * kFrame + PenTrack::kMinUpCycles - 1) && soon.pen_down(3 * kFrame + PenTrack::kMinUpCycles + 1));
        // A drag: one position a frame (a script's drag, or a mouse): a sample between two positions is interpolated (here from (0, 0) to (100, 50) over 10 frames: sampled at 2.5 frames, 25, 12.5).
        PenTrack drag;
        for (int i = 0; i <= 10; ++i) drag.push({static_cast<u64>(i + 1) * kFrame, 10.0f * static_cast<float>(i), 5.0f * static_cast<float>(i), true});
        const PenSample mid = drag.sample(kFrame * 3 + kFrame / 2);   // between the events of 2 and 3 (positions (20, 10) and (30, 15))
        check("stylus: a drag keeps its shape: a sample half a frame after the 3rd position is halfway to the 4th", mid.down && near(mid.x, 25.0f, 0.05f) && near(mid.y, 12.5f, 0.05f));
    }
    // ---- the settings
    check("settings: push-to-talk is on by default, in the defaults and when the file leaves it out", Settings{}.mic_push_to_talk && settings_from_json(R"({"microphone":{}})").mic_push_to_talk);
    {
        Settings s;
        s.layout.kind = LayoutKind::focus;
        s.layout.rotation = 3;
        s.layout.gap = 12;
        s.layout.focus_top = true;
        s.layout.integer_scale = true;
        s.layout.filter = ScreenFilter::sharp_bilinear;
        s.keyboard_layout = "positional";
        s.key_overrides["A"] = "Space";
        s.cursor = CursorStyle::crosshair;
        s.confine = Confine::always;
        s.clock_offset_seconds = -3600;
        const Settings back = settings_from_json(settings_to_json(s));
        check("settings: every field survives a write and a read", back.layout.kind == LayoutKind::focus && back.layout.rotation == 3 && back.layout.gap == 12 && back.layout.focus_top && back.layout.integer_scale && back.layout.filter == ScreenFilter::sharp_bilinear && back.keyboard_layout == "positional" && back.key_overrides.at("A") == "Space" && back.cursor == CursorStyle::crosshair && back.confine == Confine::always && back.clock_offset_seconds == -3600);
        bool refused_kind = false, refused_button = false, accepted_partial = false;
        try { settings_from_json(R"({"layout":{"kind":"sideways"}})"); } catch (const Failure&) { refused_kind = true; }
        try { settings_from_json(R"({"buttons":{"keys":{"Turbo":"T"}}})"); } catch (const Failure&) { refused_button = true; }
        try { accepted_partial = settings_from_json(R"({"layout":{"gap":5}})").layout.gap == 5; } catch (const Failure&) {}
        check("settings: an unknown layout or DS button is an error naming it, and a file with fields missing is fine", refused_kind && refused_button && accepted_partial);
        check("settings: the keyboard presets give each DS button its keys (labels: X is A, Z is B; positional: L is A, K is B) and an override wins", default_key_names("labels", DsButton::A) == "X" && default_key_names("positional", DsButton::A) == "L" && key_names_for(s, DsButton::A) == "Space" && key_names_for(s, DsButton::B) == "K");
    }
    {
        // An offset that was good when it was written goes out of range as the PC's clock moves on (or is set back): the game still starts, with the other settings kept.
        const s64 host = host_local_seconds_since_2000();
        std::string late, early, none;
        const Settings a = settings_from_json(std::format(R"({{"layout":{{"gap":7}},"clock":{{"offset_seconds":{}}},"profile":{{"nickname":"Rex"}}}})", 36525ll * 86400 - host + 5), &late);
        const Settings b = settings_from_json(std::format(R"({{"clock":{{"offset_seconds":{}}}}})", -host - 3600), &early);
        const Settings c = settings_from_json(R"({"clock":{"offset_seconds":-3600}})", &none);
        check("settings: a clock offset that has gone out of 2000 to 2099 is moved to the nearest date in range with a notice, and the rest of the file is kept",
              valid_clock_offset(a.clock_offset_seconds) && a.clock_offset_seconds > 36523ll * 86400 - host && a.layout.gap == 7 && a.profile.nickname == "Rex" && !late.empty() &&
                  valid_clock_offset(b.clock_offset_seconds) && b.clock_offset_seconds < 60 - host && !early.empty());
        check("settings: a clock offset in range is taken as it is, without a notice", c.clock_offset_seconds == -3600 && none.empty());
        const std::vector<std::string> two{"Return", "Keypad Enter"}, comma{","}, keypad_comma{"Keypad ,"};
        check("settings: a binding's names are split at the commas, except the two keys named with one (',' and 'Keypad ,')",
              binding_names("Return, Keypad Enter") == two && binding_names(",") == comma && binding_names("Keypad ,") == keypad_comma && binding_names("").empty());
    }
    // ---- buttons
    {
        u16 pressed = button_bit(DsButton::A) | button_bit(DsButton::X) | button_bit(DsButton::Left) | button_bit(DsButton::Right);
        pressed = cancel_opposites(pressed);
        check("buttons: pressed buttons read low: A is KEYINPUT bit 0, X is EXTKEYIN bit 0, and left with right cancels", keyinput_from(pressed) == 0x03FE && extkeyin_from(pressed) == 0x02 && keyinput_from(0) == 0x03FF && extkeyin_from(0) == 0x03);
    }
    // ---- the controller pointer
    {
        Settings s;
        ControllerPointer p(s);
        p.step(1.0f, 0.05f, 0);
        const bool dead = p.x() == 128.0f;
        p.step(0.1f, 1.0f, 0);
        const float after_full = p.x();
        p.step(1.0f, 1.0f, 0);
        const bool clamped = p.x() < 256.0f && p.x() > 255.0f;
        p.centre();
        check("controller pointer: inside the dead zone it does not move, full deflection moves it at the maximum speed (0.1 s: 52 pixels), it clamps at the screen's edge and recentres", dead && near(after_full, 128.0f + 52.0f, 0.01f) && clamped && near(p.x(), 128.0f) && near(p.y(), 96.0f));
        const float slow = p.speed_for(0.4f), fast = p.speed_for(0.8f);
        check("controller pointer: speed rises faster than linearly with the deflection (acceleration)", fast / slow > (0.8f - 0.18f) / (0.4f - 0.18f));
    }
    // ---- the pacer's clock (DESIGN.txt section 3)
    {
        Pacer p;
        p.start(true);
        const u64 cycles = kMasterClockHz;   // one virtual second
        const s64 ns = p.ns_from_virtual(cycles) - p.ns_from_virtual(0);
        check("pacer: one second of the master clock is one second of host time (to a microsecond), and the mapping inverts", std::llabs(ns - 1'000'000'000) <= 1000 && p.virtual_from_ns(p.ns_from_virtual(12345678)) >= 12345677 && p.virtual_from_ns(p.ns_from_virtual(12345678)) <= 12345679);
        const s64 begin = Pacer::now_ns();
        p.wait_until(kMasterClockHz / 50, true);   // 20 ms ahead
        const double waited = static_cast<double>(Pacer::now_ns() - begin) / 1e6;
        check(std::format("pacer: waiting for a virtual time 20 ms ahead takes 20 ms of host time (measured {:.2f} ms)", waited), waited >= 19.0 && waited < 35.0);
        // The batch: 100 scanline events 63.6 microseconds apart, the first 10 ms ahead, cost a wait about once a millisecond, not one each, and none fires more than a millisecond early.
        Pacer batch;
        batch.start(true);
        const s64 begin_batch = Pacer::now_ns();
        bool never_early_by_more_than_batch = true;
        for (int k = 0; k < 100; ++k) {
            const u64 due = kMasterClockHz / 100 + static_cast<u64>(k) * 2130;
            batch.wait_until(due, false);
            never_early_by_more_than_batch = never_early_by_more_than_batch && Pacer::now_ns() - batch.ns_from_virtual(due) > -1'000'100;
        }
        const double span_ms = static_cast<double>(Pacer::now_ns() - begin_batch) / 1e6;
        check(std::format("pacer: 100 events over 6.4 ms starting 10 ms ahead make {} waits (about one a millisecond, never one an event), none more than a millisecond early; the last returned {:.1f} ms after the start", batch.stats().waits, span_ms),
              batch.stats().waits >= 1 && batch.stats().waits <= 9 && never_early_by_more_than_batch && span_ms > 9.0 && span_ms < 25.0);
        Pacer free_running;
        free_running.start(false);
        const s64 b2 = Pacer::now_ns();
        free_running.wait_until(kMasterClockHz, true);
        check("pacer: an unpaced run does not wait", Pacer::now_ns() - b2 < 5'000'000);
        // Paused: what happens meanwhile happens at the moment of the pause, and the clock goes on from there.
        free_running.pause();
        const u64 stopped = free_running.virtual_from_ns(Pacer::now_ns());
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        const u64 meanwhile = free_running.virtual_from_ns(Pacer::now_ns());
        free_running.resume();
        const u64 after = free_running.virtual_from_ns(Pacer::now_ns());
        check("pacer: the virtual time stands still during a pause and goes on from there after it", meanwhile == stopped && after >= stopped && after - stopped < kMasterClockHz / 25);
        // The lateness of the newest VBlanks, however long the game has run.
        Pacer long_run;
        long_run.start(true);
        for (u64 i = 0; i < Pacer::kSeries + 300; ++i) long_run.note_vblank(0);   // due at the start: each later than the one before
        const u64 passed = long_run.vblank_count();
        const std::vector<float> newest = long_run.lateness(passed - 300, passed), all = long_run.lateness(0, passed);
        check("pacer: after 4.9 hours the lateness of the newest 300 VBlanks is still there, in order, and a longer span ends with them",
              newest.size() == 300 && newest.front() <= newest.back() && all.size() == Pacer::kSeries && all.front() <= newest.front() && all.back() == newest.back());
    }
    // ---- the live input ring
    {
        LiveInput ring;
        LiveEvent e;
        e.kind = LiveEvent::Kind::pen;
        for (int i = 0; i < 3; ++i) e.x = static_cast<float>(i), ring.push(e);
        LiveEvent out;
        bool ordered = true;
        for (int i = 0; i < 3; ++i) ordered = ordered && ring.pop(out) && near(out.x, static_cast<float>(i));
        check("live input: events come out in the order they went in, and the ring is then empty", ordered && !ring.pop(out));
        for (int i = 0; i < 1100; ++i) ring.push(e);
        check("live input: a full ring drops the newest events and counts them (1100 pushed into 1024)", ring.dropped() == 76);
    }
    // ---- the stylus in a pause
    {
        LiveInput ring;
        Pacer pacer;
        pacer.start(false);
        StylusHandover sent;
        bool ask_again = false;
        auto turn = [&](bool down, float x, float y) {   // what the window's thread does with the stylus as it is now
            const StylusHandover::Next next = sent.next(down, x, y, pacer.paused());
            ask_again = next == StylusHandover::Next::later;
            if (next != StylusHandover::Next::now) return;
            LiveEvent e;
            e.kind = LiveEvent::Kind::pen;
            e.host_ns = Pacer::now_ns(), e.down = down, e.x = x, e.y = y;
            ring.push(e);
            sent = {down, x, y};
        };
        PenTrack track;
        LiveEvent out;
        auto touches = [&] {   // the touches the game sees in the 30 frames after now, sampling once a frame
            const u64 now = pacer.virtual_from_ns(Pacer::now_ns());
            track.sample(now);
            while (ring.pop(out)) track.push({pacer.virtual_from_ns(out.host_ns), out.x, out.y, out.down});
            std::vector<float> at;
            bool was = false;
            for (u64 f = 0; f < 30; ++f) {
                const PenSample s = track.sample(now + f * 560190);
                if (s.down && !was) at.push_back(s.x);
                was = s.down;
            }
            return at;
        };
        pacer.pause();
        for (float x : {100.0f, 101.0f, 102.0f}) turn(true, x, 50), turn(false, x, 50);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        pacer.resume();
        const std::vector<float> tapped = touches();
        track.clear();
        pacer.pause();
        turn(true, 150, 50), turn(true, 200, 60);
        pacer.resume();
        const bool waiting = ask_again;
        turn(true, 200, 60);
        const std::vector<float> held = touches();
        check("stylus: touches made during a pause do not reach the game after it; one still held then starts there, at its place", tapped.empty() && waiting && held == std::vector<float>{200.0f});
        pacer.pause();
        turn(true, 210, 60);
        turn(false, 210, 60);
        check("stylus: the lift of a touch from before a pause goes through at once", ring.pop(out) && !out.down && !ring.pop(out) && !ask_again);
    }
    // ---- the live input path into the touch controller and the key registers (DESIGN.txt section 14)
    {
        Machine m{MachineOptions{}};
        LiveInput live;
        Pacer pacer;
        pacer.start(false);
        m.live = &live;
        m.pacer = &pacer;
        const s64 origin = pacer.ns_from_virtual(0);
        auto ns_of = [&](u64 cycles) { return pacer.ns_from_virtual(cycles) - origin + origin; };
        // The stylus goes down at pixel (10, 20) at virtual time 100000 and moves to (110, 70) at 300000 (the same pace as a drag).
        LiveEvent down;
        down.kind = LiveEvent::Kind::pen;
        down.host_ns = ns_of(100000), down.down = true, down.x = 10.5f, down.y = 20.5f;
        live.push(down);
        LiveEvent move = down;
        move.host_ns = ns_of(300000), move.x = 110.5f, move.y = 70.5f;
        live.push(move);
        LiveEvent keys;
        keys.kind = LiveEvent::Kind::buttons;
        keys.host_ns = ns_of(50000);
        keys.keys = 0x03FE;   // A held
        keys.ext = 0x02;      // X held
        live.push(keys);
        m.now = 60000;
        live_input_line(m, 0);
        check("live input: the buttons arrive in KEYINPUT and EXTKEYIN (A is bit 0 low, X is EXTKEYIN bit 0 low), and the pen line is high before the first touch", m.keyinput == 0x03FE && (m.extkeyin & 0x03) == 0x02 && (m.extkeyin & 0x40) != 0);
        m.now = 200000;   // halfway between the two stylus events
        live_input_line(m, 1);
        const u16 x = touch_convert_channel(m, 5), y = touch_convert_channel(m, 1);
        check(std::format("live input: a touch sample at virtual time 200000 reads the stylus interpolated at that time: halfway between the two events is (60.5, 45.5) pixels, readings {} and {} (expected 968 and 728)", x, y), x == 968 && y == 728);
        check("live input: the pen line (EXTKEYIN bit 6) is low while the stylus is down", (m.extkeyin & 0x40) == 0);
    }
    // ---- the save writer (DESIGN.txt section 3)
    {
        // Never remove a pre-existing temp directory or another process's selftest.
        const auto dir = std::filesystem::temp_directory_path() / std::format("ndogs_save_selftest_{}", Pacer::now_ns());
        if (!std::filesystem::create_directory(dir)) fail("cannot create a private save selftest directory");
        std::vector<u8> image(kSaveBytes, 0xFF);
        image[0] = 0x12, image[kSaveBytes - 1] = 0x34;
        save_write_atomic(dir / "a.sav", image);
        check("saves: a write is atomic and complete: the file holds the image and no temporary file is left", read_file(dir / "a.sav") == image && !std::filesystem::exists(dir / "a.sav.tmp"));
        image[7] = 0x99;
        save_write_atomic(dir / "a.sav", image);
        check("saves: a second write replaces the first whole", read_file(dir / "a.sav") == image);
        bool rejects = false;
        write_file(dir / "short.sav", std::vector<u8>(1000, 0));
        try {
            save_load(dir / "short.sav", true);
        } catch (const Failure&) {
            rejects = true;
        }
        check("saves: a file that is not 256 KiB is refused with a message, a missing one gives an erased chip, and a good one loads", rejects && save_load(dir / "missing.sav", false) == std::vector<u8>(kSaveBytes, 0xFF) && save_load(dir / "a.sav", true) == image);
        {
            // The overlay's import: a good file replaces the save and the old one is kept as .bak; a bad one leaves the save alone.
            std::vector<u8> incoming(kSaveBytes, 0x5A);
            write_file(dir / "incoming.sav", incoming);
            save_import(dir / "incoming.sav", dir / "a.sav");
            const bool imported = read_file(dir / "a.sav") == incoming && read_file(dir / "a.sav.bak") == image;
            bool refused = false;
            try {
                save_import(dir / "short.sav", dir / "a.sav");
            } catch (const Failure&) {
                refused = true;
            }
            check("saves: an import replaces the save, keeps the old one as .bak, and a file of the wrong size is refused without touching the save",
                  imported && refused && read_file(dir / "a.sav") == incoming && read_file(dir / "a.sav.bak") == image);
            // The .bak can be the only copy of the player's own save: nothing ever overwrites it.
            const std::vector<u8> third(kSaveBytes, 0x3C);
            write_file(dir / "third.sav", third);
            const fs::path second_backup = save_import(dir / "third.sav", dir / "a.sav");
            check("saves: a second import keeps the first one's backup and gives its own another name, also ending in .bak",
                  read_file(dir / "a.sav") == third && read_file(dir / "a.sav.bak") == image && second_backup != dir / "a.sav.bak" && second_backup.extension() == ".bak" && read_file(second_backup) == incoming);
            {
                const InputFile reader(dir / "a.sav");   // another program reads the save, which Windows then does not let go of
                try {
                    save_import(dir / "a.sav.bak", dir / "a.sav");
                } catch (const Failure&) {
                }
            }
            check("saves: going back to a backup leaves the backup as it was, also when the save cannot be replaced", read_file(dir / "a.sav.bak") == image);
            save_write_atomic(dir / "a.sav", image);
        }
        {
            // One running game to a save.
            const fs::path save = dir / "locked" / "nintendogs.sav", lock = dir / "locked" / "nintendogs.sav.lock";
            auto refusal = [&]() -> std::string {
                try {
                    SaveLock second(save);
                } catch (const Failure& f) {
                    return f.what();
                }
                return {};
            };
            SaveLock first(save);
            const bool taken = first.held() && fs::exists(lock);
            const std::string why = refusal();
            SaveLock other(dir / "locked" / "other.sav");
            check("saves: a second game on the same save is refused with a message that says so, one on another save is not", taken && why.find("already running") != std::string::npos && other.held());
            first.release();
            const bool removed = !fs::exists(lock);
            write_text(lock, "");   // what a power cut would leave
            check("saves: the lock's file goes with the game, and one that was left behind does not hold the save", removed && refusal().empty());
            fs::remove(lock);
            fs::create_directory(lock);   // stands for a folder where no file can be made
            check("saves: where the lock cannot be made the game plays without it", !SaveLock(save).held());
        }
        Machine m{MachineOptions{}};
        m.card->save.assign(kSaveBytes, 0xFF);
        {
            SaveWriter w(dir / "b.sav");
            m.card->save[100] = 0x55;
            m.card->save_dirty = true;
            m.card->flash = CardState::Flash::data;   // the chip is in the middle of a sequence
            w.poll(m);
            check("saves: nothing is handed over while the chip is in the middle of a write or erase sequence (the flag stays set)", w.stats().requests == 0 && m.card->save_dirty);
            m.card->flash = CardState::Flash::idle;
            w.poll(m);
            check("saves: when the sequence has finished the image is handed over and the dirty flag cleared", w.stats().requests == 1 && !m.card->save_dirty);
        }   // the writer's destructor writes what is pending
        check("saves: the writer thread wrote the handed-over image to the save file", std::filesystem::exists(dir / "b.sav") && read_file(dir / "b.sav") == m.card->save);
        // A write that cannot happen reaches the player and is retried: a directory sits where the file should be.
        {
            const auto blocked = dir / "blocked";
            std::filesystem::create_directories(blocked / "c.sav");
            std::vector<u8> img(kSaveBytes, 0xFF);
            img[5] = 0x77;
            SaveWriter w(blocked / "c.sav", 20, 80);
            w.request(img);
            auto wait_for = [&](auto done) {
                for (int i = 0; i < 300 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
                return done();
            };
            const bool failed = wait_for([&] { return w.stats().failing && w.stats().failures >= 2 && w.stats().retries >= 1; });
            const std::string text = w.failure_text();
            check("saves: a write that cannot happen is reported (the text names the file and the error) and retried with a backoff", failed && text.find("c.sav") != std::string::npos && text.find("NOT WRITTEN") != std::string::npos && w.stats().failures >= 2);
            std::filesystem::remove_all(blocked / "c.sav");
            const bool recovered = wait_for([&] { return !w.stats().failing && w.stats().writes >= 1; });
            check("saves: the next good write clears the message and puts the image on disk", recovered && w.failure_text().empty() && read_file(blocked / "c.sav") == img);
            // A newer image replaces one that failed.
            std::filesystem::remove(blocked / "c.sav");
            std::filesystem::create_directories(blocked / "c.sav");
            SaveWriter w2(blocked / "c.sav", 20, 80);
            std::vector<u8> old_img(kSaveBytes, 0x11), new_img(kSaveBytes, 0x22);
            w2.request(old_img);
            wait_for([&] { return w2.stats().failing; });
            w2.request(new_img);
            std::filesystem::remove_all(blocked / "c.sav");
            const bool both = wait_for([&] { return !w2.stats().failing && w2.stats().writes >= 1; });
            check("saves: while a write is failing a newer image replaces the older one (the file ends with the newer)", both && read_file(blocked / "c.sav") == new_img);
            w2.finish();
            // The game closes while another program holds the save.
            {
                std::filesystem::create_directories(blocked / "d.sav");
                SaveWriter closing(blocked / "d.sav");
                closing.request(new_img);
                std::thread other([&] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(300));
                    std::filesystem::remove_all(blocked / "d.sav");
                });
                const SaveWriter::Stats end = closing.finish();
                other.join();
                check("saves: the last save is written although the file was held for a moment as the game closed", !end.failing && end.failures >= 1 && end.kept_as.empty() && read_file(blocked / "d.sav") == new_img);
            }
            {
                std::filesystem::create_directories(blocked / "e.sav");
                SaveWriter closing(blocked / "e.sav", 20, 80, 200);
                closing.request(old_img);
                wait_for([&] { return closing.stats().failing; });
                closing.request(new_img);
                const SaveWriter::Stats end = closing.finish();
                check("saves: a last save that cannot be written in time is kept beside the file, and the player is told where", end.failing && end.kept_as == blocked / "e.unsaved.sav" && read_file(end.kept_as) == new_img &&
                      !std::filesystem::exists(blocked / "e.sav.tmp") && play_end_text({.save_file = "e.sav", .save_error = "in use", .save_kept_as = display(end.kept_as)}).contains("e.unsaved.sav"));
            }
            std::filesystem::remove_all(blocked);
        }
        std::filesystem::remove_all(dir);
    }
    // ---- where the game finds its files, and what the player is told at the end
    {
        const fs::path dir = fs::temp_directory_path() / std::format("ndogs_root_selftest_{}", Pacer::now_ns());
        fs::create_directories(dir / "game" / "knowledge");
        fs::create_directories(dir / "game" / "build" / "release");
        fs::create_directories(dir / "sibling" / "knowledge");
        fs::create_directories(dir / "loose");
        check("start: the install is the folder with knowledge/ above the program, not another project the player started it in", install_root(dir / "game" / "build" / "release", dir / "sibling") == dir / "game" &&
                                                                                                                                    install_root(dir / "game", dir / "loose") == dir / "game" && install_root(dir / "loose", dir / "sibling") == dir / "sibling");
        fs::remove_all(dir);
        const std::string closed = play_end_text({}), boot = play_end_text({.error = "no .nds file was found"}), lost = play_end_text({.error = "the device was lost", .started = true, .import = true, .restart = true}),
                          unwritten = play_end_text({.save_file = "x.sav", .save_error = "the disk is full", .restart = true}), refused = play_end_text({.import = true, .restart = true, .import_error = "access denied"});
        auto says = [](const std::string& text, std::initializer_list<std::string_view> parts) { return std::ranges::all_of(parts, [&](std::string_view part) { return text.contains(part); }); };
        check("end: a game the player closed says nothing, and an import or restart that went well neither", closed.empty() && play_end_text({.import = true, .restart = true}).empty());
        check("end: a game that ends by itself says why, before its start as after it, and what it did not do of what was asked",
              says(boot, {"could not start", "no .nds file was found"}) && says(lost, {"had to close", "the device was lost", "not imported"}) && says(unwritten, {"x.sav", "the disk is full", "not started again"}) &&
                  says(refused, {"not imported", "access denied", "starts again"}));
    }
    // ---- the microphone's live input (ui/mic_capture.h) with a backend that delivers what the test says: when the device is open, the signal path, the gate, and the report
    {
        struct FakeBackend final : MicBackend {
            bool is_open = false, fail = false;
            int opens = 0, closes = 0, attempts = 0;
            Deliver sink;
            bool open(u32, const std::string&, Deliver deliver, std::string& why) override {
                ++attempts;
                if (fail) {
                    why = "no device";
                    return false;
                }
                sink = std::move(deliver), is_open = true, ++opens;
                return true;
            }
            void close() override {
                if (is_open) ++closes;
                is_open = false;
            }
            std::string device_name() const override { return "fake microphone"; }
        };
        auto make = [](FakeBackend*& raw) {
            auto b = std::make_unique<FakeBackend>();
            raw = b.get();
            return std::make_unique<MicCapture>(std::move(b));
        };
        {
            FakeBackend* fb = nullptr;
            auto cap = make(fb);
            MicCapture::Config cfg;
            cap->configure(cfg);
            u64 conversions = 0;
            double t = 0;
            for (int i = 0; i < 20; ++i) cap->update(t += 0.1, conversions, false);   // the game does not sample
            check("microphone device: it stays closed while the game does not sample", !fb->is_open && fb->attempts == 0 && cap->indicator() == 0);
            conversions = 100;
            cap->update(t += 0.016, conversions, false);
            check("microphone device: it opens when the game starts sampling and the indicator shows capture", fb->is_open && fb->opens == 1 && cap->open() && cap->indicator() == 1);
            for (int i = 0; i < 60; ++i) cap->update(t += 0.016, conversions += 133, false);
            check("microphone device: it stays open, once, while the conversions go on", fb->is_open && fb->opens == 1 && fb->closes == 0);
            const double last = t;
            cap->update(last + 0.4, conversions, false);
            const bool within_grace = fb->is_open;
            cap->update(last + 0.6, conversions, false);
            check("microphone device: it closes half a second after the game stops sampling, not before", within_grace && !fb->is_open && fb->closes == 1 && cap->indicator() == 0);
            cap->update(last + 5.0, conversions += 133, false);
            check("microphone device: it opens again when the game samples again", fb->is_open && fb->opens == 2);
            cap->finish(last + 6.0);
            std::string text;
            {
                JsonWriter j;
                cap->report(j);
                text = j.text();
            }
            check("microphone diagnostic: the report names the device, both opens and why the first closed", text.find("fake microphone") != std::string::npos && text.find("the game stopped sampling") != std::string::npos && text.find("the run ended") != std::string::npos);
        }
        {
            FakeBackend* fb = nullptr;
            auto cap = make(fb);
            MicCapture::Config cfg;
            cfg.push_to_talk = true;
            cap->configure(cfg);
            u64 conversions = 0;
            double t = 1.0;
            cap->update(t, conversions += 100, false);
            check("microphone device: in push-to-talk mode a sampling game alone does not open it (the indicator waits)", !fb->is_open && cap->indicator() == 2);
            cap->update(t += 0.016, conversions += 100, true);
            check("microphone device: the held key opens it", fb->is_open && cap->indicator() == 1);
            cap->update(t += 0.016, conversions += 100, false);
            check("microphone device: releasing the key closes it at once", !fb->is_open && fb->closes == 1);
        }
        {
            FakeBackend* fb = nullptr;
            auto cap = make(fb);
            MicCapture::Config cfg;
            cfg.enabled = false;
            cap->configure(cfg);
            u64 conversions = 0;
            for (int i = 1; i <= 30; ++i) cap->update(i * 0.016, conversions += 133, true);
            check("microphone device: turned off in the settings it never opens, whatever the game does", fb->attempts == 0 && cap->indicator() == 0);
        }
        {
            FakeBackend* fb = nullptr;
            auto cap = make(fb);
            cap->configure(MicCapture::Config{});
            fb->fail = true;
            u64 conversions = 0;
            double t = 0;
            for (int i = 0; i < 100; ++i) cap->update(t += 0.016, conversions += 133, false);   // 1.6 s of frames
            const int tries = fb->attempts;
            fb->fail = false;
            for (int i = 0; i < 400; ++i) cap->update(t += 0.016, conversions += 133, false);
            check("microphone device: a device that fails to open is tried again every few seconds, not every frame, and opens when it works", tries == 1 && fb->is_open && cap->open());
            JsonWriter j;
            cap->report(j);
            check("microphone diagnostic: the failed open and its error are in the report", j.text().find("no device") != std::string::npos && j.text().find("\"open_failures\": 1") != std::string::npos);
        }
        {
            FakeBackend* fb = nullptr;
            auto cap = make(fb);
            MicCapture::Config cfg;
            cfg.gain = 2.0f;
            cap->configure(cfg);
            cap->update(1.0, 10, false);
            // A ramp: sample i is i / 32000, delivered in chunks of 100 as a driver would.
            std::vector<float> ramp(16000);
            for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = static_cast<float>(i) / 32000.0f;
            for (size_t at = 0; at < ramp.size(); at += 100) fb->sink(ramp.data() + at, 100);
            const u64 c0 = 5000000;
            const float first = cap->read(c0);
            // Anchored 20 ms (320 samples) behind the newest sample (16,000 delivered): position 15,680, doubled by the gain.
            check(std::format("microphone signal: the first read is the sample 20 ms behind the newest, with the input gain ({:.5f})", first), near(first, 15680.0f / 32000.0f * 2.0f, 1e-3f));
            const float later = cap->read(c0 + 33513982 / 100);   // 10 ms of virtual time: 160 samples further
            check(std::format("microphone signal: it advances with the virtual clock (160 samples in 10 ms: {:.5f})", later), near(later, 15840.0f / 32000.0f * 2.0f, 2e-3f));
            const float dry = cap->read(c0 + 33513982);   // a second ahead of what was delivered: the ring has run dry
            JsonWriter j;
            cap->report(j);
            check("microphone signal: reading beyond the delivered samples is silence and is counted", dry == 0.0f && j.text().find("\"conversions_read_while_dry\": 1") != std::string::npos);
        }
        {
            FakeBackend* fb = nullptr;
            auto cap = make(fb);
            MicCapture::Config cfg;
            cfg.gate = 0.05f;
            cap->configure(cfg);
            cap->update(1.0, 10, false);
            std::vector<float> quiet(3200, 0.01f), loud(3200, 0.3f);   // 200 ms each, constant (RMS = the value)
            fb->sink(quiet.data(), quiet.size());
            const float gated = cap->read(1000);
            fb->sink(loud.data(), loud.size());
            fb->sink(loud.data(), loud.size());
            fb->sink(loud.data(), loud.size());
            const float open_ = cap->read(2000000);
            JsonWriter j;
            cap->report(j);
            check(std::format("microphone gate: blocks below the gate read as silence ({:.3f}) and a loud one passes ({:.3f}); the gated blocks are counted", gated, open_), gated == 0.0f && near(open_, 0.3f, 1e-4f) && j.text().find("\"blocks_gated_to_silence\": 20") != std::string::npos);
            const float meter = cap->meter();
            check("microphone meter: it reports the largest sample since the last look, then resets", near(meter, 0.3f, 1e-4f) && cap->meter() == 0.0f);
            check("microphone diagnostic: the report writes counts and levels only (no samples)", j.text().find("input_samples_clipped") != std::string::npos && j.text().size() < 4000);
        }
    }
    // ---- the settings overlay, headless: every page draws, paging, a rebinding, the hand-off of the settings and closing (no window, no GPU: a pretend renderer)
    {
        ImGuiContext* context = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1024, 768);
        io.DeltaTime = 1.0f / 60.0f;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.Fonts->AddFontDefault();
        auto frame = [&](SettingsOverlay& o) {
            ImGui::NewFrame();
            o.draw(1.0f);
            ImGui::Render();
            for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)   // the pretend renderer takes every texture as it comes
                if (tex->Status == ImTextureStatus_WantCreate || tex->Status == ImTextureStatus_WantUpdates) tex->SetTexID(static_cast<ImTextureID>(1)), tex->SetStatus(ImTextureStatus_OK);
                else if (tex->Status == ImTextureStatus_WantDestroy) tex->SetStatus(ImTextureStatus_Destroyed);
            return ImGui::GetDrawData()->CmdListsCount;
        };
        Settings start;
        SettingsOverlay o(start);
        o.sync(start);
        o.set_open(true);
        int drawn = 0;
        for (int page = 0; page < SettingsOverlay::kPages; ++page) {
            o.open_page(page);
            drawn += frame(o) > 0 && frame(o) > 0;
        }
        check(std::format("overlay: every one of the {} pages draws ({} did)", SettingsOverlay::kPages, drawn), drawn == SettingsOverlay::kPages);
        Settings taken;
        check("overlay: drawing the pages changes no setting", !o.take_settings(taken));
        o.open_page(4);
        frame(o);
        o.begin_button_binding(0, false);   // DS A on the keyboard
        check("overlay: choosing a binding's box asks the main thread for the next key", o.capturing());
        o.deliver_capture("key:K");
        frame(o);
        const bool rebound = o.take_settings(taken);
        check(std::format("overlay: the key delivered for a rebinding binds DS A to it (key_overrides A = '{}')", taken.key_overrides.contains("A") ? taken.key_overrides.at("A") : ""),
              rebound && taken.key_overrides.contains("A") && taken.key_overrides.at("A") == "K" && !o.capturing());
        o.sync(taken);
        frame(o);
        o.begin_button_binding(7, true);    // Select on the gamepad: a key is the wrong kind
        o.deliver_capture("key:J");
        frame(o);
        check("overlay: a key delivered for a gamepad box changes nothing", !o.take_settings(taken));
        o.begin_button_binding(7, true);
        o.deliver_capture("pad:leftstick");
        frame(o);
        check("overlay: a gamepad button delivered for a gamepad box binds it", o.take_settings(taken) && taken.pad_overrides.contains("Select") && taken.pad_overrides.at("Select") == "leftstick");
        o.begin_button_binding(1, false);
        o.deliver_capture("");
        frame(o);
        check("overlay: an empty delivery (Escape) cancels the rebinding", !o.take_settings(taken) && !o.capturing());
        // Paging with Page Down from the Controls page (4) lands on Profile and clock (5): its name field's text is the profile's.
        io.AddKeyEvent(ImGuiKey_PageDown, true);
        frame(o);
        io.AddKeyEvent(ImGuiKey_PageDown, false);
        frame(o);
        o.request_back();
        frame(o);
        check("overlay: Escape (request_back) closes it when no popup is open", !o.is_open());
        // Restart game asks first: Cancel sends nothing, Restart sends the restart command (pressed as ImGui's own test engine does, by ID).
        {
            o.set_open(true);
            frame(o);
            const auto press = [&](const char* window, const char* button) {
                ImGuiWindow* w = ImGui::FindWindowByName(window);
                if (!w) return false;
                ImGui::ActivateItemByID(w->GetID(button));
                frame(o);
                frame(o);
                return true;
            };
            (void)o.take_commands();
            const bool asked = press("Settings", "Restart game") && ImGui::FindWindowByName("Restart the game?") && ImGui::FindWindowByName("Restart the game?")->Active;
            const bool cancelled = press("Restart the game?", "Cancel") && o.take_commands().empty();
            press("Settings", "Restart game");
            press("Restart the game?", "Restart");
            const std::vector<OverlayCommand> sent = o.take_commands();
            check("overlay: Restart game asks first; Cancel sends nothing and Restart sends the restart command",
                  asked && cancelled && sent.size() == 1 && sent[0].action == OverlayAction::restart);
            o.request_back();
            frame(o);
        }
        // What the player presses and clicks, as the main thread and the SDL3 backend pass it on.
        {
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
            io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
            const auto page_window = [&]() -> ImGuiWindow* {
                for (ImGuiWindow* w : context->Windows)
                    if (std::string_view(w->Name).starts_with("Settings/page_") && w->ParentWindow == ImGui::FindWindowByName("Settings")) return w;
                return nullptr;
            };
            const auto show = [&](int page) {
                if (!o.is_open()) o.set_open(true);
                o.open_page(page);
                frame(o), frame(o);
            };
            const auto activate = [&](ImGuiWindow* w, const char* item) {
                ImGui::ActivateItemByID(w->GetID(item));
                frame(o), frame(o), frame(o);
            };
            const auto tap = [&](ImGuiKey key) {
                if (key == ImGuiKey_Escape) o.request_back();
                io.AddKeyEvent(key, true), frame(o);
                io.AddKeyEvent(key, false), frame(o);
            };
            const auto text = [&] {   // everything the window writes
                ImGui::NewFrame();
                ImGui::LogToBuffer();
                o.draw(1.0f);
                std::string out = context->LogBuffer.c_str();
                ImGui::LogFinish();
                ImGui::Render();
                return out;
            };
            // Escape and B leave a list, a field or a box first.
            show(0), activate(page_window(), "Full screen mode");
            const bool list = context->OpenPopupStack.Size == 1;
            tap(ImGuiKey_Escape);
            const bool list_only = list && context->OpenPopupStack.Size == 0 && o.is_open();
            show(0), activate(page_window(), "Full screen mode");
            const bool list2 = context->OpenPopupStack.Size == 1;
            tap(ImGuiKey_GamepadFaceRight);
            const bool pad_list_only = list2 && context->OpenPopupStack.Size == 0 && o.is_open();
            show(5), activate(page_window(), "Name");
            const bool field = io.WantTextInput;
            tap(ImGuiKey_Escape);
            const bool field_only = field && !ImGui::IsAnyItemActive() && o.is_open();
            show(5), activate(ImGui::FindWindowByName("Settings"), "Restart game");
            const bool box = context->OpenPopupStack.Size == 1;
            tap(ImGuiKey_Escape);
            const bool box_only = box && context->OpenPopupStack.Size == 0 && o.is_open();
            check("overlay: Escape closes an open list, a text field's editing or a question and not the window, and so does the gamepad's B in a list", list_only && pad_list_only && field_only && box_only);
            tap(ImGuiKey_Escape);
            const bool escaped = !o.is_open();
            show(0), tap(ImGuiKey_GamepadFaceRight);
            check("overlay: with nothing open, Escape and the gamepad's B close the window", escaped && !o.is_open());
            // The gamepad button that answers a rebinding does nothing else. The first frame after the answer can have been prepared before the button went down.
            Settings bound;
            const auto rebind = [&](int row, const char* answer, ImGuiKey key) {
                show(4);
                o.begin_button_binding(row, true);
                frame(o);
                o.deliver_capture(std::string("pad:") + answer);
                frame(o);
                io.AddKeyEvent(key, true), frame(o), frame(o);
                io.AddKeyEvent(key, false), frame(o), frame(o);
                return o.take_settings(bound) && bound.pad_overrides.contains(button_name(row == 0 ? DsButton::A : row == 1 ? DsButton::B : DsButton::L)) && o.is_open() && !o.capturing() && text().contains("Bindings");
            };
            const bool east = rebind(0, "b", ImGuiKey_GamepadFaceRight), shoulder = rebind(4, "rightshoulder", ImGuiKey_GamepadR1);
            check("overlay: binding the gamepad's East button does not close the window, and binding a shoulder does not turn the page", east && shoulder);
            {
                // DS B is on South already: with the gamepad on its box, South pressed as the answer must not choose the box again.
                show(4);
                const ImGuiID table = page_window()->GetID("bindings");
                const int row = 1;
                ImGui::FocusWindow(ImGui::TableFindByID(table)->InnerWindow);
                ImGui::SetNavID(ImHashStr("South (A / Cross)##pad", 0, ImHashData(&row, sizeof row, table)), ImGuiNavLayer_Main, 0, ImRect());
                context->NavInputSource = ImGuiInputSource_Gamepad;
                context->NavCursorVisible = true;
                frame(o);
                tap(ImGuiKey_GamepadFaceDown);
                const bool chosen = o.capturing();
                o.deliver_capture("pad:a");
                tap(ImGuiKey_GamepadFaceDown);
                const bool taken_once = o.take_settings(bound) && bound.pad_overrides.at("B") == "a" && !o.capturing();
                for (int i = 0; i < 4; ++i) frame(o);
                const bool works_again = (io.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) != 0 && (tap(ImGuiKey_GamepadR1), text().contains("Owner"));
                check("overlay: a box chosen with South can be bound to South, and afterwards the gamepad works the window again", chosen && taken_once && works_again);
            }
            // Two monitors of one model: each can be chosen.
            {
                OverlayStatus status;
                status.displays = {"DELL (primary)", "DELL", "DELL"};
                status.audio_devices = {"USB Audio", "USB Audio"};
                status.mic_error = "The recording device did not open: refused.";
                status.audio_error = "No sound: refused.";
                o.publish(status);
                const auto click_third = [&](const char* list) {
                    activate(page_window(), list);
                    const ImGuiWindow* popup = context->OpenPopupStack.Size ? context->OpenPopupStack.back().Window : nullptr;
                    if (!popup) return false;
                    io.AddMousePosEvent(popup->Pos.x + 30, popup->Pos.y + ImGui::GetStyle().WindowPadding.y + ImGui::GetTextLineHeightWithSpacing() * 2.4f), frame(o), frame(o);
                    io.AddMouseButtonEvent(0, true), frame(o), frame(o);
                    io.AddMouseButtonEvent(0, false), frame(o), frame(o);
                    return o.take_settings(bound);
                };
                show(0), activate(page_window(), "Display");
                const bool numbered = text().contains("DELL (2)");
                tap(ImGuiKey_Escape);
                const bool display = click_third("Display") && bound.display == 2;
                show(3);   // the default device, then the two of one name
                const bool device = click_third("Device") && bound.audio_device == "USB Audio";
                check("overlay: of two displays with the same name each has its own number and can be chosen, and so can the second of two sound devices", numbered && display && device);
                show(2);
                const bool mic = o.showing_microphone() && text().contains(status.mic_error);
                show(3);
                const bool audio = !o.showing_microphone() && text().contains(status.audio_error);
                show(2);
                o.set_open(false);
                check("overlay: the Microphone and Audio pages say why a device did not open, and the overlay says when the Microphone page is on screen", mic && audio && !o.showing_microphone());
            }
            // A change of the main thread's own while the window is open survives the player's next edit and one that waits to be taken.
            {
                Settings app = bound;
                app.layout.kind = LayoutKind::separate;
                o.sync(app);
                show(4);
                o.amend([](Settings& s) { s.layout.kind = LayoutKind::vertical; });
                o.begin_button_binding(0, false), o.deliver_capture("key:K"), frame(o);
                o.amend([](Settings& s) { s.mic_clips["1"] = "clip.wav"; });
                const bool taken_edit = o.take_settings(bound);
                check("overlay: closing the second window or binding a recorded clip while the window is open is not undone by the player's edits",
                      taken_edit && bound.layout.kind == LayoutKind::vertical && bound.key_overrides.at("A") == "K" && bound.mic_clips.contains("1"));
            }
        }
        Settings profile = start;
        profile.profile.nickname = "Rex";
        Settings clock = start;
        clock.clock_offset_seconds = 86400;
        check("overlay: a moved clock needs a restart, alone and with the owner profile", !restart_reason(start, clock).empty() && restart_reason(start, clock) != restart_reason(start, profile) &&
              restart_reason(profile, clock) != restart_reason(start, clock) && restart_reason(clock, clock).empty());
        check("overlay: a changed owner profile needs a restart, a changed layout does not", !restart_reason(start, profile).empty() && restart_reason(start, [&] { Settings s = start; s.layout.gap = 8; return s; }()).empty());
        ImGui::DestroyContext(context);
    }
    // ---- the settings file: the fields phase 3 added survive a round trip; a bad one is refused
    {
        Settings s;
        s.fullscreen_mode = FullscreenMode::exclusive;
        s.display = 1;
        s.pad_overrides["A"] = "a,rightstick";
        s.lid_key = "L";
        s.lid_pad = "misc1";
        s.blow_pad = "paddle1";
        s.push_to_talk_pad = "leftshoulder";
        s.audio_device = "Speakers";
        s.profile = {"Mária", 12, 31, 11, 2};
        s.original = false;
        s.render_scale = 3;
        const Settings back = settings_from_json(settings_to_json(s));
        check("settings: the display, gamepad, action, audio device, owner profile, Original and internal resolution fields survive the file",
              back.fullscreen_mode == FullscreenMode::exclusive && back.display == 1 && back.pad_overrides == s.pad_overrides && back.lid_key == "L" && back.lid_pad == "misc1" &&
                  back.blow_pad == "paddle1" && back.push_to_talk_pad == "leftshoulder" && back.audio_device == "Speakers" && back.profile.nickname == "Mária" && back.profile.birth_month == 12 &&
                  back.profile.birth_day == 31 && back.profile.colour == 11 && back.profile.language == 2 && !back.original &&
                  back.render_scale == 3 && effective_render_scale(back) == 3 && effective_render_scale(Settings{}) == 1);
        bool refused_date = false, refused_name = false, refused_pad = false;
        try { settings_from_json(R"({"profile":{"birth_month":2,"birth_day":30}})"); } catch (const Failure&) { refused_date = true; }
        try { settings_from_json(R"({"profile":{"nickname":"ABCDEFGHIJK"}})"); } catch (const Failure&) { refused_name = true; }
        try { settings_from_json(R"({"buttons":{"pad":{"Turbo":"a"}}})"); } catch (const Failure&) { refused_pad = true; }
        bool refused_scale = false;
        try { settings_from_json(R"({"enhancements":{"render_scale":5}})"); } catch (const Failure&) { refused_scale = true; }
        check("settings: an internal resolution above 4 is refused", refused_scale);
        check("settings: 30 February, an 11-character name and a gamepad binding for no DS button are refused", refused_date && refused_name && refused_pad);
        check("settings: the firmware's name is UTF-16 (Mária is 5 characters) and longer names are cut at 10", utf16_nickname("Mária", 10) == u"Mária" && utf16_nickname("ABCDEFGHIJKL", 10).size() == 10);
    }
}

}  // namespace ndogs
