#pragma once
// The video side of the machine (DESIGN.txt section 4, step 4): at every scanline it keeps what the 2D engines will read (VRAM as it was when the visible lines began,
// the palette and OAM versions that came and went on scanlines, the log of register writes with their scanlines) and at every VBlank it turns that into a FrameInput,
// renders it (the CPU reference, the GPU composer, or both and compares) and takes screenshots and snapshots. Nothing here changes guest state except display capture.

#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "common/json.h"
#include "system/machine.h"
#include "video/types.h"

namespace ndogs {

class GpuComposer;

struct VideoSystem {
    // What was asked for.
    bool track = false;            // keep the per-line state and build frames (implied by every other option)
    bool reference = false;        // render with the CPU reference
    bool gpu = false;              // render with the GPU composer
    bool check = false;            // render with both and compare them bit for bit
    bool verify_mirror = false;    // check that the GPU's VRAM mirror equals the guest's every frame
    std::set<u64> screenshot_frames;
    std::filesystem::path screenshot_dir;
    std::filesystem::path frame_hashes_file;   // --frame-hashes: a hash of both screens at every VBlank, written when the run ends
    bool hash_all = false;
    std::string frame_hashes_text;
    std::filesystem::path capture_summary_file;   // --capture: one line per VBlank, written when the run ends
    std::string capture_summary_text;
    u64 last_gx_commands = 0;

    // The state of the frame in progress.
    std::vector<u8> shadow;        // VRAM as the visible lines began (the renderers read this, not the live memory)
    std::vector<u32> dirty_pages;  // 4 KiB pages of the VRAM array that changed since the previous frame began (what the GPU mirror needs uploaded)
    u8 base_regs[2][video::kRegBytes] = {};   // both engines' registers at the previous VBlank
    u8 base_vramcnt[9] = {};                  // VRAMCNT_A-I and POWCNT1 at the previous VBlank
    u16 base_powcnt1 = 0x820F;
    video::WindowLatch latch, latch_before;   // the window Y latches after the frame, and at the previous VBlank
    std::vector<video::RegWrite> log;
    std::unique_ptr<video::FrameInput> input;
    u32 palette_now = 0, oam_now = 0;         // the current palette and OAM version while the lines go by
    bool frame_open = false;
    bool log_overflowed = false;
    // Display capture results the GPU still owns (the lazy mode: system/video_system.cpp, knowledge/README.md "Display capture"). Bit i of owned_bits: the 4 KiB page i of the VRAM
    // array was written by a capture, its newest bytes are in the GPU's mirror only, and the page is inaccessible to the CPUs until the first access syncs it.
    bool lazy_capture = false;
    std::vector<u64> owned_bits = std::vector<u64>(3, 0);
    u32 owned_pages = 0;
    std::vector<u8> sync_buffer;
    bool owned(u32 page) const { return (owned_bits[page >> 6] >> (page & 63)) & 1; }
    // The window in which a capture writes its destination (scanline 0 to VBlank of the capturing frame): the hardware writes line by line, so a guest access to the destination in
    // that window could see (or overwrite) a half-captured bitmap, which this machine applies whole at VBlank. The destination pages are protected for the window so that such an access is found.
    bool capture_window = false;
    std::vector<u64> window_bits = std::vector<u64>(3, 0);
    u32 window_pages = 0;
    std::set<u64> hash_frames;
    std::vector<std::pair<u64, std::string>> vram_hashes;
    std::string pending_stop;                 // set at a VBlank when the run must stop after the frame's snapshots (a problem or a mismatch)
    bool pending_stop_is_mismatch = false;

    // The last frame's result.
    video::FrameOutput reference_output, gpu_output, after_output;   // after_output: the reference with the VRAM as the frame's visible lines left it (a mid-frame write's other extreme)
    std::unique_ptr<GpuComposer> composer;

    struct Stats {
        u64 frames = 0, rendered = 0, frames_with_problems = 0;
        u64 palette_versions = 0, oam_versions = 0, frames_with_palette_changes = 0, frames_with_oam_changes = 0, max_versions = 0;
        u64 dirty_pages = 0, mid_frame_vram_pages = 0, frames_with_mid_frame_vram = 0, frames_with_relevant_mid_frame_vram = 0, frames_with_possibly_relevant_mid_frame_vram = 0;
        u64 gpu_frames_timed = 0;
        u64 captures = 0, captures_lazy = 0, capture_syncs = 0, capture_faults = 0, capture_pages_synced = 0, capture_pages_owned_peak = 0;
        double capture_sync_seconds = 0, capture_sync_max_seconds = 0;
        u64 capture_window_accesses = 0, capture_window_frame = 0;
        std::string capture_window_first;
        u64 frames_with_shadow_polygons = 0, frames_with_shadow_stencil_carry = 0, shadow_lines_with_carried_mask = 0, shadow_lines_reading_stale_row = 0;
        std::string shadow_first;              // the first frame and line where melonDS's carried stencil state could differ from the per-scanline clear
        u64 frames_with_vram_remaps = 0, log_writes = 0, frames_with_visible_register_writes = 0, mismatches = 0, sprite_limit_frames = 0;
        double track_seconds = 0, reference_seconds = 0, gpu_cpu_seconds = 0, gpu_seconds = 0, compare_seconds = 0;
        std::vector<std::string> problems;     // the first problems met, with their frame
        u64 mid_frame_writes_proved_harmless = 0;   // frames where a write to a page the composition read changed nothing: the frame is the same with the VRAM before and after it
        std::vector<std::string> harmless_frames;   // the first few, with the page
        std::vector<std::string> survey_notes; // --survey: the mid-frame VRAM writes the run went past
        std::string first_mismatch, first_mismatch_json;
    } stats;

    VideoSystem();
    ~VideoSystem();
};

// The machine's hooks.
void video_scanline(Machine& m, u32 line);           // the start of a scanline
void video_vblank(Machine& m);                   // the start of VBlank: the frame is complete (composes it)
void video_finish(Machine& m);                   // collect the last asynchronous GPU results before ending a run
void video_end_vblank(Machine& m);               // after the snapshots: the log and the base registers move on; a frame that cannot be rendered stops the run
void video_log_write(Machine& m, int cpu, u32 offset, u8 width, u32 value);
void video_configure(Machine& m);
// Display capture results the GPU still owns: the first access to such a page faults and lands here (system/run.cpp's fault handler, or the one video_install_capture_fault_handler
// installs). Returns true when there was something to sync: the access can be repeated. video_sync_captures brings every owned page into the guest's VRAM (waiting, with a time limit,
// for the GPU) and lifts the protection; the snapshot, hash and screenshot paths call it before they read VRAM.
bool video_capture_fault(Machine& m, u64 host, int cpu, u32 guest_address, bool write);
void video_sync_captures(Machine& m);
void video_install_capture_fault_handler(Machine& m);
void video_report(Machine& m, JsonWriter& json);
// Builds engine and screen images of a FrameInput by the engine assignment: screen 0 is the upper screen.
const std::vector<u32>& video_screen_image(const video::FrameInput& in, const video::FrameOutput& out, int screen);

}  // namespace ndogs
