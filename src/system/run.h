#pragma once
// nintendogs-tool run: headless, muted, deterministic runs of the translated game on the machine (DESIGN.txt section 8).

#include "common/json.h"
#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "install/install.h"
#include "system/firmware.h"

namespace ndogs {

class LiveInput;
class Machine;
class Pacer;
class PresentRing;
class SaveWriter;

// What play (nintendogs) adds to a run: the window's input, the pacing, the save writer and the present ring, and the host's callbacks. All optional; a headless run has none.
struct PlayHooks {
    LiveInput* live = nullptr;
    Pacer* pacer = nullptr;
    SaveWriter* save_writer = nullptr;
    PresentRing* ring = nullptr;
    std::vector<u8> save_image;        // the backup image the card starts with (256 KiB: save_load checks and makes the erased chip for a missing file)
    bool rtc_host_clock = true;        // the RTC is the host's local time plus the owner profile's offset; false: the fixed --rtc time on the virtual clock (a scripted run)
    OwnerProfile owner_profile;        // the firmware's user settings (play only: scripted and injected runs keep the defaults)
    // The debug captures (DESIGN.txt section 11): F9 sets frame_capture_request to 1; the emulation thread writes the capture to debug_dir and answers with
    // 80000000h and the frame it wrote (0: it could not be written), F10 perf_capture_request (5 s of samples).
    std::atomic<u32>* frame_capture_request = nullptr;
    std::atomic<s32>* debug_pixel = nullptr;
    std::atomic<u32>* perf_capture_request = nullptr;
    std::filesystem::path debug_dir;
    std::function<void(const std::string& what, const std::string& path)> debug_written;   // from the thread that wrote a capture
    // On the emulation thread, after boot and before the first instruction.
    std::function<void(Machine&)> booted;
    // On the emulation thread when the machine has stopped running and before it is destroyed: the host must not touch it after this.
    std::function<void()> finished;
    // From the thread that stopped the run, with the stop report (JSON), before the process ends.
    std::function<void(const std::string& report)> stopped;
};

// Play's F10: samples the emulation thread's instruction pointer for `seconds` (5000 a second) and maps the samples to guest functions; JSON. Stops early when `abort` is set.
std::string sample_emulation_thread(double seconds, size_t top, const std::atomic<bool>& abort);

struct RunOptions {
    u64 frames = 0;                 // stop after this many VBlanks (0: until the run stops itself)
    bool survey = false;            // record unimplemented registers and SWIs and go on (a diagnostic run: never a result)
    u32 watchdog_ms = 30000;        // host milliseconds without progress before the hang report
    u64 memory_limit_mb = 1024;
    bool state_hashes = false;      // write data/local/reports/state_hashes.tsv: a hash per VBlank of every memory and of the device state
    bool profile = false;           // time the scheduler, the events and the I/O handlers, and sample the host's instruction pointer
    bool render = false, reference = false, check_video = false, vk_validation = false, eager_capture = false, no_render = false;   // a run renders on the GPU unless --reference (the CPU reference) or --no-render (no renderer: display capture then stops the run)   // 2D video: the GPU composer, the CPU reference, both compared; the Vulkan validation layer
    std::string script;             // --script: an input script (tests/README-input-script.txt), applied at fixed virtual times
    u32 render_scale = 1;           // --scale: the internal resolution enhancement's scale for the GPU's 3D passes (a benchmark: the screens read back stay native)
    std::string vram_hashes;        // comma list of frames: sync every display capture result and hash VRAM at those VBlanks and at the end
    std::string screenshot_dir;     // --screenshot-dir: where --screenshots writes (default data/local/screenshots)
    std::string ram_dump;           // --ram-dump FRAME:FILE[,..]: main RAM (4 MiB) at the end of those frames, for comparing against tools/melonds-frames --ram-dump
    std::string capture;            // --capture FRAMES: full frame captures (the snapshot format) in data/local/captures, and a per-VBlank summary there
    std::string frame_hashes;       // --frame-hashes: a TSV of a hash of both screens at every VBlank (the file to write)
    std::string screenshots;        // frames: a comma list of N, A-B and A-B/STEP, or `refs` for the windows knowledge/references.json asks for: a PNG of each screen at those frames in data/local/screenshots
    std::string snapshot;           // frames, first-display, first-swap: raw video snapshots in data/local/snapshots
    std::string rtc = "2000-01-01T00:00:00";  // the RTC's time at power on (ISO 8601, no zone): fixed, so that headless runs repeat
    std::string touch_trace;        // --touch-trace file: a TSV of every touch controller conversion and EXTKEYIN read (time, kind, channel, value, ARM7 pc) in --touch-trace-frames A-B
    std::string touch_trace_frames; // A-B: the VBlanks to record (default 1-1000000, at most 2M rows)
    std::string sound_log;          // --sound-log file: every sound register write, every word the mixer read and the capture units wrote, and every step's output (system/sound_log.h)
    std::string mic_wav;            // --mic-wav file: what the game read from the microphone, as a WAV on a continuous 8 kHz timeline (silence where it was not sampling)
    std::string audio_wav;          // --audio-wav file: the mixer's output as a WAV (16-bit stereo, 32,728 Hz), and an analysis of it in the report
    std::string save;               // --save: a backup image (raw 256 KiB .sav) the run starts from; it is copied, never modified
    PlayHooks* play = nullptr;      // nintendogs: the window build (this thread is the emulation thread)
};

// Boots and runs the machine; returns the process exit code (0: the frames ran; 1: the run stopped, named in the report; 3: an internal error).
int command_run(const InstallPaths& paths, const RunOptions& options, JsonWriter& result);

// `--ram-dump`: FRAME:FILE pairs separated by commas. Frame N's dump is made at scanline 0 after VBlank N, where the frame ends (as tools/melonds-frames does), and a run of `frames` frames
// stops at its last VBlank, before that: a frame it would never write is refused.
std::vector<std::pair<u64, std::filesystem::path>> parse_ram_dumps(const std::string& spec, u64 frames);

// A host wait on the emulation thread that virtual time stands still for (a GPU fence) calls this now and then: the hang watchdog then sees a wait and not a hang.
void run_beat();

// boot --plan: the static boot path on both CPUs and what it reaches (system/boot_plan.cpp).
int command_boot_plan(const InstallPaths& paths, JsonWriter& result);

// The ranked static frontier: the census registers nothing implements, grouped by device (system/boot_plan.cpp and run share it).
void write_static_frontier(JsonWriter& json, const InstallPaths& paths);

}  // namespace ndogs
