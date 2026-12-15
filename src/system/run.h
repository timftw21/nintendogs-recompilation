#pragma once
// nintendogs-tool run: headless, muted, deterministic runs of the translated game on the machine (DESIGN.txt section 8).

#include "common/json.h"
#include <string>

#include "install/install.h"

namespace ndogs {

struct RunOptions {
    u64 frames = 0;                 // stop after this many VBlanks (0: until the run stops itself)
    bool survey = false;            // record unimplemented registers and SWIs and go on (a diagnostic run: never a result)
    u32 watchdog_ms = 30000;        // host milliseconds without progress before the hang report
    u64 memory_limit_mb = 1024;
    bool state_hashes = false;      // write data/local/reports/state_hashes.tsv: a hash per VBlank of every memory and of the device state
    bool profile = false;           // time the scheduler, the events and the I/O handlers, and sample the host's instruction pointer
    bool render = false, reference = false, check_video = false, vk_validation = false, eager_capture = false, no_render = false;   // a run renders on the GPU unless --reference (the CPU reference) or --no-render (no renderer: display capture then stops the run)   // 2D video: the GPU composer, the CPU reference, both compared; the Vulkan validation layer
    std::string script;             // --script: an input script (tests/README-input-script.txt), applied at fixed virtual times
    std::string vram_hashes;        // comma list of frames: sync every display capture result and hash VRAM at those VBlanks and at the end
    std::string screenshot_dir;     // --screenshot-dir: where --screenshots writes (default data/local/screenshots)
    std::string ram_dump;           // --ram-dump FRAME:FILE[,..]: main RAM (4 MiB) at the end of those frames, for comparing against tools/melonds-frames --ram-dump
    std::string capture;            // --capture FRAMES: full frame captures (the snapshot format) in data/local/captures, and a per-VBlank summary there
    std::string frame_hashes;       // --frame-hashes: a TSV of a hash of both screens at every VBlank (the file to write)
    std::string screenshots;        // frames: a comma list of N, A-B and A-B/STEP, or `refs` for the windows knowledge/references.json asks for: a PNG of each screen at those frames in data/local/screenshots
    std::string snapshot;           // frames, first-display, first-swap: raw video snapshots in data/local/snapshots
    std::string rtc = "2000-01-01T00:00:00";  // the RTC's time at power on (ISO 8601, no zone): fixed, so that headless runs repeat
};

// Boots and runs the machine; returns the process exit code (0: the frames ran; 1: the run stopped, named in the report; 3: an internal error).
int command_run(const InstallPaths& paths, const RunOptions& options, JsonWriter& result);

// boot --plan: the static boot path on both CPUs and what it reaches (system/boot_plan.cpp).
int command_boot_plan(const InstallPaths& paths, JsonWriter& result);

// The ranked static frontier: the census registers nothing implements, grouped by device (system/boot_plan.cpp and run share it).
void write_static_frontier(JsonWriter& json, const InstallPaths& paths);

}  // namespace ndogs
