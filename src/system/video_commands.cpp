#include "system/video_commands.h"

#include <chrono>
#include <cstring>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <filesystem>
#include <format>
#include <numeric>

#include "common/file.h"
#include "cpu/arena.h"
#include "common/selftest.h"
#include "graphics/png.h"
#include "graphics/ppu_gpu.h"
#include "graphics/scale_tests.h"
#include "video/compare.h"
#include "video/ppu_reference.h"
#include "video/snapshot.h"
#include "system/hostmem.h"
#include "system/machine.h"
#include "system/video_system.h"
#include "video/raster_tests.h"
#include "video/video_tests.h"

namespace ndogs {

namespace {

using Clock = std::chrono::steady_clock;

// A renderer for the known-answer cases: every case is uploaded in full (the mirror holds the previous case's data).
struct GpuRenderer {
    GpuComposer& gpu;
    u64 frame = 0;
    std::vector<u32> pages;
    explicit GpuRenderer(GpuComposer& g) : gpu(g), pages(video::kVramBytes / 4096) { std::iota(pages.begin(), pages.end(), 0u); }
    void operator()(const video::FrameInput& in, video::FrameOutput& out) {
        out = video::FrameOutput();
        out.problems = video::frame_problems(in);
        if (!out.problems.empty()) return;
        gpu.render(in, ++frame, pages, &out);
    }
};

void render_pair(GpuRenderer& gpu, const video::FrameInput& in, video::FrameOutput& reference, video::FrameOutput& other, double& reference_ms, double& gpu_ms) {
    auto t = Clock::now();
    video::render_reference(in, reference);
    reference_ms = std::chrono::duration<double, std::milli>(Clock::now() - t).count();
    t = Clock::now();
    gpu(in, other);
    gpu_ms = std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

// Display capture end to end on the machine, without the game: a capture runs on the GPU, the guest's pages of its result become inaccessible, and the first guest access to one
// syncs them and sees exactly what an eager read-back gives. Windows only (the protection and the fault handler); elsewhere the lazy mode is off and the result is reported as skipped.
bool capture_sync_test(bool validation, JsonWriter& json) {
    json.key("capture_sync").begin_object();
    bool ok = true;
    u32 results[2][2] = {};   // [mode][word at the start, word at the end of the capture]
    for (int mode = 0; mode < 2; ++mode) {
        MachineOptions mo;
        mo.video_gpu = true;
        mo.vk_validation = validation;
        mo.eager_capture = mode == 1;
        Machine m(mo);
        m.current_cpu = -1;
        VideoSystem& v = *m.video;
        if (mode == 0 && !v.lazy_capture) {
            json.field("skipped", "this host cannot protect pages of the DS memory: the lazy mode is off here").end_object();
            return true;
        }
        video_install_capture_fault_handler(m);
        constexpr u64 kLine = kCyclesPerLine;
        // Frame 0 ends; during the following VBlank the game sets up a capture of the graphics screen (a green backdrop) into bank D (LCDC) at offset 0x8000, 256x192.
        m.now = 192 * kLine;
        video_vblank(m);
        video_end_vblank(m);
        m.now = 200 * kLine;
        m.set_vramcnt(3, 0x80);
        m.mem.physical(phys::kPalette)[0] = 0xE0, m.mem.physical(phys::kPalette)[1] = 0x03;
        m.io_write(*m.ctx[0], 0x04000000, 4, 0x00010000, 0);
        m.io_write(*m.ctx[0], 0x04000064, 4, 0x80000000u | 16 | (3u << 16) | (1u << 18) | (3u << 20), 0);
        m.now = kCyclesPerFrame;   // line 0 of the next frame
        video_scanline(m, 0);
        m.now = kCyclesPerFrame + 192 * kLine;
        video_vblank(m);
        video_end_vblank(m);
        const u32 pages = 192 * 512 / 4096;
        if (mode == 0) {
            json.field("pages_owned_after_the_capture", v.owned_pages).field("pages_protected", m.mem.protected_pages()).field("captures_left_on_the_gpu", v.stats.captures_lazy);
            ok = ok && v.owned_pages == pages && m.mem.protected_pages() == pages && v.stats.captures_lazy == 1;
        } else {
            ok = ok && v.owned_pages == 0 && m.mem.protected_pages() == 0;
        }
        // The guest reads the captured bank through its own view (ARM9 LCDC bank D at 0x06860000): the first read of a protected page is the one that syncs.
        const volatile u16* first = reinterpret_cast<const volatile u16*>(arena_ptr(Cpu::arm9, 0x06860000 + 0x8000));
        const volatile u16* last = reinterpret_cast<const volatile u16*>(arena_ptr(Cpu::arm9, 0x06860000 + 0x8000 + 192 * 512 - 2));
        const u32 a = *first, b = *last;
        results[mode][0] = a, results[mode][1] = b;
        if (mode == 0) {
            json.field("first_guest_read_sees", std::format("0x{:04x}", a)).field("last_guest_read_sees", std::format("0x{:04x}", b)).field("syncs", v.stats.capture_syncs).field("syncs_caused_by_a_guest_access", v.stats.capture_faults)
                .field("pages_owned_afterwards", v.owned_pages).field("pages_protected_afterwards", m.mem.protected_pages()).field("sync_ms", v.stats.capture_sync_seconds * 1e3);
            ok = ok && v.stats.capture_syncs == 1 && v.stats.capture_faults == 1 && v.owned_pages == 0 && m.mem.protected_pages() == 0;
        }
        ok = ok && a == 0x83E0 && b == 0x83E0;
        // A guest write to a synced page is uploaded to the mirror by the next frame, so the mirror and the guest agree again.
        *const_cast<volatile u16*>(first) = 0x1234;
        m.now = 2 * kCyclesPerFrame;
        video_scanline(m, 0);
        m.now = 2 * kCyclesPerFrame + 192 * kLine;
        video_vblank(m);
        video_end_vblank(m);
        u32 where = 0;
        const bool mirror = v.composer->mirror_equals(m.mem.physical(phys::kVram), where);
        if (mode == 0) json.field("mirror_equals_guest_after_a_guest_write", mirror);
        ok = ok && mirror;
    }
    ok = ok && results[0][0] == results[1][0] && results[0][1] == results[1][1];
    json.field("lazy_and_eager_agree", results[0][0] == results[1][0] && results[0][1] == results[1][1]);
    json.end_object();
    return ok;
}

// A --survey run goes on past a frame the composers refuse. The VRAM pages that changed for that frame must still reach the GPU's mirror, with the next frame it is given.
bool refused_frame_test(bool validation, JsonWriter& json) {
    MachineOptions mo;
    mo.video_gpu = mo.survey = true;
    mo.vk_validation = validation;
    Machine m(mo);
    m.current_cpu = -1;
    VideoSystem& v = *m.video;
    u8* vram = m.mem.physical(phys::kVram);
    auto end_frame = [&](u64 frame) {
        m.now = frame * kCyclesPerFrame + 192 * kCyclesPerLine;
        video_vblank(m);
        video_end_vblank(m);
    };
    end_frame(0);
    m.now = 200 * kCyclesPerLine;
    m.io_write(*m.ctx[0], 0x04000000, 4, 0x00010007, 0);   // BG mode 7 is reserved
    vram[0x1234] = vram[0x2000] = 0x5A;
    m.now = kCyclesPerFrame;
    video_scanline(m, 0);
    end_frame(1);
    const u64 refused = v.stats.frames_with_problems;
    m.now = kCyclesPerFrame + 200 * kCyclesPerLine;
    m.io_write(*m.ctx[0], 0x04000000, 4, 0x00010000, 0);
    vram[0x2001] = vram[0x5678] = 0xA5;                    // one of the two pages again, and another
    m.now = 2 * kCyclesPerFrame;
    video_scanline(m, 0);
    end_frame(2);
    u32 where = 0;
    const bool mirror = v.composer->mirror_equals(vram, where);
    json.key("refused_frame").begin_object().field("frames_refused", refused).field("mirror_equals_guest_after_the_next_frame", mirror).end_object();
    return refused == 1 && mirror;
}

// How the machine learns which pages of VRAM the CPUs wrote (knowledge/README.md, "Display capture and dirty pages"): the costs of the candidates on this host, measured.
#ifdef _WIN32
thread_local u8* bench_page = nullptr;
LONG CALLBACK bench_fault(PEXCEPTION_POINTERS info) {
    const auto& record = *info->ExceptionRecord;
    if (!bench_page || record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record.ExceptionInformation[0] != 1 ||
        record.ExceptionInformation[1] != reinterpret_cast<u64>(bench_page)) return EXCEPTION_CONTINUE_SEARCH;
    DWORD old = 0;
    return VirtualProtect(bench_page, 4096, PAGE_READWRITE, &old) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
#endif

void measure_dirty_tracking(JsonWriter& json) {
    json.key("dirty_page_mechanisms").begin_object();
#ifdef _WIN32
    constexpr u32 kBytes = 0xA4000, kPages = kBytes / 4096;
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, kBytes, nullptr);
    if (!section) fail("cannot create the dirty-page benchmark mapping");
    std::vector<u8*> views;
    struct Cleanup {
        HANDLE file;
        std::vector<u8*>& views;
        void* handler = nullptr;
        ~Cleanup() {
            if (handler) RemoveVectoredExceptionHandler(handler);
            for (u8* view : views) UnmapViewOfFile(view);
            CloseHandle(file);
        }
    } cleanup{section, views};
    views.reserve(16);
    for (int i = 0; i < 16; ++i) {
        auto* view = static_cast<u8*>(MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, kBytes));
        if (!view) fail("cannot map benchmark view {}", i);
        views.push_back(view);
    }
    // 1. GetWriteWatch only exists for memory allocated with MEM_WRITE_WATCH, which a view of a file mapping is not.
    {
        void* addresses[8];
        ULONG_PTR count = 8;
        DWORD granularity = 0;
        const UINT r = GetWriteWatch(0, views[0], kBytes, addresses, &count, &granularity);
        const DWORD error = r ? GetLastError() : 0;
        json.key("GetWriteWatch_on_a_file_mapping_view").begin_object().field("returned", r).field("windows_error", static_cast<u32>(error)).field("usable", r == 0).end_object();
    }
    auto timed = [](auto&& fn, int iterations) {
        const auto t = Clock::now();
        for (int i = 0; i < iterations; ++i) fn(i);
        return std::chrono::duration<double, std::micro>(Clock::now() - t).count() / iterations;
    };
    // 2. A scan: compare the 164 pages with a shadow copy (what the machine does twice a frame).
    {
        std::vector<u8> shadow(kBytes, 0);
        volatile u32 sink = 0;
        const double us = timed([&](int) { for (u32 p = 0; p < kPages; ++p) sink = sink + (std::memcmp(views[0] + p * 4096, shadow.data() + p * 4096, 4096) != 0); }, 2000);
        json.key("memcmp_scan_of_all_164_pages").begin_object().field("microseconds_per_scan", us).field("scans_per_frame", 2).end_object();
    }
    // 2b. The per-scanline check of the palette and the OAM against the version the frame is using (2 KiB each, 192 times a frame).
    {
        std::vector<u8> a(0x800, 1), b(0x800, 1);
        volatile u32 sink = 0;
        const double us = timed([&](int) { sink = sink + (std::memcmp(a.data(), b.data(), 0x800) != 0) + (std::memcmp(a.data() + 1, b.data() + 1, 0x7FF) != 0); }, 200000);
        json.key("per_scanline_palette_and_oam_check").begin_object().field("microseconds_per_scanline", us).field("microseconds_per_frame_192_lines", us * 192).end_object();
    }
    // 3. Write protection: the cost of protecting a page in every view that shows it, and of the fault of the first write.
    {
        json.key("write_protect_pages").begin_array();
        for (int mirrors : {1, 4, 8, 16}) {
            auto protect = [](u8* page, DWORD flags) {
                DWORD old = 0;
                if (!VirtualProtect(page, 4096, flags, &old)) fail("cannot set benchmark page protection (Windows error {})", GetLastError());
            };
            const double protect_us = timed([&](int i) { for (int v = 0; v < mirrors; ++v) protect(views[v] + (i % kPages) * 4096, PAGE_READONLY); }, 4000);
            for (u32 p = 0; p < kPages; ++p)
                for (int v = 0; v < mirrors; ++v) protect(views[v] + p * 4096, PAGE_READWRITE);
            cleanup.handler = AddVectoredExceptionHandler(1, bench_fault);
            if (!cleanup.handler) fail("cannot install the write benchmark fault handler");
            // Protect a page in the mirrors, write it through the first view: the handler lifts the protection of that view only (the rest stay for the next write).
            const double fault_us = timed([&](int i) {
                const u32 p = i % kPages;
                for (int v = 0; v < mirrors; ++v) protect(views[v] + p * 4096, PAGE_READONLY);
                bench_page = views[0] + p * 4096;
                *static_cast<volatile u8*>(bench_page) = 1;
                bench_page = nullptr;
            }, 4000);
            RemoveVectoredExceptionHandler(cleanup.handler);
            cleanup.handler = nullptr;
            for (u32 p = 0; p < kPages; ++p)
                for (int v = 0; v < mirrors; ++v) protect(views[v] + p * 4096, PAGE_READWRITE);
            json.begin_object().field("views_showing_each_page", mirrors).field("microseconds_to_protect_one_page_in_all_views", protect_us).field("microseconds_protect_plus_first_write_fault_unprotect", fault_us).end_object();
        }
        json.end_array();
    }
#else
    json.field("skipped", "measured on Windows only");
#endif
    json.end_object();
}

}  // namespace

int command_gx(const InstallPaths&, const GxOptions& options, const std::function<int(u64, bool, JsonWriter&)>& live, JsonWriter& result) {
    if (options.bench_dirty) {
        measure_dirty_tracking(result);
        result.field("ok", true);
        return 0;
    }
    if (options.geometry) {
        u32 passed = 0, failed = 0;
        std::vector<std::string> failures;
        auto count = [&](std::string_view name, bool ok) {
            if (ok) ++passed;
            else ++failed, failures.emplace_back(name);
        };
        video::geometry_known_answer_tests(count);
        const u32 geometry_cases = passed + failed;
        video::raster_known_answer_tests("CPU reference", [](const video::FrameInput& in, video::FrameOutput& out) { video::render_reference(in, out); }, count);
        result.key("geometry").begin_object().field("geometry_cases", geometry_cases).field("rasteriser_cases_on_the_reference", passed + failed - geometry_cases).field("passed", passed).field("failed", failed);
        result.key("failures").begin_array();
        for (const std::string& f : failures) result.value(f);
        result.end_array().end_object();
        result.field("ok", failed == 0);
        return failed == 0 ? 0 : 1;
    }
    if (!options.check) fail("gx needs --check, --geometry or --bench-dirty");
    bool ok = true;
    GpuComposer gpu(GpuOptions{options.vk_validation});
    GpuRenderer gpu_render(gpu);
    const video::VideoRenderer reference_render = [](const video::FrameInput& in, video::FrameOutput& out) { video::render_reference(in, out); };
    result.key("known_answer_cases").begin_object();
    {
        u32 passed = 0, failed = 0;
        std::vector<std::string> failures;
        video::video_known_answer_tests("GPU", gpu_render, [&](std::string_view name, bool good) {
            if (good) ++passed;
            else ++failed, failures.emplace_back(name);
        });
        result.field("cases", video::video_known_answer_count()).field("gpu_passed", passed).field("gpu_failed", failed);
        result.key("gpu_failures").begin_array();
        for (const std::string& f : failures) result.value(f);
        result.end_array();
        ok = ok && failed == 0;
        // The harness must be able to fail: the same cases against a renderer that draws nothing.
        u32 control_failed = 0;
        video::video_known_answer_tests("control", [](const video::FrameInput&, video::FrameOutput& out) { out = video::FrameOutput(); }, [&](std::string_view, bool good) { control_failed += good ? 0 : 1; });
        result.field("control_renderer_that_draws_nothing_fails_cases", control_failed);
        ok = ok && control_failed > video::video_known_answer_count() / 2;
        u32 agreeing_cases = 0;
        bool detects = false;
        const std::vector<std::string> disagree = video::video_renderer_agreement(reference_render, gpu_render, agreeing_cases, detects);
        result.field("gpu_equals_reference_on_every_case", disagree.empty()).field("comparison_detects_a_one_pixel_difference", detects);
        result.key("cases_where_gpu_and_reference_differ").begin_array();
        for (const std::string& n : disagree) result.value(n);
        result.end_array();
        ok = ok && disagree.empty() && detects;
    }
    result.end_object();

    ok = capture_sync_test(options.vk_validation, result) && ok;
    ok = refused_frame_test(options.vk_validation, result) && ok;

    {   // the 3D rasteriser: its known answers on the GPU, and the GPU against the reference on random scenes that use every feature
        u32 passed = 0, failed = 0;
        std::vector<std::string> failures;
        video::raster_known_answer_tests("GPU", gpu_render, [&](std::string_view name, bool good) {
            if (good) ++passed;
            else ++failed, failures.emplace_back(name);
        });
        const u32 scenes = 400;
        const video::DifferentialReport d = video::raster_differential(reference_render, gpu_render, scenes, 1);
        result.key("rasteriser").begin_object().field("known_answer_cases_gpu_passed", passed).field("known_answer_cases_gpu_failed", failed);
        result.key("known_answer_failures").begin_array();
        for (const std::string& f : failures) result.value(f);
        result.end_array();
        result.key("differential_gpu_against_reference").begin_object().field("scenes", d.scenes).field("polygons", d.polygons).field("pixels_compared", d.pixels_compared).field("pixels_different", d.pixels_different)
            .field("scenes_that_differ", d.differing_scenes).field("textured_polygons", d.textured).field("compressed_texture_polygons", d.compressed).field("translucent_polygons", d.translucent)
            .field("wireframe_polygons", d.wireframe).field("shadow_polygons", d.shadow).field("shadow_mask_polygons", d.shadow_mask).field("polygons_with_more_than_four_vertices", d.clipped_or_strip)
            .field("w_buffer_scenes", d.wbuffer_scenes).field("anti_aliased_scenes", d.aa_scenes).field("edge_marked_scenes", d.edge_scenes).field("fog_scenes", d.fog_scenes).field("toon_scenes", d.toon_scenes)
            .field("highlight_scenes", d.highlight_scenes).field("clear_image_scenes", d.clear_image_scenes);
        if (!d.first_difference.empty()) result.field("first_difference", d.first_difference);
        result.end_object().end_object();
        ok = ok && failed == 0 && d.differing_scenes == 0;
    }

    {   // the internal resolution enhancement: what the finer screens must show
        u32 passed = 0, failed = 0;
        std::vector<std::string> failures;
        internal_resolution_tests(options.vk_validation, [&](std::string_view name, bool good) {
            if (good) ++passed;
            else ++failed, failures.emplace_back(name);
        });
        result.key("internal_resolution").begin_object().field("cases_passed", passed).field("cases_failed", failed);
        result.key("failures").begin_array();
        for (const std::string& f : failures) result.value(f);
        result.end_array().end_object();
        ok = ok && failed == 0;
    }

    result.key("snapshots").begin_array();
    for (const std::string& dir : options.snapshots) {
        result.begin_object().field("directory", dir);
        try {
            video::LoadedSnapshot snap = video::load_video_snapshot(utf8_path(dir));
            video::FrameOutput reference, other;
            double reference_ms = 0, gpu_ms = 0;
            render_pair(gpu_render, *snap.input, reference, other, reference_ms, gpu_ms);
            const video::Difference d = video::compare_outputs(reference, other);
            result.field("frame", snap.frame).field("register_writes_in_the_log", snap.log_writes).field("reference_ms", reference_ms).field("gpu_ms_including_upload_and_readback", gpu_ms);
            result.key("problems").begin_array();
            for (const std::string& p : reference.problems) result.value(p);
            result.end_array();
            result.key("difference");
            video::write_json(result, d);
            ok = ok && reference.problems.empty() && other.problems.empty() && !d.any();
        } catch (const Failure& f) {
            result.field("error", f.what());
            ok = false;
        }
        result.end_object();
    }
    result.end_array();

    if (options.frames) {
        if (!live) fail("gx --check --frames needs the translated game: this nintendogs-tool was built without it");
        JsonWriter run;
        run.begin_object();
        const int code = live(options.frames, options.vk_validation, run);
        run.end_object();
        result.key("live_frames").json(run.text());
        ok = ok && code == 0;
    }
    gpu.report(result);
    result.field("ok", ok);
    return ok ? 0 : 1;
}

int command_replay(const InstallPaths& paths, const ReplayOptions& options, JsonWriter& result) {
    if (options.directory.empty()) fail("replay needs a snapshot directory");
    video::LoadedSnapshot snap = video::load_video_snapshot(utf8_path(options.directory));
    video::FrameInput& in = *snap.input;
    // One layer: the others are switched off, with the windows and the colour effects (those need other layers to mean anything).
    if (options.layer != "all") {
        u32 keep = 0;
        if (options.layer == "bg0") keep = 0x100;
        else if (options.layer == "bg1") keep = 0x200;
        else if (options.layer == "bg2") keep = 0x400;
        else if (options.layer == "bg3") keep = 0x800;
        else if (options.layer == "obj") keep = 0x1000;
        else if (options.layer != "backdrop") fail("replay: --layer is all, bg0, bg1, bg2, bg3, obj or backdrop");
        for (int e = 0; e < 2; ++e)
            for (u32 y = 0; y < video::kHeight; ++y) {
                video::LineRegs& l = in.line[e][y];
                l.w[video::kLwDispcnt] &= ~0xFF00u | keep;
                l.w[video::kLwBld] &= ~0xC0u;
            }
    }
    video::FrameOutput out;
    const auto t = Clock::now();
    bool via_gpu = options.renderer == "gpu";
    if (!via_gpu && options.renderer != "reference") fail("replay: --renderer is gpu or reference");
    if (via_gpu) {
        GpuComposer gpu(GpuOptions{options.vk_validation});
        GpuRenderer render(gpu);
        render(in, out);
    } else {
        video::render_reference(in, out);
    }
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t).count();
    result.field("snapshot", options.directory).field("frame", snap.frame).field("renderer", options.renderer).field("layer", options.layer).field("ms_including_setup", ms);
    result.key("problems").begin_array();
    for (const std::string& p : out.problems) result.value(p);
    result.end_array();
    result.field("sprite_limit_lines_engine_a", out.sprite_limit_lines[0]).field("sprite_limit_lines_engine_b", out.sprite_limit_lines[1]);
    const bool ok = out.problems.empty();
    result.key("files").begin_array();
    if (ok) {
        const std::filesystem::path dir = paths.local / "replay";
        const std::string suffix = options.layer == "all" ? "" : "_" + options.layer;
        auto write = [&](const std::string& what, const std::vector<u32>& pixels) {
            const std::filesystem::path file = dir / std::format("frame_{:06}_{}{}.png", snap.frame, what, suffix);
            write_png(file, video::kWidth, video::kHeight, pixels.data());
            result.value(display(file));
        };
        const std::string& s = options.screen;
        if (s == "both" || s == "top") write("top", out.screen[0]);
        if (s == "both" || s == "bottom") write("bottom", out.screen[1]);
        if (s == "a" || s == "b") {
            const int e = s == "a" ? 0 : 1;
            std::vector<u32> image(video::kWidth * video::kHeight);
            for (u32 y = 0; y < video::kHeight; ++y) {
                const u32 offset = y * video::kWidth;
                std::memcpy(image.data() + offset, out.screen[in.screen_for(e, y)].data() + offset, video::kWidth * sizeof(u32));
            }
            write(e == 0 ? "engine_a" : "engine_b", image);
        }
        if (s != "both" && s != "top" && s != "bottom" && s != "a" && s != "b") fail("replay: --screen is both, top, bottom, a or b");
    }
    result.end_array();
    result.field("ok", ok);
    return ok ? 0 : 1;
}

}  // namespace ndogs
