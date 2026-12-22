#pragma once
// The machine (DESIGN.txt sections 2 and 3): both CPUs' contexts, the physical memories and their views, the virtual clock with its
// events, the interrupt controllers, the I/O register table, the guest threads on their host fibers and the scheduler that runs it all
// on one host thread in a fixed order.
//
// Control flow. The scheduler runs on the root fiber. Each CPU runs on a fiber of its own (and each guest thread on a fiber of its own,
// see system/threads.cpp); a CPU runs until it yields: it halts (Halt, CP15 wait for interrupt), waits for a time, polls (a back-edge
// of a generated polling loop, poll_wait), or does an IPC operation the other CPU should see. The scheduler then runs the other CPU.
// Virtual time advances only when no CPU can run: the clock jumps to the next event. So a run is a function of its inputs.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "cpu/context.h"
#include "cpu/runtime.h"
#include "install/rom.h"
#include "system/fiber.h"
#include "system/firmware.h"
#include "system/hostmem.h"
#include "ui/pen_track.h"

namespace ndogs {

// ---- the clock (DESIGN.txt section 3) ---------------------------------------------------------------------------------------------
inline constexpr u64 kMasterClockHz = 33'513'982;
inline constexpr u32 kCyclesPerLine = 2130, kLinesPerFrame = 263, kVisibleLines = 192;
inline constexpr u64 kCyclesPerFrame = static_cast<u64>(kCyclesPerLine) * kLinesPerFrame;  // 560,190: 59.8261 Hz
// GBATEK, DS LCD timings. DISPSTAT changes after the last visible dot, at different times on the two CPUs.
inline constexpr u32 kHBlankStartCycle[2] = {1606, 1613};

// ---- interrupt request bits (IE, IF), the same on both CPUs where they exist --------------------------------------------------------
namespace irq {
inline constexpr u32 VBlank = 1u << 0, HBlank = 1u << 1, VCount = 1u << 2;
inline constexpr u32 Timer0 = 1u << 3;  // .. Timer3 = 1 << 6
inline constexpr u32 Dma0 = 1u << 8;    // .. Dma3 = 1 << 11
inline constexpr u32 Keypad = 1u << 12, GbaSlot = 1u << 13;
inline constexpr u32 IpcSync = 1u << 16, IpcSendEmpty = 1u << 17, IpcRecvNotEmpty = 1u << 18, CardTransfer = 1u << 19, CardIreq = 1u << 20;
inline constexpr u32 GeometryFifo = 1u << 21;  // ARM9
inline constexpr u32 Lid = 1u << 22, Spi = 1u << 23, Wifi = 1u << 24;  // ARM7: lid (22), SPI (23), wireless (24)
}  // namespace irq

// ---- events -------------------------------------------------------------------------------------------------------------------------
enum class EventKind : u32 {
    Line,     // the start of a scanline (arg: the line)
    HBlank,   // the start of horizontal blank on any line (arg: CPU index)
    Wake,     // a CPU's timed wait ends (arg: the CPU index)
    Timer,    // a timer overflows (arg: cpu * 4 + timer; stale when its sequence is no longer the timer's)
    Spi,      // an SPI byte transfer ends (arg: unused)
    Sound,    // the next mixer step (32,728.5 Hz)
    Card,     // a card transfer step ends (arg: a CardEvent)
    Wifi,     // the wireless hardware (arg: a WifiEvent, system/wifi.cpp)
    Geometry, // the geometry engine starts its next command or finishes the last
};

struct Event {
    u64 time = 0, seq = 0;
    EventKind kind = EventKind::Line;
    u32 arg = 0;
};

// ---- the guest threads on host fibers (system/threads.cpp) ------------------------------------------------------------------------
struct ParkedThread {
    u32 key = 0;           // the guest thread: the address of its SDK context (the start of the thread structure)
    Fiber* fiber = nullptr;
    enum class Kind : u8 { in_context_load, in_irq_return } kind = Kind::in_context_load;
    u32 interrupted_pc = 0;  // in_irq_return: where the interrupted code resumes
};

enum class Wait : u8 { none, halt, poll, timer };

struct CpuRun {
    Context* ctx = nullptr;
    Fiber* fiber = nullptr;          // the fiber of the guest thread running on this CPU
    Wait wait = Wait::none;
    u64 wake_time = 0;               // Wait::timer
    u64 stuck_token = 0;             // Wait::poll: the change counter when the loop last found nothing to do
    u32 poll_kind = 0, poll_address = 0, poll_pc = 0;
    u32 wait_pc = 0;                 // the guest address of the wait or poll the CPU is in (a halt, a SWI wait, a polling loop)
    bool slice_polled = false;       // this slice began from a poll wait
    bool slice_pure = false;         // ... and has done nothing but poll again
    bool started = false;
    // Guest threads.
    u32 running_key = 0;             // the thread whose fiber runs, as far as the SDK has told us
    u32 saved_key = 0;               // the context SaveContext last saved (consumed by the next LoadContext)
    bool have_saved = false;
    std::vector<ParkedThread> parked;   // reserved up front: a run never grows it
    std::vector<Fiber*> graveyard;   // fibers of threads that ended, destroyed from another fiber
    // Statistics.
    u64 slices = 0, polls = 0, halts = 0, irqs_taken = 0, thread_switches = 0, fibers_created = 0;
};

// ---- the IPC between the CPUs (system/ipc.cpp, GBATEK "DS Inter Process Communication"): IPCSYNC and the two 16-word FIFOs
struct IpcFifo {
    u32 data[16] = {};
    int head = 0, count = 0;
    u32 last = 0;  // the word read last: what a read from an empty FIFO returns
};
struct Ipc {
    IpcFifo fifo[2];             // fifo[i] is the queue CPU i sends into and the other CPU receives from
    u16 sync_out[2] = {};        // IPCSYNC bits 8-11 of each CPU
    bool sync_irq_enable[2] = {};   // IPCSYNC bit 14
    bool send_empty_irq[2] = {}, recv_not_empty_irq[2] = {}, error[2] = {}, fifo_enable[2] = {};  // IPCFIFOCNT bits 2, 10, 14, 15
    u64 sends[2] = {}, receives[2] = {};
};

// ---- the I/O register table (system/io.cpp) ---------------------------------------------------------------------------------------
class Machine;
struct Arm7State;
struct SoundState;
class Mic;
struct MicClip;
struct CardState;
struct GeometryState;
struct Observer;
namespace input_script { struct Script; }
class LiveInput;
class Pacer;
class SaveWriter;
struct VideoSystem;
using IoReadFn = u32 (*)(Machine&, int cpu, u32 address);
using IoWriteFn = void (*)(Machine&, int cpu, u32 address, u32 value);

struct IoReg {
    u32 address = 0;
    u8 width = 0;           // native width in bytes: 1, 2 or 4
    u8 cpus = 0;            // bit 0: ARM9, bit 1: ARM7
    const char* name = "";
    const char* device = "";
    IoReadFn read = nullptr;
    IoWriteFn write = nullptr;
    void (*write_partial)(Machine&, u32 address, int width, u32 value) = nullptr;   // for registers with private write latches
    bool subword = false;   // narrower accesses are fine: reads are extracted, writes read-modify-write (a register of plain bits)
    bool w1c = false;       // a write of 1 clears the bit: a narrower write merges with zero, not with the register's value
    bool ignored = false;   // recorded in knowledge/platform-bindings.tsv: stored and read back, with no further effect
    u64 reads[2] = {}, writes[2] = {};
};

struct FrontierEntry {
    int cpu = 0;
    u32 address = 0, width = 0, pc = 0, thread = 0;
    bool write = false;
    u32 value = 0;
    u64 hits = 0;
    std::string what;       // the register or SWI name
    std::string device;
};

struct MachineOptions {
    bool survey = false;            // record unimplemented registers and SWIs and go on, instead of stopping (a diagnostic run, never a result)
    u64 max_frames = 0;
    u64 rtc_start_seconds = 0;      // the RTC's time at power on, in seconds since 2000-01-01 00:00:00 (run --rtc)
    bool rtc_host_clock = false;    // play: the RTC is the host's local time plus the owner profile's `rtc_offset_seconds`, not the virtual clock from rtc_start_seconds
    OwnerProfile owner_profile;     // the synthesised firmware's user settings (play: the player's profile; a headless run keeps the defaults, so that runs repeat)
    // play: F9 asks for a frame capture (a snapshot, knowledge/snapshot_format.txt) of a frame shortly after, written to debug_dir with the pixel under the mouse (debug_pixel: -1 none, else screen << 16 | y << 8 | x)
    std::atomic<u32>* frame_capture_request = nullptr;
    std::atomic<s32>* debug_pixel = nullptr;
    std::filesystem::path debug_dir;
    u64 max_cycles = 0;             // virtual time at which the run ends by itself (0: none), for runs with no frame target
    u64 host_memory_limit = 1ull << 30;
    // What the run records besides its report (system/observe.h).
    bool state_hashes = false;                 // a hash of every memory and of the device state at each VBlank
    std::string snapshot_spec;                 // comma list of frame numbers, `first-display` and `first-swap`: raw video snapshots
    std::filesystem::path report_dir, snapshot_dir, watch_file;
    // Video (system/video_system.h): which renderers run at each VBlank.
    bool video_gpu = false, video_reference = false, video_check = false, vk_validation = false;
    std::string script_file;   // run --script
    std::filesystem::path frame_hashes_file;   // run --frame-hashes
    std::filesystem::path capture_summary_file;   // run --capture: a line for every VBlank
    std::vector<std::pair<u64, std::filesystem::path>> ram_dumps;   // run --ram-dump: main RAM written at the start of the scanline after this many VBlanks (the end of that frame)
    std::vector<u64> vram_hash_frames;   // --vram-hashes: at these VBlanks every captured page is synced and VRAM hashed (the lazy/eager equivalence check)
    bool eager_capture = false;   // --eager-capture: after a display capture, read its result back from the GPU at once instead of when the guest first touches it
    u32 render_scale = 1;         // --scale: the internal resolution of the 3D passes when there is no present ring (play sets it through the ring)
    std::vector<u64> screenshot_frames;
    std::filesystem::path screenshot_dir;
    bool profile = false;                      // time the scheduler, the events and the I/O handlers (costs about 30 ns a measurement)
    std::vector<u8> save_image;  // private copy of the initial flash contents
    std::filesystem::path touch_trace_file;      // run --touch-trace: every touch controller conversion and every EXTKEYIN read between these VBlanks, written here at the end
    u64 touch_trace_first = 0, touch_trace_last = 0;
    class PresentRing* present_ring = nullptr;   // play: every composed frame's screens go to this ring for the presenter (graphics/present_ring.h)
};

class Machine {
public:
    explicit Machine(const MachineOptions& options);
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    MachineOptions options;

    // ---- memory
    HostMemory mem;
    // Rebuilds each CPU's views from WRAMCNT, VRAMCNT and (ARM9) CP15. Returns an empty string, or what the hardware setting asks for that this
    // machine does not model (two banks mapped to the same addresses): the caller stops with it.
    std::string remap_all();
    std::string remap_arm9();
    std::string remap_arm7();
    // The control registers that decide the views.
    u32 wramcnt = 3;        // after reset the ARM7 owns all 32 KiB (GBATEK, WRAMCNT)
    u8 vramcnt[9] = {};     // A..I
    std::string vram_conflict;  // the last VRAMCNT state that mapped two banks over the same addresses (those addresses stay unmapped); empty when none
    // ARM9 TCM as CP15 set it (decoded from Context::cp15 by remap_arm9).
    bool itcm_enabled = false, dtcm_enabled = false;

    // ---- the CPUs
    Context* ctx[2] = {};   // 0: ARM9, 1: ARM7
    CpuRun cpu[2];
    static int index_of(const Context& c) { return c.cpu == 7 ? 1 : 0; }
    int current_cpu = -1;    // the CPU whose fiber is running (the root fiber when the scheduler is)
    Fiber* root = nullptr;

    // ---- time and events
    u64 now = 0;            // master clock cycles since power on
    u64 token = 0;          // advances whenever anything a polling CPU could be waiting for may have changed
    u64 frames = 0;         // VBlanks counted
    // Published to the watchdog by the scheduler: each move of virtual time to a later moment. Scheduler rounds would not do: two CPUs whose polling loops keep changing something for each
    // other take rounds for ever at one moment. Host waits on the emulation thread that virtual time stands still for (the pacer's, the GPU's) have beats of their own (run.cpp progress_of).
    std::atomic<u64> heartbeat{0};
    // The run's memory limit (DESIGN.txt section 8): private bytes without the device-local video memory, which Windows counts as private.
    static constexpr bool over_memory_limit(u64 private_bytes, u64 video_memory, u64 limit) { return private_bytes > limit && private_bytes - limit > video_memory; }
    u64 schedule(u64 time, EventKind kind, u32 arg);  // returns the event's sequence number
    // The cycle the current frame's line 0 began at. Frames follow each other every kCyclesPerFrame cycles, except where the guest writes VCOUNT (vcount_write).
    u64 frame_origin = 0;
    s32 next_vcount = -1;   // the line a write of VCOUNT makes the next one (-1: the next in order)
    void vcount_write(int cpu, u32 value);
    u32 video_line() const { return static_cast<u32>(((now - frame_origin) % kCyclesPerFrame) / kCyclesPerLine); }
    u32 video_cycle_in_line() const { return static_cast<u32>(now % kCyclesPerLine); }
    // Runs the machine until `stop_requested`, a stop, or a hang (both CPUs waiting with no event). Returns why it returned.
    enum class Exit { FramesDone, Requested };
    Exit run();
    std::atomic<bool> stop_requested{false};
    void request_stop() { stop_requested.store(true, std::memory_order_release); }
    // The game turned the console off (the power management chip): the run ends here, and the window closes as if the player had closed it.
    void power_off() {
        powered_off = true;
        request_stop();
    }
    bool powered_off = false;

    // ---- CPU control used by the runtime helpers
    void cpu_yield(int index, Wait wait);   // leaves the running CPU's fiber for the scheduler
    void cpu_ready_to_yield(int index);     // an IPC operation: let the other CPU run now
    void cpu_wait_cycles(int index, u64 cycles);
    void cpu_halt(int index);               // halts until the wake condition holds (returns at once when it already does)
    bool cpu_runnable(int index) const;
    void note_change() { ++token; }

    // ---- interrupts
    u32 ime[2] = {}, ie[2] = {}, ifl[2] = {};
    void raise(int cpu, u32 bits);
    void irq_recompute(int cpu);
    // The ARM7 leaves Halt when IE & IF is nonzero, whatever IME and the CPSR say. The ARM9's CP15 wait needs the interrupt to reach the core:
    // IME set as well (GBATEK, BIOS Halt Functions: it "hangs if IME=0").
    bool wake_condition(int cpu) const { return cpu == 0 ? ((ime[0] & 1) && (ie[0] & ifl[0])) : (ie[1] & ifl[1]) != 0; }

    // ---- display timing (DISPSTAT, VCOUNT)
    u16 dispstat_enable[2] = {};   // bits 3, 4, 5 (VBlank, HBlank, VCount IRQ enable) per CPU
    u16 vcount_target[2] = {};     // bits 8-15 and 7 of DISPSTAT
    u16 dispstat_read(int cpu) const;

    // ---- timers (system/timers.cpp): four per CPU, on the master clock
    struct TimerState {
        u16 reload = 0, control = 0;
        u32 base = 0;      // the counter at cycle `start` (it counts up from there while running without cascade)
        u64 start = 0, seq = 0;
        bool running = false;
    } timer[2][4];

    // ---- DMA (system/dma.cpp): four channels per CPU
    struct DmaChannel {
        u32 source = 0, destination = 0, count = 0, control = 0;  // as written (count is the 21-bit word count on the ARM9)
        u32 current_source = 0, current_destination = 0, current_count = 0;
        bool waiting = false;  // enabled and waiting for its start event
    } dma[2][4];

    // ---- the ARM7's devices (system/arm7.cpp, sound.cpp) and the card bus (card.cpp)
    std::unique_ptr<Arm7State> a7;
    std::unique_ptr<SoundState> snd;
    std::unique_ptr<Mic> mic;   // the microphone: the AUX channel's signal (system/mic.h)
    std::unique_ptr<CardState> card;
    std::unique_ptr<GeometryState> gx;
    std::shared_ptr<void> wifi_state;  // system/wifi.cpp
    const std::vector<u8>* firmware = nullptr;   // the synthesised firmware flash the SPI device serves
    u16 powcnt1 = 0x820F, powcnt2 = 0x0001, wifiwaitcnt = 0x0030;
    u16 keyinput = 0x03FF, extkeyin = 0x007F;    // no key pressed, the lid open
    u16 keycnt[2] = {};
    std::vector<std::shared_ptr<const MicClip>> script_clips;
    std::unique_ptr<input_script::Script> script;   // run --script: the scripted input (system/input_script.cpp)
    // Play (nintendogs): the window's input and pacing and the save writer, all optional. `pen_track` holds the stylus events on the virtual clock.
    LiveInput* live = nullptr;
    Pacer* pacer = nullptr;
    SaveWriter* save_writer = nullptr;
    PenTrack pen_track;
    // The touch trace (MachineOptions::touch_trace_file): what the ARM7's sampling reads, with the guest address of the reading instruction. Reserved at boot; recording allocates nothing.
    struct TouchTraceRow {
        u64 time;
        u32 pc;
        u16 value;
        u8 kind, channel;   // kind 1: a conversion of `channel`; kind 2: an EXTKEYIN read
    };
    std::vector<TouchTraceRow> touch_trace;
    bool touch_tracing = false;
    void trace_touch(u8 kind, u8 channel, u16 value) {
        if (frames + 1 < options.touch_trace_first || frames + 1 > options.touch_trace_last || touch_trace.size() == touch_trace.capacity()) return;
        touch_trace.push_back({now, io_pc[1], value, kind, channel});
    }
    void set_buttons(u16 keys, u8 ext, bool lid_closed);
    size_t script_next = 0, script_applied = 0, script_mic_next = 0;
    u32 dma_fill[4] = {};
    // The display engines' registers (system/video.cpp): engine A at 0x04000000-0x0400006F, engine B at 0x04001000-0x0400106F. Stored for the renderer (step 4).
    u8 display_io[0x1070] = {};

    // ---- the IPC
    Ipc ipc;

    // ---- what the devices did, for the run report (counted off the hot paths: a few adds per device operation)
    struct DeviceStats {
        u64 dma_transfers = 0, dma_units = 0, timer_overflows = 0, math_divisions = 0, math_square_roots = 0;
        u64 spi_bytes = 0, rtc_commands = 0, sound_steps = 0, sound_channel_starts = 0, sound_steps_master_off = 0, sound_capture_starts = 0;
        u64 card_blocks = 0, card_bytes = 0, backup_bytes = 0, backup_programs = 0, backup_erases = 0;
        u64 geometry_commands = 0, geometry_swaps = 0, geometry_fifo_high = 0, wifi_bb = 0, wifi_rf = 0, wifi_frames = 0;
        u64 swaps_w_buffering = 0, swap_depth_mode_changes = 0, swap_depth_mode_first_change_swap = 0, swap_depth_mode_first_change_frame = 0;   // SWAP_BUFFERS bit 1 (W-buffering) across the game's swaps
    } stats;

    // The guest address of the I/O instruction the machine is handling for each CPU (0 outside one): a stop a device handler raises names it.
    u32 io_pc[2] = {};

    // ---- observation (system/observe.h) and profiling
    std::unique_ptr<Observer> obs;
    std::unique_ptr<VideoSystem> video;
    void configure_observer();  // from the options: snapshots, state hashes, the watched guest variables
    std::chrono::steady_clock::time_point run_start;
    bool in_dma = false;                       // a DMA transfer is running (its register writes are the DMA's)
    u64 events_by_kind[16] = {};
    u64 remap_calls = 0;      // memory-view rebuilds (every CP15, WRAMCNT and VRAMCNT write that asks for one)
    struct Profile {
        u64 guest_ticks = 0, event_ticks = 0, io_ticks = 0, loop_ticks = 0, io_calls = 0, sound_ticks = 0;
    } prof;

    // ---- the stall check: a hash of the guest's RAM every 16 frames; a run whose frames advance while it never changes is a livelock
    u64 stall_hash = 0, stall_checks = 0, stalled_checks = 0, max_stalled_checks = 0;
    void stall_check();

    // ---- boot state
    u16 postflg[2] = {};
    u16 exmemcnt = 0;
    u8 arm7_slot_timing = 0;  // EXMEMSTAT bits 0-6 are private to the ARM7
    bool arm7_halted_by_haltcnt = false;

    // ---- I/O registers
    std::vector<IoReg> regs;                 // sorted by address
    // find_reg's answers for 0x04000000-0x04001FFF, per CPU and byte: index + 1 into regs, 0 for none (filled by register_devices; the search stays for the rest).
    static constexpr u32 kIoFastBytes = 0x2000;
    std::vector<u16> io_fast[2];
    u32 io_read(Context& c, u32 address, u32 width, u32 pc);
    void io_write(Context& c, u32 address, u32 width, u32 value, u32 pc);
    const IoReg* find_reg(int cpu, u32 address) const;
    void register_devices();                 // system/io.cpp
    void set_vramcnt(int bank, u32 value);
    [[noreturn]] void remap_failed(const std::string& problem);

    // ---- what the SDK keeps (knowledge/hints/system_state.tsv), by key and CPU
    std::map<std::string, u32> state;
    u32 state_of(const char* key, int cpu, bool required = true) const;

    // ---- the frontier: what the run met that nothing implements yet
    std::vector<FrontierEntry> frontier;
    void note_frontier(const FrontierEntry& entry);

    // ---- the program images and the entry state (system/boot.cpp)
    const struct ImageSet* images = nullptr;
    u32 entry_point[2] = {};                 // where each CPU starts (the firmware's hand-off: the header's entry addresses)
    s32 pending_overlay = -1;                // the overlay StartOverlay is starting and whose image check has not run yet (system/threads.cpp)
    u32 pending_overlay_info = 0;
    std::vector<u32> overlay_loads;          // the overlays loaded so far, in order (reserved up front)
    std::vector<u64> overlay_load_frames;    // the frame each was loaded at
    std::vector<u8> overlay_checked;         // 1 once the image check of that load passed (a load without it fails the run)
    // knowledge/hints/thread_switch.tsv: where a thread that called OS_LoadContext continues, where a context OS_SaveContext saved resumes, and the modes
    // such a context may have: what a thread resume is checked against. And where a thread's structure holds its state, with the value of a thread that ended.
    struct ThreadPair {
        u32 load_return = 0, save_resume = 0, modes = 0;  // modes: a bit mask over the CPSR mode numbers; load_return 0: not configured, no check
        u32 state_offset = 0, state_ended = 0;            // state_offset 0: not configured, no thread is taken to have ended
    } thread_pair[2];

    // knowledge/hints/bindings.tsv: every guest function the machine binds, the data its binding relies on (guest addresses are data, never literals in code) and how
    // often it fired. A binding that never fires shows in the report with zero counts.
    struct BindingRow {
        int cpu = 0;       // 0 ARM9, 1 ARM7
        u32 address = 0;
        std::string kind, name;
        std::map<std::string, std::string> data;
        u64 calls = 0;     // times the bound function was called
        u64 matched = 0;   // times its condition held (a binding without a condition: every call)
        // The call sites (addresses of the call instructions) the binding acts for, from the data key `call_site` ("0x02088994:arm,..."); the return address
        // a generated call leaves in LR is the site plus 4 (bit 0 set for a Thumb BL pair).
        std::vector<u32> call_return_addresses() const;
        u32 call_site_of(u32 link) const;  // the site whose return address is `link`, or 0
        u32 number(const char* key, u32 fallback = 0) const;
    };
    std::vector<BindingRow> bindings;
    BindingRow* binding(const char* name, int cpu);
    // The window of the ARM9 BIOS ROM the game is served: the Nintendo logo of the cartridge header (the binding `bios_logo_window` names the window and the header offset).
    u32 bios_window_base = 0;
    std::vector<u8> bios_window;
    // The unused half of the palette and OAM pages (the 2 KiB mirrors the machine does not map) holds a pattern; a store that reaches it changes it.
    static constexpr u8 kMirrorCanary = 0xDD;
    void arm_mirror_canary();
    u64 mirror_canary_violations() const;

    // ---- the image check at the end of crt0 and the overlay loads (system/boot.cpp)
    struct Check {
        std::string what;
        bool ok = true;
        u64 bytes = 0;
        std::string detail;
    };
    std::vector<Check> checks;

    // ---- statistics
    double host_seconds = 0;
    u64 events_fired = 0, scheduler_rounds = 0, time_jumps = 0;
    u64 swi_hits[2][256] = {};
    u64 vblank_irqs[2] = {};   // VBlank interrupts raised per CPU (the CPU enabled them in DISPSTAT)

private:
    std::vector<Event> events_;
    u64 next_seq_ = 0;
    void fire(const Event& e);
    bool pop_event(Event& e);
    void advance_time();
    std::unique_ptr<Context[]> context_storage_;
};

// system/threads.cpp: a safe point (cpu/runtime.h irq_service) with the machine installed.
void machine_irq_service(Machine& m, Context& c, u32 pc_with_thumb_bit);
void run_cpu_entry(void* argument);   // the fiber entry of a CPU's first thread

Machine* machine();                 // the installed machine, or null
void machine_install(Machine* m);

// The thread-switch checks (system/threads.cpp): null when a resume or a park is right, else a sentence for the ThreadFault stop.
const char* thread_resume_fault(const Machine::ThreadPair& pair, ParkedThread::Kind kind, u32 target, u32 cpsr, u32 interrupted_pc);
const char* thread_park_fault(const Machine::ThreadPair& pair, u32 caller);
// The one return a thread's entry function may make: to the exit address its context was made with (system/threads.cpp thread_entry).
bool thread_return_is_exit(u32 back, u32 exit_target);

}  // namespace ndogs
