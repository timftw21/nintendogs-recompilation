#include "system/frame_command.h"

#include <format>
#include <map>

#include "common/file.h"
#include "common/option_value.h"
#include "system/hints.h"
#include "video/ppu_reference.h"
#include "video/rasterizer.h"
#include "video/snapshot.h"
#include "video/trace.h"

namespace ndogs {

namespace {

using namespace video;

std::string hex(u32 v) { return std::format("0x{:08x}", v); }
std::string rgb6(u32 c) { return std::format("({}, {}, {})", c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF); }

void write_engine(JsonWriter& j, const FrameInput& in, int e) {
    const LineRegs& r0 = in.line[e][0];
    j.begin_object().field("engine", e == 0 ? "A" : "B").field("screen", in.upper_engine(0) == e ? "top" : "bottom");
    j.field("dispcnt_line0", hex(r0.w[kLwDispcnt])).field("bg_mode", r0.w[kLwDispcnt] & 7).field("display_mode", (r0.w[kLwDispcnt] >> 16) & (e == 0 ? 3 : 1));
    j.key("bgcnt").begin_array();
    for (int n = 0; n < 4; ++n) j.value(hex(r0.w[kLwBgcnt + n] & 0xFFFF));
    j.end_array();
    j.field("bldcnt", hex(r0.w[kLwBld] & 0xFFFF)).field("bldalpha", hex(r0.w[kLwBld] >> 16)).field("bldy", r0.w[kLwBldy]).field("master_bright", hex(r0.w[kLwMasterBright]));
    // The lines on which any register changes from the line before: where the game used a per-line effect.
    std::vector<u32> changes;
    for (u32 y = 1; y < kHeight; ++y) {
        bool differs = in.powcnt1[y] != in.powcnt1[y - 1];
        for (u32 w = 0; w < kLwCount; ++w) {
            if (w == kLwBg2X || w == kLwBg2Y || w == kLwBg3X || w == kLwBg3Y) continue;   // the affine reference points move on every line by definition
            differs = differs || in.line[e][y].w[w] != in.line[e][y - 1].w[w];
        }
        if (differs) changes.push_back(y);
    }
    j.field("lines_where_registers_change", changes.size());
    j.key("first_lines_with_a_change").begin_array();
    for (size_t i = 0; i < changes.size() && i < 16; ++i) j.value(changes[i]);
    j.end_array();
    j.end_object();
}

const char* polygon_mode(u32 attr) {
    switch ((attr >> 4) & 3) {
        case 0: return "modulation";
        case 1: return "decal";
        case 2: return "toon/highlight";
        default: return "shadow";
    }
}

void write_polygon(JsonWriter& j, u32 index, const gx::Polygon& p) {
    j.begin_object().field("index", index).field("attr", hex(p.attr)).field("mode", polygon_mode(p.attr)).field("alpha", (p.attr >> 16) & 31).field("polygon_id", (p.attr >> 24) & 63)
        .field("vertices", p.nverts).field("y_top", p.ytop).field("y_bottom", p.ybot).field("texture_format", (p.texparam >> 26) & 7).field("texparam", hex(p.texparam)).field("texpal", hex(p.texpal));
    j.key("flags").begin_array();
    if (p.translucent) j.value("translucent");
    if (p.wbuffer) j.value("w-buffer");
    if (p.is_shadow_mask) j.value("shadow mask");
    if (p.is_shadow) j.value("shadow");
    if (p.degenerate) j.value("degenerate");
    if (!p.facing_view) j.value("back-facing");
    j.end_array().end_object();
}

int engine_of(const FrameInput& in, const std::string& screen, u32 y) {
    const int upper = in.upper_engine(y);
    if (screen == "top") return upper;
    if (screen == "bottom") return 1 - upper;
    if (screen == "a") return 0;
    if (screen == "b") return 1;
    fail_usage("frame: --pixel wants top, bottom, a or b first, not '{}'", screen);
}

bool trace_pixel(JsonWriter& j, FrameInput& in, const std::string& spec) {
    const size_t c1 = spec.find(','), c2 = c1 == std::string::npos ? c1 : spec.find(',', c1 + 1);
    if (c2 == std::string::npos) fail_usage("frame: --pixel wants screen,x,y (for example top,128,96)");
    const int x = option_number<int>("--pixel's x", std::string_view(spec).substr(c1 + 1, c2 - c1 - 1), 0, static_cast<int>(kWidth) - 1);
    const int y = option_number<int>("--pixel's y", std::string_view(spec).substr(c2 + 1), 0, static_cast<int>(kHeight) - 1);
    const int engine = engine_of(in, spec.substr(0, c1), y);
    Trace2D t2;
    t2.engine = engine, t2.x = x, t2.y = y;
    // Engine A's pixel shows a column of the 3D image, or none, as BG0HOFS scrolls the layer.
    const u32 column = column_3d(in, static_cast<u32>(x), static_cast<u32>(y));
    Trace3D t3;
    t3.x = static_cast<s32>(column), t3.y = y;
    FrameOutput out;
    render_reference(in, out, &t2, engine == 0 && column < kWidth ? &t3 : nullptr);
    j.key("pixel").begin_object().field("screen", spec.substr(0, c1)).field("engine", engine == 0 ? "A" : "B").field("x", x).field("y", y);
    if (!out.problems.empty()) {
        j.key("problems").begin_array();
        for (const std::string& p : out.problems) j.value(p);
        j.end_array().end_object();
        return false;
    }
    if (!(in.powcnt1[y] & 1)) j.field("lcds", "off (POWCNT1 bit 0 is clear): the pixel is black whatever the engine gives");
    if (!t2.recorded) {
        j.field("composed", false).field("why", "the engine does not compose graphics on this line (display mode 0, 2 or 3, or forced blank)");
        j.field("final_pixel", hex(out.screen[in.screen_for(engine, y)][y * kWidth + x]));
        j.end_object();
        return true;
    }
    j.field("dispcnt", hex(t2.dispcnt)).field("window_control", hex(t2.window_control)).field("bldcnt", hex(t2.bldcnt)).field("bldalpha", hex(t2.bldalpha)).field("bldy", t2.bldy).field("master_bright", hex(t2.master_bright));
    j.key("layers").begin_array();
    for (int n = 0; n < 6; ++n) {
        const Trace2D::Layer& l = t2.layers[n];
        j.begin_object().field("layer", l.name).field("enabled", l.enabled).field("allowed_by_window", l.allowed).field("pixel", l.opaque);
        if (l.opaque) j.field("colour_6bit", rgb6(l.colour));
        if (n < 4 || n == 4) j.field("priority", l.priority);
        if (n == 4 && l.opaque) j.field("semi_transparent_or_bitmap", l.semi).field("bitmap_alpha_weight", l.eva);
        if (n == 0 && l.alpha3d) j.field("3d_layer_alpha", l.alpha3d);
        j.end_object();
    }
    j.end_array();
    j.field("top_layer", t2.layers[t2.top].name).field("second_layer", t2.layers[t2.second].name).field("decision", t2.decision).field("composed_6bit", rgb6(t2.composed)).field("final_pixel_rgba8", hex(t2.final_pixel));
    if (engine == 0 && t3.recorded) {
        j.key("engine_3d").begin_object().field("column", column).field("pixel_after_all_passes", std::format("colour {} alpha {}", rgb6(t3.final_pixel & 0xFFFFFF), t3.final_pixel >> 24));
        j.key("polygons_reaching_the_pixel").begin_array();
        for (const Trace3DEvent& e : t3.events) {
            j.begin_object().field("polygon", e.polygon).field("what", e.what).field("polygon_attr", hex(e.attr)).field("depth", e.z).field("depth_buffer", e.dst_z);
            if (e.alpha || e.colour || e.texel_alpha || e.texel) {
                j.field("vertex_colour_6bit", std::format("({}, {}, {})", e.vr, e.vg, e.vb)).field("texture_coordinate_s_t", std::format("({}, {})", e.s, e.t));
                if ((e.texparam >> 26) & 7) j.field("texture_format", (e.texparam >> 26) & 7).field("texel_555", hex(e.texel)).field("texel_alpha", e.texel_alpha);
                j.field("pixel_colour_6bit", rgb6(e.colour)).field("pixel_alpha", e.alpha);
            }
            j.end_object();
        }
        j.end_array().end_object();
    }
    j.end_object();
    return true;
}

}  // namespace

int command_frame(const InstallPaths&, const FrameOptions& options, JsonWriter& result) {
    if (options.directory.empty()) fail("frame needs a capture directory (data/local/captures/frame_<n>_frame, from run --capture)");
    LoadedSnapshot snap = load_video_snapshot(utf8_path(options.directory));
    FrameInput& in = *snap.input;
    result.field("capture", options.directory).field("frame", snap.frame).field("virtual_cycle", snap.cycle).field("register_writes_on_visible_lines", snap.visible_writes);
    if (!options.pixel.empty()) {
        return trace_pixel(result, in, options.pixel) ? 0 : 1;
    }
    result.field("powcnt1", hex(in.powcnt1.front())).field("upper_screen_engine", in.upper_engine(0) == 0 ? "A" : "B").field("dispcapcnt", hex(in.dispcapcnt)).field("display_capture_runs", in.capture);
    result.key("power_changes").begin_array();
    for (u32 y = 1; y < kHeight; ++y)
        if (in.powcnt1[y] != in.powcnt1[y - 1])
            result.begin_object().field("line", y).field("powcnt1", hex(in.powcnt1[y])).field("upper_screen_engine", in.upper_engine(y) == 0 ? "A" : "B").end_object();
    result.end_array();
    result.field("palette_versions", in.palette_versions.size()).field("oam_versions", in.oam_versions.size()).field("vram_map_versions", in.maps.size());
    result.key("engines").begin_array();
    for (int e = 0; e < 2; ++e) write_engine(result, in, e);
    result.end_array();
    const size_t n = in.polygons3d ? in.polygons3d->size() : 0;
    result.key("engine_3d").begin_object().field("polygons", n).field("disp3dcnt", hex(in.regs3d.dispcnt)).field("alpha_ref", in.regs3d.alpha_ref).field("clear_colour", hex(in.regs3d.clear1)).field("clear_depth_and_offset", hex(in.regs3d.clear2)).field("fog_colour", hex(in.regs3d.fog_color));
    const ShadowCarry sc = n ? shadow_stencil_carry(*in.polygons3d) : ShadowCarry{};
    result.field("shadow_polygons", sc.polygons).field("lines_where_melonds_carried_stencil_could_differ", sc.lines_with_carried_mask + sc.lines_reading_stale_row);
    result.key("polygon_list").begin_array();
    for (size_t i = 0; i < n && (options.polygons || i < 32); ++i) write_polygon(result, static_cast<u32>(i), (*in.polygons3d)[i]);
    result.end_array();
    if (n > 32 && !options.polygons) result.field("polygon_list_truncated", "first 32 shown; --polygons lists all");
    result.end_object();
    if (options.lines) {
        result.key("lines").begin_array();
        for (u32 y = 0; y < kHeight; ++y) {
            result.begin_object().field("line", y).field("powcnt1", hex(in.powcnt1[y])).field("palette_version", in.palette_version[y]).field("oam_version", in.oam_version[y]).field("map_version", in.map_version[y]);
            for (int e = 0; e < 2; ++e) {
                const LineRegs& r = in.line[e][y];
                result.key(e == 0 ? "engine_a" : "engine_b").begin_array();
                for (u32 w = 0; w <= kLwWinLatch; ++w) result.value(hex(r.w[w]));
                result.end_array();
            }
            result.end_object();
        }
        result.end_array();
    }
    FrameOutput out;
    render_reference(in, out);
    result.key("problems").begin_array();
    for (const std::string& p : out.problems) result.value(p);
    result.end_array();
    result.field("sprite_limit_lines_a", out.sprite_limit_lines[0]).field("sprite_limit_lines_b", out.sprite_limit_lines[1]);
    return out.problems.empty() ? 0 : 1;
}

}  // namespace ndogs
