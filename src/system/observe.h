#pragma once
// What a run observes about the machine for the reports (DESIGN.txt section 8, step 3 phase 3): the first frames' video state, per-VBlank state hashes,
// watched guest variables, timer reload history, and the raw video snapshots the renderer of step 4 starts from. Everything here only reads the machine;
// the logging that snapshots need is on only when a snapshot was asked for.

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "common/json.h"
#include "system/machine.h"

namespace ndogs {

// One write to a 2D engine register: `offset` is 0x000-0x06F for engine A and 0x1000-0x106F for engine B, `line` the scanline it happened on.
struct DisplayWrite {
    u16 line = 0, offset = 0;
    u8 width = 0, source = 0;  // source: 0 the ARM9, 1 the ARM7, 2 a DMA channel
    u16 reserved = 0;
    u32 value = 0;
};
static_assert(sizeof(DisplayWrite) == 12);

struct DmaRecord {
    u16 line = 0;
    u8 cpu = 0, channel = 0;
    u32 control = 0, source = 0, destination = 0, units = 0;
};
static_assert(sizeof(DmaRecord) == 20);

struct GxRecord {
    u32 command = 0, parameter = 0;
};

struct Observer {
    // What was asked for.
    bool state_hashes = false;
    bool snapshots = false;
    std::vector<u64> snapshot_frames;
    bool snapshot_first_display = false, snapshot_first_swap = false;
    std::filesystem::path report_dir, snapshot_dir;
    // Play's F9 (MachineOptions::frame_capture_request): the recording the snapshot needs starts at the next VBlank and the capture is written a few frames later, when the
    // geometry stream of a whole frame has been seen.
    bool debug_tracking = false, snapshots_asked = false;
    u64 debug_capture_at = 0;

    // Watched guest variables (knowledge/hints/watch.tsv), sampled at every VBlank and kept as runs of equal values.
    struct Watch {
        struct Run {
            u32 value = 0;
            u64 first = 0, last = 0;
        };
        std::string name, evidence;
        int cpu = 0;
        u32 address = 0, width = 2;
        bool indirect = false;  // the word at `address` is a pointer; the value is read through it
        std::vector<Run> runs;
    };
    std::vector<Watch> watches;

    // The first frames. Frames count VBlanks: frame f is the one that begins at the f-th VBlank.
    s64 first_swap_executed_frame = -1, first_swap_effect_frame = -1;  // the frame count when the command executed, and the VBlank it takes effect at
    u64 first_swap_cycle = 0;
    bool swap_pending = false;
    s64 first_display_frame[2] = {-1, -1};  // upper, lower
    std::string state_first_display, state_first_swap;
    u64 last_load_frame = 0;  // the last frame in which the card started a block

    // Timer reload and control values written (distinct, in order of first write).
    struct TimerSeen {
        u16 reload = 0, control = 0;
        u64 first_frame = 0, count = 0;
        bool is_reload = true;
    };
    std::vector<TimerSeen> timer_seen[2][4];

    // Per-VBlank state hashes.
    struct HashRow {
        u64 frame = 0, now = 0;
        u64 main_ram = 0, shared_wram = 0, arm7_wram = 0, vram = 0, palette = 0, oam = 0, io = 0, all = 0;
    };
    std::vector<HashRow> hashes;

    // The logs the snapshots carry, cleared at every VBlank.
    std::vector<DmaRecord> dma_log;
    std::vector<GxRecord> gx_since_swap, gx_previous_frame;
    bool gx_overflow = false, dma_overflow = false;

    struct SnapshotWritten {
        u64 frame = 0;
        std::string tag, directory;
        u64 bytes = 0;
    };
    std::vector<SnapshotWritten> written;

    // Counters every 100 frames, so that per-frame figures of any stretch (the steady state after loading) are differences of two marks.
    struct Mark {
        u64 frame = 0, scheduler_rounds = 0, slices = 0, events = 0, events_by_kind[9] = {};
        double host_seconds = 0;
    };
    std::vector<Mark> marks;

    // Host time of each VBlank, for the per-frame cost.
    std::vector<double> frame_seconds;  // since the start of the run, at each VBlank
};

// Called at every VBlank (frames has just advanced) and from the devices.
void observe_vblank(Machine& m);
void observe_display_write(Machine& m, int cpu, u32 offset, u8 width, u32 value);
void observe_dma(Machine& m, int cpu, int channel, const Machine::DmaChannel& d, u32 units);
void observe_gx(Machine& m, u32 command, u32 parameter);
void observe_timer(Machine& m, int cpu, int timer, u16 reload, u16 control, bool is_reload);
void observe_card_block(Machine& m);
void snapshot_write(Machine& m, const std::string& tag);

// The video state as JSON (which engine drives which screen, layers, VRAM mapping, brightness): the first-frame report and the snapshots' manifests use it.
std::string describe_video_state(const Machine& m);

// Writes the state hash file (if asked for) and the observations into the run report.
void observe_finish(Machine& m);
void observe_report(Machine& m, JsonWriter& json);

// The hash of the I/O and device state (the hash series' `io` column).
u64 io_state_hash(Machine& m);
u64 wifi_state_hash(Machine& m);

}  // namespace ndogs
