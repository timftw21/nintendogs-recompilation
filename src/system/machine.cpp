#include "system/machine.h"

#include <algorithm>
#ifdef _WIN32
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#include <chrono>
#include <new>

#include "cpu/arena.h"
#include "cpu/stop.h"
#include "graphics/vk_device.h"
#include "system/devices.h"
#include "system/input_script.h"
#include "system/mic.h"
#include "system/live_input.h"
#include "system/pacer.h"
#include "system/save_file.h"
#include "system/observe.h"
#include "system/video_system.h"
#include "system/host.h"

namespace ndogs {

namespace {
Machine* g_machine = nullptr;

bool event_after(const Event& a, const Event& b) { return a.time != b.time ? a.time > b.time : a.seq > b.seq; }
}  // namespace

Machine* machine() { return g_machine; }
void machine_install(Machine* m) {
    g_machine = m;
    stop_set_pc_hint(m ? [](const Context& c) -> u32 { return g_machine ? g_machine->io_pc[c.cpu == 7 ? 1 : 0] : 0; } : nullptr);
}

Machine::Machine(const MachineOptions& o) try : options(o) {
    arena_reserve(Cpu::arm9);
    arena_reserve(Cpu::arm7);
    // Both contexts in one cache-line aligned block.
    context_storage_ = std::make_unique<Context[]>(2);
    ctx[0] = &context_storage_[0];
    ctx[1] = &context_storage_[1];
    context_init(*ctx[0], 9);
    context_init(*ctx[1], 7);
    cpu[0].ctx = ctx[0];
    cpu[1].ctx = ctx[1];
    for (CpuRun& s : cpu) {
        s.parked.reserve(256);
        s.graveyard.reserve(256);
    }
    overlay_loads.reserve(256);
    math_reset();
    a7 = std::make_unique<Arm7State>();
    snd = std::make_unique<SoundState>();
    mic = std::make_unique<Mic>();
    card = std::make_unique<CardState>();
    gx = std::make_unique<GeometryState>();
    obs = std::make_unique<Observer>();
    video = std::make_unique<VideoSystem>();
    configure_observer();
    video_configure(*this);
    if (!options.script_file.empty()) install_input_script(*this, parse_input_script(options.script_file));
    register_devices();
    if (const std::string e = remap_all(); !e.empty()) fail("the initial memory map: {}", e);
    // A CPU can enable HBlank interrupts or DMA after line start, even on the first line.
    for (u32 i = 0; i < 2; ++i) schedule(kHBlankStartCycle[i], EventKind::HBlank, i);
    schedule(kCyclesPerLine, EventKind::Line, 1);
} catch (...) {
    // HostMemory has already unmapped its views. The destructor will not run after a failed construction.
    arena_release(Cpu::arm9);
    arena_release(Cpu::arm7);
    throw;
}

Machine::~Machine() {
    if (g_machine == this) machine_install(nullptr);
    for (CpuRun& s : cpu) {
        fiber_destroy(s.fiber);
        for (const ParkedThread& p : s.parked) fiber_destroy(p.fiber);
        for (Fiber* f : s.graveyard) fiber_destroy(f);
    }
    mem.unmap_all();
    arena_release(Cpu::arm9);
    arena_release(Cpu::arm7);
}

void Machine::arm_mirror_canary() {
    std::memset(mem.physical(phys::kPalette + 0x800), kMirrorCanary, 0x800);
    std::memset(mem.physical(phys::kOam + 0x800), kMirrorCanary, 0x800);
}

u64 Machine::mirror_canary_violations() const {
    u64 n = 0;
    for (u32 i = 0; i < 0x800; ++i) n += *mem.physical(phys::kPalette + 0x800 + i) != kMirrorCanary, n += *mem.physical(phys::kOam + 0x800 + i) != kMirrorCanary;
    return n;
}

u32 Machine::state_of(const char* key, int cpu_index, bool required) const {
    const auto it = state.find(std::format("{}.{}", key, cpu_index == 0 ? "arm9" : "arm7"));
    if (it != state.end()) return it->second;
    if (required) fail("knowledge/hints/system_state.tsv has no row '{}' for the {}", key, cpu_index == 0 ? "ARM9" : "ARM7");
    return 0;
}

void Machine::note_frontier(const FrontierEntry& entry) {
    for (FrontierEntry& f : frontier)
        if (f.cpu == entry.cpu && f.address == entry.address && f.width == entry.width && f.write == entry.write && f.what == entry.what) {
            ++f.hits;
            return;
        }
    frontier.push_back(entry);
    frontier.back().hits = 1;
}

// ---- events -------------------------------------------------------------------------------------------------------------------------

void Machine::stall_check() {
    // FNV-1a over the words of main RAM and both WRAMs: any store by either CPU changes it.
    u64 h = 14695981039346656037ull;
    auto mix = [&](const u8* p, size_t n) {
        for (size_t i = 0; i + 8 <= n; i += 8) {
            u64 w;
            std::memcpy(&w, p + i, 8);
            h = (h ^ w) * 1099511628211ull;
        }
    };
    mix(mem.physical(phys::kMainRam), phys::kMainRamSize);
    mix(mem.physical(phys::kSharedWram), phys::kSharedWramSize);
    mix(mem.physical(phys::kArm7Wram), phys::kArm7WramSize);
    ++stall_checks;
    if (h == stall_hash) ++stalled_checks;
    else stalled_checks = 0;
    max_stalled_checks = std::max(max_stalled_checks, stalled_checks);
    stall_hash = h;
}

std::vector<u32> Machine::BindingRow::call_return_addresses() const {
    std::vector<u32> out;
    const auto it = data.find("call_site");
    if (it == data.end()) return out;
    const std::string& list = it->second;
    for (size_t at = 0; at < list.size();) {
        size_t end = list.find(',', at);
        if (end == std::string::npos) end = list.size();
        const std::string item = list.substr(at, end - at);
        at = end + 1;
        const size_t colon = item.find(':');
        const u32 site = static_cast<u32>(std::strtoul(item.c_str(), nullptr, 0));
        const bool thumb = colon != std::string::npos && item.compare(colon + 1, std::string::npos, "thumb") == 0;
        out.push_back(site + 4 + (thumb ? 1 : 0));
    }
    return out;
}

u32 Machine::BindingRow::call_site_of(u32 link) const {
    const auto returns = call_return_addresses();
    const auto it = data.find("call_site");
    if (it == data.end()) return 0;
    size_t index = 0;
    for (size_t at = 0; at < it->second.size(); ++index) {
        size_t end = it->second.find(',', at);
        if (end == std::string::npos) end = it->second.size();
        if (index < returns.size() && returns[index] == link) return static_cast<u32>(std::strtoul(it->second.c_str() + at, nullptr, 0));
        at = end + 1;
    }
    return 0;
}

u32 Machine::BindingRow::number(const char* key, u32 fallback) const {
    const auto it = data.find(key);
    return it == data.end() ? fallback : static_cast<u32>(std::strtoul(it->second.c_str(), nullptr, 0));
}

Machine::BindingRow* Machine::binding(const char* name, int cpu_index) {
    for (BindingRow& b : bindings)
        if (b.cpu == cpu_index && b.name == name) return &b;
    return nullptr;
}

u64 Machine::schedule(u64 time, EventKind kind, u32 arg) {
    const u64 seq = next_seq_++;
    events_.push_back({time, seq, kind, arg});
    std::push_heap(events_.begin(), events_.end(), event_after);
    return seq;
}

bool Machine::pop_event(Event& e) {
    if (events_.empty()) return false;
    std::pop_heap(events_.begin(), events_.end(), event_after);
    e = events_.back();
    events_.pop_back();
    return true;
}

void Machine::fire(const Event& e) {
    ++events_fired;
    ++events_by_kind[static_cast<u32>(e.kind) & 15];
    switch (e.kind) {
        case EventKind::Line: {
            const u32 line = next_vcount < 0 ? e.arg : static_cast<u32>(next_vcount);
            if (next_vcount >= 0) {
                const s64 moved = (static_cast<s64>(e.arg) - next_vcount) * kCyclesPerLine;
                frame_origin += static_cast<u64>(moved);
                geometry_frame_moved(*this, moved);
                next_vcount = -1;
            }
            if (line == kVisibleLines) {
                geometry_catch_up(*this);   // the observers below read the engine's state
                ++frames;
                if (pacer) pacer->note_vblank(e.time);
                if (save_writer) save_writer->poll(*this);
                for (int i = 0; i < 2; ++i)
                    if (dispstat_enable[i] & 8) ++vblank_irqs[i], raise(i, irq::VBlank);
                if (options.max_frames && frames >= options.max_frames) request_stop();
                video_vblank(*this);    // the frame just drawn is composed from what the lines read
                observe_vblank(*this);  // the state the visible lines were drawn from, before the VBlank's DMAs and the engine's next commands
                video_end_vblank(*this);
                geometry_vblank(*this);  // the renderer's registers are latched and a swapped polygon list becomes the one the next frame shows
                dma_trigger(*this, 1);
                geometry_event(*this, e.time);  // a SWAP_BUFFERS held the engine until this VBlank
                if ((frames & 15) == 0) stall_check();
            }
            if (options.max_cycles && now >= options.max_cycles) request_stop();
            input_script_line(*this, line);
            if (live) live_input_line(*this, line);
            if (line == 0 && !options.ram_dumps.empty())
                for (const auto& [frame, file] : options.ram_dumps)
                    if (frame == frames) write_file(file, std::span<const u8>(mem.physical(phys::kMainRam), phys::kMainRamSize));
            dma_display_start(*this, line);
            if (line < kVisibleLines) video_scanline(*this, line);
            for (int i = 0; i < 2; ++i) {
                if ((dispstat_enable[i] & 0x20) && vcount_target[i] == line) raise(i, irq::VCount);
                schedule(e.time + kHBlankStartCycle[i], EventKind::HBlank, i);
            }
            schedule(e.time + kCyclesPerLine, EventKind::Line, (line + 1) % kLinesPerFrame);
            break;
        }
        case EventKind::HBlank:
            if (dispstat_enable[e.arg] & 0x10) raise(e.arg, irq::HBlank);
            if (e.arg == 0 && video_line() < kVisibleLines) dma_trigger(*this, 2);
            break;
        case EventKind::Wake:
            break;  // the timed wait's end: cpu_runnable compares the clock
        case EventKind::Timer: timer_event(*this, e.arg, e.seq, e.time); break;
        case EventKind::Spi: spi_event(*this, e.time); break;
        case EventKind::Sound: {
            // A log or live sink also requests idle steps. These cannot change guest state
            // and must not wake a polling CPU earlier just because we are recording.
            const bool idle = snd->spu.idle();
            sound_event(*this, e.time);
            if (idle) return;
            break;
        }
        case EventKind::Card: card_event(*this, e.arg, e.time); break;
        case EventKind::Wifi: wifi_event(*this, e.arg, e.seq); break;
        case EventKind::Geometry: geometry_event(*this, e.time); break;
    }
    ++token;
}

// ---- interrupts ---------------------------------------------------------------------------------------------------------------------

void Machine::irq_recompute(int i) {
    Context& c = *ctx[i];
    c.pending = ((ime[i] & 1) && (ie[i] & ifl[i]) && !(c.cpsr & kCpsrI)) ? 1 : 0;
}

void Machine::raise(int i, u32 bits) {
    ifl[i] |= bits;
    irq_recompute(i);
    ++token;
}

// The SDK's wireless library keeps linked consoles in step this way: a parent whose VBlank drifts against its microsecond counter repeats a line now and then (ARM7 0x027e5b40), a child follows
// its parent (0x027e5df4). GBATEK (DS Video Stuff) allows it while the old and the new line are both in 202-212, all of them after the VBlank's start; the written line comes next (melonDS,
// GPU::SetVCount), so the frame gets longer or shorter by whole lines. What a write outside that range does is not documented.
void Machine::vcount_write(int i, u32 value) {
    constexpr u32 kFirst = 202, kLast = 212;
    const u32 line = video_line();
    if (value < kFirst || value > kLast || line < kFirst || line > kLast) {
        StopDetail d;
        d.address = 0x04000006;
        d.width = 2;
        d.value = value;
        d.extra = line;
        d.text = "a write to VCOUNT with the old line (extra) or the new one outside 202-212 (GBATEK documents no other use)";
        guest_stop(*ctx[i], StopReason::UnimplementedRegisterBit, d);
    }
    next_vcount = static_cast<s32>(value);
}

u16 Machine::dispstat_read(int i) const {
    const u32 line = video_line();
    u16 v = dispstat_enable[i] & 0x38;
    if (line >= kVisibleLines && line < kLinesPerFrame - 1) v |= 1;                 // VBlank: lines 192-261
    if (video_cycle_in_line() >= kHBlankStartCycle[i]) v |= 2;
    if (line == vcount_target[i]) v |= 4;
    v |= static_cast<u16>((vcount_target[i] & 0xFF) << 8) | static_cast<u16>((vcount_target[i] & 0x100) >> 1);
    return v;
}

// ---- running ------------------------------------------------------------------------------------------------------------------------

bool Machine::cpu_runnable(int i) const {
    const CpuRun& s = cpu[i];
    if (!s.started) return false;
    switch (s.wait) {
        case Wait::none: return true;
        case Wait::halt: return wake_condition(i);
        case Wait::poll: return token != s.stuck_token;
        case Wait::timer: return now >= s.wake_time;
    }
    return false;
}

void Machine::cpu_yield(int i, Wait w) {
    CpuRun& s = cpu[i];
    s.wait = w;
    if (w == Wait::poll) s.stuck_token = token;
    fiber_switch(root);
}

void Machine::cpu_ready_to_yield(int i) {
    ++token;
    cpu[i].wait = Wait::none;
    fiber_switch(root);
}

void Machine::cpu_halt(int i) {
    if (wake_condition(i)) return;
    ++token;
    cpu_yield(i, Wait::halt);
}

void Machine::cpu_wait_cycles(int i, u64 cycles) {
    CpuRun& s = cpu[i];
    s.wake_time = now + cycles;
    schedule(s.wake_time, EventKind::Wake, static_cast<u32>(i));
    cpu_yield(i, Wait::timer);
}

void Machine::advance_time() {
    Event e;
    if (!pop_event(e)) {
        Context& c = *ctx[cpu[0].started ? 0 : 1];
        StopDetail d;
        d.text = "both CPUs are waiting (halted, in a timed wait or polling a loop that nothing can end) and no event is pending: the guest cannot make progress";
        guest_stop(c, StopReason::Hang, d);
    }
    heartbeat.store(++time_jumps, std::memory_order_relaxed);   // the events at one moment all fire below, so the next jump is to a later one
    if (pacer) {
        // An event at the same time as a VBlank is waited for strictly too: the VBlank must not fire a batch early because another event shared its time.
        auto vblank = [](const Event& x) { return x.kind == EventKind::Line && x.arg == kVisibleLines; };
        const bool strict = vblank(e) || std::any_of(events_.begin(), events_.end(), [&](const Event& x) { return x.time == e.time && vblank(x); });
        pacer->wait_until(e.time, strict);
    }
    now = std::max(now, e.time);
    fire(e);
    while (!events_.empty() && events_.front().time <= now) {
        pop_event(e);
        fire(e);
    }
}

Machine::Exit Machine::run() {
    root = fiber_init();
    if (now == 0) {
        input_script_line(*this, 0);
        if (live) live_input_line(*this, 0);
    }
    const auto start = std::chrono::steady_clock::now();
    run_start = start;
    const bool profiling = options.profile;
    const u64 loop_begin = profiling ? __rdtsc() : 0;
    for (;;) {
        if (stop_requested) break;
        ++scheduler_rounds;
        if ((scheduler_rounds & 0xFF) == 0) {
            host_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const u64 bytes = host_private_bytes();
            if (bytes > options.host_memory_limit) {   // the allocator is asked only then
                const u64 video_memory = vk_vram_use().allocated;
                if (over_memory_limit(bytes, video_memory, options.host_memory_limit)) {
                    StopDetail d;
                    d.value = static_cast<u32>((bytes - video_memory) >> 20);
                    d.text = "private bytes without video memory (value, in MiB) passed the limit of the run";
                    guest_stop(*ctx[0], StopReason::MemoryLimit, d);
                }
            }
        }
        bool ran = false;
        for (int i = 0; i < 2; ++i) {
            if (!cpu_runnable(i)) continue;
            CpuRun& s = cpu[i];
            const bool from_poll = s.wait == Wait::poll;
            const u64 token_before = token;
            s.wait = Wait::none;
            s.slice_polled = from_poll;
            current_cpu = i;
            const u64 slice_begin = profiling ? __rdtsc() : 0;
            fiber_switch(s.fiber);
            if (profiling) prof.guest_ticks += __rdtsc() - slice_begin;
            current_cpu = -1;
            ++s.slices;
            ran = true;
            if (s.wait == Wait::poll) {
                ++s.polls;
                if (from_poll && token == token_before) {
                    s.stuck_token = token;  // a poll that found nothing: stuck until something changes
                } else {
                    ++token;
                    s.stuck_token = token;
                }
            } else {
                ++token;
                if (s.wait == Wait::halt) ++s.halts;
            }
            for (Fiber* f : s.graveyard) fiber_destroy(f);
            s.graveyard.clear();
            if (stop_requested) break;
        }
        if (!ran && !stop_requested) {
            const u64 event_begin = profiling ? __rdtsc() : 0;
            advance_time();
            if (profiling) prof.event_ticks += __rdtsc() - event_begin;
        }
    }
    video_finish(*this);
    host_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (profiling) prof.loop_ticks = __rdtsc() - loop_begin;
    return options.max_frames && frames >= options.max_frames ? Exit::FramesDone : Exit::Requested;
}

}  // namespace ndogs
