// The video side of the machine (see video_system.h).

#include "system/video_system.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#ifdef _WIN32
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#include <format>
#include <fstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "common/file.h"
#include "common/sha256.h"
#include "cpu/stop.h"
#include "graphics/png.h"
#include "graphics/ppu_gpu.h"
#include "system/devices.h"
#include "system/input_script.h"
#include "system/hostmem.h"
#include "system/observe.h"
#include "video/compare.h"
#include "video/frontend.h"
#include "video/ppu_reference.h"
#include "video/rasterizer.h"

namespace ndogs {

static_assert(phys::kVramSize == video::kVramBytes, "the renderer's VRAM array is the machine's");
static_assert(phys::kBankOffset[3] == video::kBankOffset[3] && phys::kBankOffset[8] == video::kBankOffset[8] && phys::kBankSize[4] == video::kBankSize[4], "the same bank layout");

namespace {

using Clock = std::chrono::steady_clock;
double seconds_since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

constexpr u32 kPageBytes = 4096;
thread_local VideoSystem* g_owner = nullptr;
thread_local Machine* g_machine = nullptr;   // the machine whose GPU failures end its run (one machine at a time)

#ifdef _WIN32
thread_local void* g_capture_handler = nullptr;
#endif

void collect_results(VideoSystem& v, const GpuComposer::Result& result, std::string& stop_text) {
    v.stats.gpu_cpu_seconds += result.cpu_seconds;
    for (u32 i = 0; i < result.count; ++i) {
        const auto& r = result.frames[i];
        v.stats.gpu_seconds += r.gpu_seconds;
        ++v.stats.gpu_frames_timed;
        if (!v.reference && r.sprite_limit_lines[0] + r.sprite_limit_lines[1]) ++v.stats.sprite_limit_frames;
        if (r.flags) {
            const u32 bit = r.flags & (~r.flags + 1);
            const auto text = std::format("frame {}: {}", r.collected_frame, video::flag_text(bit));
            ++v.stats.frames_with_problems;
            if (v.stats.problems.size() < 16) v.stats.problems.push_back(text);
            if (stop_text.empty()) stop_text = text;
        }
    }
}

void begin_frame(Machine& m, VideoSystem& v) {
    const u8* live = m.mem.physical(phys::kVram);
    // The shadow takes a change at once, so pages the GPU was not given (their frame could not be rendered, a --survey run goes on) stay listed until it is.
    if (v.mirror_current || !v.gpu) v.dirty_pages.clear();
    v.mirror_current = false;
    const auto kept = static_cast<std::ptrdiff_t>(v.dirty_pages.size());
    for (u32 p = 0; p < video::kVramBytes / kPageBytes; ++p) {
        if (v.owned(p)) continue;   // the GPU holds the newest bytes of a captured page; the guest's copy is stale (and protected)
        if (std::memcmp(live + p * kPageBytes, v.shadow.data() + p * kPageBytes, kPageBytes) == 0) continue;
        std::memcpy(v.shadow.data() + p * kPageBytes, live + p * kPageBytes, kPageBytes);
        ++v.stats.dirty_pages;
        const auto end = v.dirty_pages.begin() + kept;
        if (std::find(v.dirty_pages.begin(), end, p) == end) v.dirty_pages.push_back(p);
    }
    video::FrameInput& in = *v.input;
    in.palette_versions.resize(1);
    in.oam_versions.resize(1);
    std::memcpy(in.palette_versions[0].data(), m.mem.physical(phys::kPalette), 0x800);
    std::memcpy(in.oam_versions[0].data(), m.mem.physical(phys::kOam), 0x800);
    std::memset(in.palette_version, 0, sizeof in.palette_version);
    std::memset(in.oam_version, 0, sizeof in.oam_version);
    v.palette_now = v.oam_now = 0;
    v.frame_open = true;
}

}  // namespace

VideoSystem::VideoSystem() : shadow(video::kVramBytes, 0), input(std::make_unique<video::FrameInput>()) { input->borrowed_vram = shadow.data(); }
VideoSystem::~VideoSystem() {
    if (g_owner == this) {
        g_owner = nullptr;
        gpu_set_stop_hook(nullptr);
        g_machine = nullptr;
#ifdef _WIN32
        if (g_capture_handler) RemoveVectoredExceptionHandler(g_capture_handler);
        g_capture_handler = nullptr;
#endif
    }
}

void video_configure(Machine& m) {
    VideoSystem& v = *m.video;
    const MachineOptions& o = m.options;
    v.gpu = o.video_gpu || (!o.video_reference && (!o.screenshot_frames.empty() || !o.frame_hashes_file.empty() || !o.vram_hash_frames.empty()));
    v.reference = o.video_reference || o.video_check;
    v.check = o.video_check;
    v.verify_mirror = o.video_check;
    for (u64 f : o.screenshot_frames) v.screenshot_frames.insert(f);
    v.screenshot_dir = o.screenshot_dir;
    v.frame_hashes_file = o.frame_hashes_file;
    v.hash_all = !o.frame_hashes_file.empty();
    v.capture_summary_file = o.capture_summary_file;
    if (!v.capture_summary_file.empty()) v.capture_summary_text = "frame\tvirtual_cycle\tgx_commands\tpolygons\tshadow_polygons\tregister_writes_on_visible_lines\tpalette_versions\toam_versions\tvram_pages_changed\tmid_frame_vram_pages\tdisplay_capture\tproblems\n";
    if (v.hash_all) v.frame_hashes_text = "frame\ttop\tbottom\n";
    for (u64 f : o.vram_hash_frames) v.hash_frames.insert(f);
    v.track = v.gpu || v.reference || v.check || !v.screenshot_frames.empty() || !o.snapshot_spec.empty() || v.hash_all || !v.capture_summary_file.empty();
    v.lazy_capture = v.gpu && !v.reference && !v.check && !v.hash_all && v.screenshot_frames.empty() && o.snapshot_spec.empty() && !o.state_hashes && m.mem.physical_protected_supported() && !o.eager_capture;
    if (v.track) {
        v.log.reserve(1 << 16);
        v.dirty_pages.reserve(video::kVramBytes / kPageBytes);
        v.input->palette_versions.reserve(video::kHeight + 1);
        v.input->oam_versions.reserve(video::kHeight + 1);
    }
    if (v.gpu) {
        g_machine = &m;
        g_owner = &v;
        gpu_set_stop_hook([](const std::string& text) {
            static std::string keep;
            keep = text;
            StopDetail d;
            d.text = keep.c_str();
            guest_stop(*g_machine->ctx[0], StopReason::GpuFault, d);
        });
        // Play may raise the internal resolution at any time (graphics/present_ring.h kMaxScale); a tool run keeps the one it was given.
        v.composer = std::make_unique<GpuComposer>(GpuOptions{o.vk_validation, o.present_ring ? 4u : o.render_scale, o.render_scale});
        if (o.present_ring) v.composer->set_present_ring(o.present_ring);
        v.sync_buffer.assign(video::kVramBytes, 0);
    }
    // The first frame begins at time 0: nothing has run, the line event for line 0 does not exist.
    if (v.track) video_scanline(m, 0);
}

void video_sync_captures(Machine& m) {
    VideoSystem& v = *m.video;
    if (!v.owned_pages) return;
    const auto t = Clock::now();
    u8* live = m.mem.physical(phys::kVram);
    if (v.sync_buffer.empty()) fail("video_sync_captures: no buffer (a capture owned pages in a run that does not capture lazily)");
    constexpr u32 kPages = video::kVramBytes / kPageBytes;
    for (u32 p = 0; p < kPages;) {
        if (!v.owned(p)) { ++p; continue; }
        u32 q = p;
        while (q < kPages && v.owned(q)) ++q;
        const u32 offset = p * kPageBytes, size = (q - p) * kPageBytes;
        v.composer->read_vram(offset, size, v.sync_buffer.data());   // waits, with a time limit, for the GPU to finish what it was given
        m.mem.protect_physical(phys::kVram + offset, size, false);
        std::memcpy(live + offset, v.sync_buffer.data(), size);
        std::memcpy(v.shadow.data() + offset, v.sync_buffer.data(), size);
        for (u32 k = p; k < q; ++k) v.owned_bits[k >> 6] &= ~(1ull << (k & 63));
        v.stats.capture_pages_synced += q - p;
        p = q;
    }
    v.owned_pages = 0;
    ++v.stats.capture_syncs;
    const double s = seconds_since(t);
    v.stats.capture_sync_seconds += s;
    v.stats.capture_sync_max_seconds = std::max(v.stats.capture_sync_max_seconds, s);
}

// A guest access to a page the machine protected: either a display capture's result the GPU still owns (synced here), or the destination of a capture that is running in this frame
// (the window above). Returns true when the access can go on.
bool video_capture_fault(Machine& m, u64 host, int cpu, u32 guest_address, bool write) {
    if (!m.video) return false;
    VideoSystem& v = *m.video;
    const u32 page = (m.mem.protected_offset(host) - phys::kVram) / kPageBytes;
    if (page >= video::kVramBytes / kPageBytes) return false;
    if ((v.window_bits[page >> 6] >> (page & 63)) & 1) {
        // The capture's destination is being written: a guest access now sees or changes a half-captured bitmap on the hardware. Count it; the reference and check runs stop.
        ++v.stats.capture_window_accesses;
        if (v.stats.capture_window_first.empty()) {
            v.stats.capture_window_frame = m.frames + 1;
            v.stats.capture_window_first = std::format("frame {}: the {} {} guest address 0x{:08x} while a display capture was writing its destination", m.frames + 1, cpu == 0 ? "ARM9" : cpu == 1 ? "ARM7" : "host",
                                                       write ? "wrote" : "read", guest_address);
        }
        constexpr u32 kPages = video::kVramBytes / kPageBytes;
        for (u32 p = 0; p < kPages; ++p)
            if ((v.window_bits[p >> 6] >> (p & 63)) & 1) {
                if (!v.owned(p)) m.mem.protect_physical(phys::kVram + p * kPageBytes, kPageBytes, false);
                v.window_bits[p >> 6] &= ~(1ull << (p & 63));
            }
        v.window_pages = 0;
        if ((v.reference || v.check) && !m.options.survey) {
            static std::string keep;
            keep = v.stats.capture_window_first;
            StopDetail d;
            d.value = static_cast<u32>(m.frames + 1);
            d.address = guest_address;
            d.text = keep.c_str();
            guest_stop(*m.ctx[cpu < 0 ? 0 : cpu], StopReason::UnsupportedVideo, d);
        }
    }
    if (v.owned(page)) {
        ++v.stats.capture_faults;
        video_sync_captures(m);
        // A read of an older capture must leave the current capture's destination guarded.
        if (v.window_pages)
            for (u32 p = 0; p < video::kVramBytes / kPageBytes; ++p)
                if ((v.window_bits[p >> 6] >> (p & 63)) & 1) m.mem.protect_physical(phys::kVram + p * kPageBytes, kPageBytes, true);
    }
    return true;
}

#ifdef _WIN32
namespace {
LONG CALLBACK capture_fault_handler(PEXCEPTION_POINTERS info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || !g_machine) return EXCEPTION_CONTINUE_SEARCH;
    const u64 address = info->ExceptionRecord->ExceptionInformation[1];
    return video_capture_fault(*g_machine, address, -1, static_cast<u32>(address), info->ExceptionRecord->ExceptionInformation[0] == 1) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
}  // namespace
void video_install_capture_fault_handler(Machine& m) {
    g_machine = &m;
    g_owner = m.video.get();
    if (!g_capture_handler) g_capture_handler = AddVectoredExceptionHandler(1, capture_fault_handler);
    if (!g_capture_handler) fail("cannot install the display capture fault handler");
}
#else
void video_install_capture_fault_handler(Machine&) {}
#endif

void video_log_write(Machine& m, int cpu, u32 offset, u8 width, u32 value) {
    VideoSystem& v = *m.video;
    if (!v.track) return;
    if (v.log.size() == v.log.capacity()) {
        v.log_overflowed = true;   // the frame cannot be rebuilt: video_vblank reports it
        return;
    }
    v.log.push_back({static_cast<u16>(m.video_line()), static_cast<u16>(offset), width, static_cast<u8>(m.in_dma ? 2 : cpu), 0, value});
    ++v.stats.log_writes;
}

void video_scanline(Machine& m, u32 line) {
    VideoSystem& v = *m.video;
    if (!v.track) return;
    if (line == 0) {
        const auto t = Clock::now();
        if (m.obs->snapshots) video_sync_captures(m);
        begin_frame(m, v);
        // A capture that runs in this frame (DISPCAPCNT bit 31 set at scanline 0): its destination is protected until VBlank so that a guest access in between is found.
        if ((m.display_io[video::kDispcapcnt + 3] & 0x80) && m.mem.physical_protected_supported()) {
            u32 cap;
            std::memcpy(&cap, &m.display_io[video::kDispcapcnt], 4);
            video::ByteRange ranges[2];
            const int n = video::capture_ranges(cap, ranges);
            for (int i = 0; i < n; ++i)
                for (u32 p = ranges[i].offset / kPageBytes; p < (ranges[i].offset + ranges[i].size) / kPageBytes; ++p) {
                    if (!v.owned(p)) m.mem.protect_physical(phys::kVram + p * kPageBytes, kPageBytes, true);
                    if (!((v.window_bits[p >> 6] >> (p & 63)) & 1)) v.window_bits[p >> 6] |= 1ull << (p & 63), ++v.window_pages;
                }
        }
        v.stats.track_seconds += seconds_since(t);
        return;
    }
    if (line >= video::kHeight || !v.frame_open) return;
    // A palette or OAM change made on an earlier line is in effect from this line on (a new version); most frames have none.
    video::FrameInput& in = *v.input;
    if (std::memcmp(in.palette_versions[v.palette_now].data(), m.mem.physical(phys::kPalette), 0x800) != 0) {
        v.palette_now = static_cast<u32>(in.palette_versions.size());
        in.palette_versions.emplace_back();
        std::memcpy(in.palette_versions.back().data(), m.mem.physical(phys::kPalette), 0x800);
    }
    if (std::memcmp(in.oam_versions[v.oam_now].data(), m.mem.physical(phys::kOam), 0x800) != 0) {
        v.oam_now = static_cast<u32>(in.oam_versions.size());
        in.oam_versions.emplace_back();
        std::memcpy(in.oam_versions.back().data(), m.mem.physical(phys::kOam), 0x800);
    }
    in.palette_version[line] = static_cast<u8>(std::min<u32>(v.palette_now, 255));
    in.oam_version[line] = static_cast<u8>(std::min<u32>(v.oam_now, 255));
}

void video_vblank(Machine& m) {
    VideoSystem& v = *m.video;
    if (!v.track || !v.frame_open) return;
    if (v.window_pages) {   // the capture's window ends here: the destination pages not owned by the GPU are open again
        constexpr u32 kPages = video::kVramBytes / kPageBytes;
        for (u32 p = 0; p < kPages; ++p)
            if ((v.window_bits[p >> 6] >> (p & 63)) & 1) {
                if (!v.owned(p)) m.mem.protect_physical(phys::kVram + p * kPageBytes, kPageBytes, false);
                v.window_bits[p >> 6] &= ~(1ull << (p & 63));
            }
        v.window_pages = 0;
    }
    const auto t0 = Clock::now();
    video::FrameInput& in = *v.input;
    const u64 frame = m.frames;
    ++v.stats.frames;
    in.vram_own.clear();
    in.borrowed_vram = v.shadow.data();
    in.polygons3d = m.gx->polygons;
    if (in.polygons3d && !in.polygons3d->empty()) {
        const video::ShadowCarry sc = video::shadow_stencil_carry(*in.polygons3d);
        if (sc.polygons) ++v.stats.frames_with_shadow_polygons;
        if (sc.any()) {
            ++v.stats.frames_with_shadow_stencil_carry;
            v.stats.shadow_lines_with_carried_mask += sc.lines_with_carried_mask, v.stats.shadow_lines_reading_stale_row += sc.lines_reading_stale_row;
            if (v.stats.shadow_first.empty()) v.stats.shadow_first = std::format("frame {}, line {}", m.frames, sc.first_line);
        }
    }
    in.regs3d = m.gx->regs;
    in.problems.clear();
    if (v.log_overflowed) in.problems.push_back("the log of 2D register writes overflowed (65,536 writes in one frame): the frame cannot be rebuilt");
    v.log_overflowed = false;
    if (in.palette_versions.size() > 1) ++v.stats.frames_with_palette_changes;
    if (in.oam_versions.size() > 1) ++v.stats.frames_with_oam_changes;
    v.stats.palette_versions += in.palette_versions.size() - 1;
    v.stats.oam_versions += in.oam_versions.size() - 1;
    v.stats.max_versions = std::max<u64>(v.stats.max_versions, std::max(in.palette_versions.size(), in.oam_versions.size()));
    if (in.palette_versions.size() > 255 || in.oam_versions.size() > 255) in.problems.push_back("more than 255 palette or OAM versions in one frame");
    // The registers of every line, from the previous VBlank's registers and the log.
    u8 vramcnt[9];
    std::memcpy(vramcnt, v.base_vramcnt, 9);
    u32 dispcapcnt = 0;
    v.latch_before = v.latch;
    std::vector<std::array<u8, 9>> versions;
    video::build_line_regs(v.base_regs, v.log, v.latch, in.line, dispcapcnt, v.base_powcnt1, vramcnt, in.powcnt1, versions, in.map_version);
    in.dispcapcnt = dispcapcnt;
    in.capture = (dispcapcnt >> 31) & 1;
    in.maps.assign(versions.size(), video::VramMap{});
    for (size_t i = 0; i < versions.size(); ++i)
        if (const std::string overlap = video::build_vram_map(versions[i].data(), in.maps[i]); !overlap.empty()) in.problems.push_back(overlap);
    if (versions.size() > 1) ++v.stats.frames_with_vram_remaps;
    const u32 visible_writes = video::visible_line_writes(v.log);
    if (visible_writes) ++v.stats.frames_with_visible_register_writes;
    // VRAM written while the visible lines were drawn: the frame is composed from what it held when they began (the shadow). The line of such a write is not known, so a write that
    // the composition read is a difference the renderers cannot reproduce: with the CPU reference running (it knows which pages it read) that is a problem and stops the frame; without
    // it (the GPU alone does not report reads) it is counted as possibly read.
    std::vector<u32> mid_changed;
    {
        const u8* live = m.mem.physical(phys::kVram);
        for (u32 p = 0; p < video::kVramBytes / kPageBytes; ++p) {
            if (v.owned(p)) continue;
            if (std::memcmp(live + p * kPageBytes, v.shadow.data() + p * kPageBytes, kPageBytes) != 0) mid_changed.push_back(p);
        }
        v.stats.mid_frame_vram_pages += mid_changed.size();
        if (!mid_changed.empty()) ++v.stats.frames_with_mid_frame_vram;
    }
    v.stats.track_seconds += seconds_since(t0);

    const bool want_screenshot = v.screenshot_frames.contains(frame);
    const video::FrameOutput* shown = nullptr;
    std::vector<std::string> problems = video::frame_problems(in);
    std::string stop_text;   // why the run must stop at the end of this VBlank (empty: no need)
    bool stop_is_mismatch = false;
    if (problems.empty()) {
        if (v.reference) {
            const auto t = Clock::now();
            video::render_reference(in, v.reference_output);
            v.stats.reference_seconds += seconds_since(t);
            shown = &v.reference_output;
            problems = v.reference_output.problems;
            u32 read_changed = 0, first_page = 0;
            for (u32 p : mid_changed)
                if (v.reference_output.vram_pages_read[p >> 6] >> (p & 63) & 1) {
                    if (!read_changed) first_page = p;
                    ++read_changed;
                }
            // A write during the visible lines to a page the composition read: the write's line is not known, so the frame is rendered again with the VRAM as the lines left it. The
            // true output is, line by line, one or the other (a line reads a page before or after the write); if the two renderings are identical the write cannot have changed the frame
            // whenever it came, and the frame is exact. Otherwise it is not known.
            bool harmless = false;
            video::Difference both_ways;
            if (read_changed) {
                video::FrameInput after = in;
                after.borrowed_vram = m.mem.physical(phys::kVram);
                video::render_reference(after, v.after_output);
                both_ways = video::compare_outputs(v.reference_output, v.after_output);
                harmless = !both_ways.any();
            }
            u32 bank = 0;
            if (read_changed) {
                while (bank < 8 && first_page * kPageBytes >= phys::kBankOffset[bank + 1]) ++bank;
            }
            if (read_changed && harmless) {
                ++v.stats.mid_frame_writes_proved_harmless;
                if (v.stats.harmless_frames.size() < 16) v.stats.harmless_frames.push_back(std::format("frame {}: {} page(s), the first at VRAM array offset 0x{:x} (bank {})", frame, read_changed, first_page * kPageBytes, "ABCDEFGHI"[bank]));
            } else if (read_changed) {
                ++v.stats.frames_with_relevant_mid_frame_vram;
                {
                    const std::string text = std::format("VRAM was written during the visible lines on {} page(s) the composition read (the first at VRAM array offset 0x{:x}, bank {}): the line of the write is not known and the frame differs by it ({}), so it cannot be rendered exactly", read_changed, first_page * kPageBytes, "ABCDEFGHI"[bank], video::describe(both_ways));
                    // --survey (a diagnostic, never a result): the frame is rendered with the VRAM as the visible lines began and the write is recorded, so that a run can go on to check later frames.
                    if (m.options.survey) {
                        if (v.stats.survey_notes.size() < 16) v.stats.survey_notes.push_back(std::format("frame {}: {}", frame, text));
                    } else {
                        problems.push_back(text);
                    }
                }
            }
        } else if (!mid_changed.empty()) {
            ++v.stats.frames_with_possibly_relevant_mid_frame_vram;
        }
        if (v.gpu && problems.empty()) {
            const bool readback = want_screenshot || v.check || v.hash_all;
            const GpuComposer::Result r = v.composer->render(in, frame, v.dirty_pages, readback ? &v.gpu_output : nullptr);
            v.mirror_current = true;
            collect_results(v, r, stop_text);
            if (readback) {
                shown = &v.gpu_output;
                if (v.check && v.reference) {
                    const auto t = Clock::now();
                    const video::Difference diff = video::compare_outputs(v.reference_output, v.gpu_output);
                    v.stats.compare_seconds += seconds_since(t);
                    if (diff.any()) {
                        ++v.stats.mismatches;
                        if (v.stats.first_mismatch.empty()) {
                            v.stats.first_mismatch = std::format("frame {}: {}", frame, video::describe(diff));
                            JsonWriter j;
                            video::write_json(j, diff);
                            v.stats.first_mismatch_json = j.text();
                        }
                    }
                }
            }
        }
        ++v.stats.rendered;
    }
    if (!problems.empty()) {
        ++v.stats.frames_with_problems;
        if (v.stats.problems.size() < 16) v.stats.problems.push_back(std::format("frame {}: {}", frame, problems.front()));
        if (stop_text.empty()) stop_text = std::format("frame {}: {}", frame, problems.front());
    }
    if (v.reference && shown && v.reference_output.sprite_limit_lines[0] + v.reference_output.sprite_limit_lines[1]) ++v.stats.sprite_limit_frames;
    if (v.check && !v.stats.first_mismatch.empty() && stop_text.empty()) {
        stop_text = v.stats.first_mismatch;
        stop_is_mismatch = true;
    }
    if (!v.capture_summary_file.empty()) {
        // One line for every VBlank: what the frame consisted of (the full state of chosen frames is in the captures next to this file).
        const u64 cmds = m.stats.geometry_commands;
        const video::ShadowCarry sc = in.polygons3d && !in.polygons3d->empty() ? video::shadow_stencil_carry(*in.polygons3d) : video::ShadowCarry{};
        v.capture_summary_text += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", frame, m.now, cmds - v.last_gx_commands, in.polygons3d ? in.polygons3d->size() : 0, sc.polygons, visible_writes,
                                              in.palette_versions.size(), in.oam_versions.size(), v.dirty_pages.size(), mid_changed.size(), in.capture ? 1 : 0, problems.size());
        v.last_gx_commands = cmds;
    }
    if (v.hash_all) {
        // FNV-1a over the RGB bytes of each screen: the hash tools/melonds-frames and `compare` compute for their images, so that frames can be aligned without the PNGs.
        auto hash_screen = [&](int screen) {
            u64 h = 0xCBF29CE484222325ull;
            if (shown && problems.empty())
                for (u32 p : shown->screen[screen])
                    for (int shift : {0, 8, 16}) h = (h ^ ((p >> shift) & 0xFF)) * 0x100000001B3ull;
            return h;
        };
        v.frame_hashes_text += (shown && problems.empty()) ? std::format("{}\t{:016x}\t{:016x}\n", frame, hash_screen(0), hash_screen(1)) : std::format("{}\tunrendered\tunrendered\n", frame);
    }
    if (want_screenshot && shown && problems.empty()) {
        for (int screen = 0; screen < 2; ++screen)
            write_png(v.screenshot_dir / std::format("frame_{:06}_{}.png", frame, screen == 0 ? "top" : "bottom"), video::kWidth, video::kHeight, shown->screen[screen].data());
    }
    // Display capture ran during this frame: the game sees its result. Only the bytes the capture wrote are copied into the guest's VRAM (the CPUs may have written elsewhere).
    if (in.capture && problems.empty()) {
        // snapshot_write runs after capture. Its renderer input must still describe scanline zero.
        if (m.obs->snapshots) in.vram_own = v.shadow;
        video::ByteRange ranges[2];
        const int n = video::capture_ranges(in.dispcapcnt, ranges);
        u8* live = m.mem.physical(phys::kVram);
        ++v.stats.captures;
        for (int i = 0; i < n; ++i) {
            const video::ByteRange& r = ranges[i];
            if (v.lazy_capture) {
                // The GPU holds the result; the guest's pages become inaccessible until the first access syncs them (video_sync_captures).
                for (u32 p = r.offset / kPageBytes; p < (r.offset + r.size) / kPageBytes; ++p)
                    if (!v.owned(p)) v.owned_bits[p >> 6] |= 1ull << (p & 63), ++v.owned_pages;
                m.mem.protect_physical(phys::kVram + r.offset, r.size, true);
                continue;
            }
            if (shown && !shown->vram_after_capture.empty()) {
                std::memcpy(live + r.offset, shown->vram_after_capture.data() + r.offset, r.size);
            } else {
                v.composer->read_vram(r.offset, r.size, live + r.offset);
            }
            std::memcpy(v.shadow.data() + r.offset, live + r.offset, r.size);
        }
        if (v.lazy_capture) {
            ++v.stats.captures_lazy;
            v.stats.capture_pages_owned_peak = std::max<u64>(v.stats.capture_pages_owned_peak, v.owned_pages);
        }
    }
    // The GPU's mirror of VRAM equals the guest's (the check mode compares them every frame, after the capture's result is in the guest's copy too).
    if (v.verify_mirror && v.gpu && problems.empty()) {
        u32 first = 0;
        if (!v.composer->mirror_equals(v.shadow.data(), first)) {
            ++v.stats.mismatches;
            if (v.stats.first_mismatch.empty()) v.stats.first_mismatch = std::format("frame {}: the GPU's VRAM mirror differs from the guest's at byte 0x{:x}", frame, first);
        }
    }
    if (v.check && !v.stats.first_mismatch.empty() && stop_text.empty()) {
        stop_text = v.stats.first_mismatch;
        stop_is_mismatch = true;
    }
    // The capture that ran in this frame ends on scanline 192 whatever its size (GBATEK, DS Video Capture): the busy bit clears. A start requested during the visible lines (no capture
    // ran) stays set: it begins at the next scanline 0.
    if (in.capture && (m.display_io[video::kDispcapcnt + 3] & 0x80)) m.display_io[video::kDispcapcnt + 3] &= 0x7F;
    v.pending_stop = stop_text;
    v.pending_stop_is_mismatch = stop_is_mismatch;
}

static void check_video_stop(Machine& m, VideoSystem& v);

void video_finish(Machine& m) {
    VideoSystem& v = *m.video;
    if (!v.composer) return;
    v.pending_stop_is_mismatch = false;
    collect_results(v, v.composer->finish(), v.pending_stop);
    check_video_stop(m, v);
}

void video_end_vblank(Machine& m) {
    VideoSystem& v = *m.video;
    if (!v.track || !v.frame_open) return;
    if (v.hash_frames.contains(m.frames)) {   // the lazy/eager equivalence check: every captured page synced into the guest's VRAM, then VRAM hashed
        video_sync_captures(m);
        v.vram_hashes.emplace_back(m.frames, hex(Sha256::of(std::span<const u8>(m.mem.physical(phys::kVram), video::kVramBytes))).substr(0, 16));
    }
    std::memcpy(v.base_regs[0], &m.display_io[0], video::kRegBytes);
    std::memcpy(v.base_regs[1], &m.display_io[0x1000], video::kRegBytes);
    std::memcpy(v.base_vramcnt, m.vramcnt, 9);
    v.base_powcnt1 = m.powcnt1;
    v.log.clear();
    v.frame_open = false;
    check_video_stop(m, v);
}

static void check_video_stop(Machine& m, VideoSystem& v) {
    // A frame the pipeline cannot render exactly stops the run, naming the feature (survey runs record it and go on).
    if (!v.pending_stop.empty() && !m.options.survey && (v.reference || v.gpu)) {
        static std::string keep;
        keep = v.pending_stop;
        v.pending_stop.clear();
        StopDetail d;
        d.value = static_cast<u32>(m.frames);
        d.text = keep.c_str();
        guest_stop(*m.ctx[0], v.pending_stop_is_mismatch ? StopReason::VideoMismatch : StopReason::UnsupportedVideo, d);
    }
    v.pending_stop.clear();
}

void video_report(Machine& m, JsonWriter& json) {
    VideoSystem& v = *m.video;
    if (!v.hash_frames.empty() && v.track && (v.vram_hashes.empty() || v.vram_hashes.back().first != m.frames)) {   // the end of the run is hashed too
        video_sync_captures(m);
        v.vram_hashes.emplace_back(m.frames, hex(Sha256::of(std::span<const u8>(m.mem.physical(phys::kVram), video::kVramBytes))).substr(0, 16));
    }
    if (v.hash_all) write_text(v.frame_hashes_file, v.frame_hashes_text);
    if (!v.capture_summary_file.empty()) write_text(v.capture_summary_file, v.capture_summary_text);
    json.key("video").begin_object();
    json.field("tracking", v.track).field("renderers", std::string(v.reference ? "reference " : "") + (v.gpu ? "gpu" : ""));
    const auto& s = v.stats;
    json.field("frames_tracked", s.frames).field("frames_rendered", s.rendered).field("frames_with_problems", s.frames_with_problems);
    json.key("per_line_state").begin_object().field("register_writes_logged", s.log_writes).field("frames_with_register_writes_on_visible_lines", s.frames_with_visible_register_writes)
        .field("frames_with_palette_changes_on_a_line", s.frames_with_palette_changes).field("extra_palette_versions", s.palette_versions).field("frames_with_oam_changes_on_a_line", s.frames_with_oam_changes)
        .field("extra_oam_versions", s.oam_versions).field("most_versions_in_a_frame", s.max_versions).field("frames_with_vram_bank_remaps_on_a_line", s.frames_with_vram_remaps).end_object();
    json.key("vram").begin_object().field("pages_uploaded_in_total", s.dirty_pages).field("frames_written_on_visible_lines", s.frames_with_mid_frame_vram).field("pages_written_on_visible_lines", s.mid_frame_vram_pages)
        .field("frames_with_a_visible_line_write_to_a_page_the_composition_read", s.frames_with_relevant_mid_frame_vram).field("frames_where_that_cannot_be_told_gpu_only", s.frames_with_possibly_relevant_mid_frame_vram).end_object();
    json.key("seconds").begin_object().field("tracking", s.track_seconds).field("reference", s.reference_seconds).field("gpu_cpu_side", s.gpu_cpu_seconds).field("comparison", s.compare_seconds).end_object();
    if (s.rendered) {
        json.key("per_frame_ms").begin_object().field("tracking", s.track_seconds * 1e3 / static_cast<double>(s.frames)).field("reference", s.reference_seconds * 1e3 / static_cast<double>(s.rendered))
            .field("gpu_cpu_side", s.gpu_cpu_seconds * 1e3 / static_cast<double>(s.rendered)).end_object();
    }
    json.key("display_capture").begin_object().field("lazy", v.lazy_capture).field("captures", s.captures).field("captures_left_on_the_gpu", s.captures_lazy).field("syncs", s.capture_syncs)
        .field("syncs_caused_by_a_guest_access", s.capture_faults).field("pages_synced", s.capture_pages_synced).field("most_pages_owned_at_once", s.capture_pages_owned_peak)
        .field("sync_seconds_total", s.capture_sync_seconds).field("sync_seconds_longest", s.capture_sync_max_seconds).field("guest_accesses_to_the_destination_while_a_capture_wrote_it", s.capture_window_accesses)
        .field("first_such_access", s.capture_window_first).end_object();
    {   // the geometry engine's arithmetic: host time per frame (rdtsc around each command, calibrated against the host clock)
        const GeometryState& g = *m.gx;
        if (g.tick_origin && v.stats.frames) {
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - g.clock_origin).count();
            const double hz = seconds > 0 ? static_cast<double>(__rdtsc() - g.tick_origin) / seconds : 0;
            json.key("geometry_engine").begin_object().field("commands", g.engine_commands_timed).field("ms_per_frame", hz > 0 ? static_cast<double>(g.engine_ticks) / hz * 1e3 / static_cast<double>(v.stats.frames) : 0.0)
                .field("commands_per_frame", static_cast<double>(g.engine_commands_timed) / static_cast<double>(v.stats.frames)).end_object();
        }
    }
    if (m.script) {
        json.key("script").begin_object().field("file", m.script->file).field("events", m.script->events.size()).field("events_applied", m.script_applied).field("last_event_frame", m.script->last_frame);
        json.key("marks").begin_array();
        for (const auto& [frame, name] : m.script->marks) json.begin_object().field("frame", frame).field("name", name).field("reached", m.frames >= frame).end_object();
        json.end_array().end_object();
    }
    json.key("vram_hashes").begin_array();
    for (const auto& [frame, h] : v.vram_hashes) json.begin_object().field("frame", frame).field("sha256_first_16", h).end_object();
    json.end_array();
    json.field("mid_frame_vram_writes_proved_harmless", s.mid_frame_writes_proved_harmless);
    if (!s.harmless_frames.empty()) {
        json.key("mid_frame_vram_writes_proved_harmless_frames").begin_array();
        for (const std::string& n : s.harmless_frames) json.value(n);
        json.end_array();
    }
    if (!s.survey_notes.empty()) {
        json.key("survey_notes").begin_array();
        for (const std::string& n : s.survey_notes) json.value(n);
        json.end_array();
    }
    json.key("shadow_stencil").begin_object().field("frames_with_shadow_polygons", s.frames_with_shadow_polygons).field("frames_where_melonds_carried_stencil_could_differ", s.frames_with_shadow_stencil_carry)
        .field("lines_with_a_carried_mask", s.shadow_lines_with_carried_mask).field("lines_reading_a_stale_row", s.shadow_lines_reading_stale_row).field("first", s.shadow_first.empty() ? std::string("none") : s.shadow_first).end_object();
    json.field("frames_where_the_obj_time_limit_cut_sprites", s.sprite_limit_frames).field("mismatches_between_gpu_and_reference", s.mismatches);
    if (!s.first_mismatch.empty()) json.field("first_mismatch", s.first_mismatch);
    if (!s.first_mismatch_json.empty()) json.key("first_mismatch_difference").json(s.first_mismatch_json);
    json.key("problems").begin_array();
    for (const std::string& p : s.problems) json.value(p);
    json.end_array();
    if (v.composer) v.composer->report(json);
    json.end_object();
}

}  // namespace ndogs
