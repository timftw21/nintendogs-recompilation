// nintendogs-tool run (DESIGN.txt section 8): boots the machine and runs it headless, muted and deterministic, and reports what happened.
// The report names why the run stopped, how far it got, what the hardware coverage is by device, and the ranked queue of what the run (and
// the census) found that nothing implements yet. A hang watchdog dumps both CPUs; stops carry a guest backtrace.

#include "system/run.h"

#include "common/frame_list.h"
#include "common/option_value.h"
#include "system/compare_command.h"

#include "system/devices.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <map>
#include <mutex>
#include <print>
#include <set>
#include <thread>
#include <unordered_map>

#include "cpu/arena.h"
#include "cpu/dispatch.h"
#include "cpu/stop.h"
#include "graphics/vk_device.h"
#include "system/boot.h"
#include "system/hardware_names.h"
#include "system/audio_wav.h"
#include "system/hints.h"
#include "system/mic.h"
#include "system/sound_log.h"
#include "system/host.h"
#include "system/io.h"
#include "system/machine.h"
#include "system/observe.h"
#include "system/pacer.h"
#include "system/save_file.h"
#include "system/video_system.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ndogs {

namespace {

// ---- the host function to guest function map ("the generated address map") --------------------------------------------------------------

struct Symbol {
    uintptr_t host;
    u32 guest;
    int cpu;       // 9 or 7
    int overlay;   // -1 outside the overlay region
};

std::vector<Symbol> g_symbols;

std::unordered_map<uintptr_t, size_t> g_symbol_at;  // the host address a generated function starts at -> its entry in g_symbols

void build_symbols() {
    const GuestTables* t = tables_installed();
    if (!t || !g_symbols.empty()) return;
    auto add = [&](const DispatchTable& table, int cpu, int overlay) {
        for (u32 i = 0; i < table.count; ++i)
            if (table.entries[i].fn) g_symbols.push_back({reinterpret_cast<uintptr_t>(table.entries[i].fn), table.entries[i].address & ~1u, cpu, overlay});
    };
    add(t->arm9, 9, -1);
    for (int o = 0; o < 30; ++o) add(t->overlays[o], 9, o);
    add(t->arm7, 7, -1);
    add(t->bound_bodies_arm9, 9, -1);
    add(t->bound_bodies_arm7, 7, -1);
    std::sort(g_symbols.begin(), g_symbols.end(), [](const Symbol& a, const Symbol& b) { return a.host < b.host; });
    for (size_t i = 0; i < g_symbols.size(); ++i) g_symbol_at[g_symbols[i].host] = i;
}

// The guest function a host code address lies in. On Windows the unwind table knows where the host function containing the address starts, so the
// lookup is exact (the generated functions and the translated bodies under the bindings are the symbols); elsewhere it is the nearest symbol below,
// bounded by the next one.
const Symbol* symbol_of(uintptr_t host) {
#ifdef _WIN32
    DWORD64 image_base = 0;
    if (PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(host, &image_base, nullptr)) {
        const auto it = g_symbol_at.find(static_cast<uintptr_t>(image_base + entry->BeginAddress));
        return it == g_symbol_at.end() ? nullptr : &g_symbols[it->second];
    }
    return nullptr;
#else
    if (g_symbols.empty() || host < g_symbols.front().host) return nullptr;
    auto it = std::upper_bound(g_symbols.begin(), g_symbols.end(), host, [](uintptr_t v, const Symbol& s) { return v < s.host; });
    const Symbol* s = &*(it - 1);
    const uintptr_t limit = it != g_symbols.end() ? std::min<uintptr_t>(it->host, s->host + 0x40000) : s->host + 0x4000;
    return host < limit ? s : nullptr;
#endif
}

std::string describe_symbol(const Symbol& s, uintptr_t host) {
    return std::format("{} {}0x{:08x} +0x{:x}", s.cpu == 9 ? "arm9" : "arm7", s.overlay >= 0 ? std::format("overlay {} ", s.overlay) : std::string(), s.guest, host - s.host);
}

// The guest functions on the running fiber's host stack, innermost first.
std::string backtrace_of_this_stack() {
    JsonWriter json;
    json.begin_array();
#ifdef _WIN32
    void* frames[64];
    const USHORT n = RtlCaptureStackBackTrace(0, 64, frames, nullptr);
    const Symbol* last = nullptr;
    for (USHORT i = 0; i < n; ++i) {
        const uintptr_t at = reinterpret_cast<uintptr_t>(frames[i]);
        const Symbol* s = symbol_of(at);
        if (!s || s == last) continue;
        last = s;
        json.value(describe_symbol(*s, at));
    }
#endif
    json.end_array();
    return json.text();
}

// ---- the run's state, for the stop hook and the watchdog ------------------------------------------------------------------------------

struct RunState {
    Machine* machine = nullptr;
    const InstallPaths* paths = nullptr;
    RunOptions options;
    std::chrono::steady_clock::time_point start;
    std::atomic<bool> finished{false};
    void* emulation_thread = nullptr;
    // `run --profile`: where the host's instruction pointer was, sampled from another thread.
    struct Samples {
        std::unordered_map<u64, u64> guest;     // (cpu << 32) | guest function address
        std::unordered_map<u64, u64> runtime;   // RVA of the host function in this tool
        std::map<std::string, u64> foreign;     // samples in other modules (the fiber switch lives in ntdll)
        u64 total = 0;
    } samples;
    u64 module_base = 0;
};
thread_local RunState* g_run = nullptr;
#ifdef _WIN32
std::mutex sample_lock;
HANDLE sample_thread = nullptr;
#endif

const char* wait_name(Wait w) {
    switch (w) {
        case Wait::none: return "running or ready";
        case Wait::halt: return "halted until an interrupt";
        case Wait::poll: return "polling a loop";
        case Wait::timer: return "in a timed wait";
    }
    return "?";
}

std::string hex32(u32 v) { return std::format("0x{:08x}", v); }

void write_cpu_state(JsonWriter& json, const Machine& m, int i) {
    const Context& c = *m.ctx[i];
    const CpuRun& s = m.cpu[i];
    json.begin_object();
    json.field("cpu", i == 0 ? "arm9" : "arm7").field("state", wait_name(s.wait)).field("started", s.started);
    json.field("wait_pc", hex32(s.wait_pc));
    if (s.wait == Wait::poll) json.field("polling", std::format("{} at 0x{:08x} (loop back-edge 0x{:08x})", poll_kind_name(static_cast<PollKind>(s.poll_kind)), s.poll_address, s.poll_pc));
    json.field("thread_key", hex32(s.running_key)).field("parked_threads", s.parked.size());
    json.key("parked").begin_array();
    for (const ParkedThread& p : s.parked) json.value(std::format("{} {}", hex32(p.key), p.kind == ParkedThread::Kind::in_irq_return ? "in an IRQ return" : "in a context load"));
    json.end_array();
    json.key("r").begin_array();
    for (int k = 0; k < 15; ++k) json.value(hex32(c.r[k]));
    json.end_array();
    json.field("cpsr", hex32(c.flags | c.cpsr)).field("spsr", hex32(c.spsr));
    json.key("calls_that_unwound_to_an_outer_frame").begin_array();
    for (u32 k = 0; k < c.outer_return_sites; ++k) json.begin_object().field("site", hex32(c.outer_returns[k].site)).field("expected_return", hex32(c.outer_returns[k].expected)).field("returned_to", hex32(c.outer_returns[k].got)).field("count", c.outer_returns[k].count).end_object();
    json.end_array();
    json.field("ime", m.ime[i]).field("ie", hex32(m.ie[i])).field("if", hex32(m.ifl[i])).field("irq_pending", c.pending != 0);
    json.field("slices", s.slices).field("polls", s.polls).field("halts", s.halts).field("irqs_taken", s.irqs_taken).field("thread_switches", s.thread_switches).field("fibers_created", s.fibers_created);
    json.end_object();
}

// The coverage of the hardware by device: the registers the census says the game touches, which the table implements, which it ignores on purpose
// (knowledge/platform-bindings.tsv), and which the run hit.
struct DeviceCoverage {
    u64 census = 0, implemented = 0, ignored = 0, hit = 0, unimplemented_sites = 0;
};

std::map<std::string, DeviceCoverage> coverage_by_device(const Machine* m, const InstallPaths& paths) {
    std::map<std::string, DeviceCoverage> out;
    const std::vector<IoReg> table = m ? std::vector<IoReg>() : make_io_table();
    const std::vector<IoReg>& regs = m ? m->regs : table;
    const Tsv census = read_tsv(paths.knowledge / "io_registers.tsv");
    const int c_cpu = census.column("cpu"), c_addr = census.column("address"), c_loads = census.column("loads"), c_stores = census.column("stores");
    if (std::min({c_cpu, c_addr, c_loads, c_stores}) < 0) fail("incomplete I/O census header");
    for (const auto& row : census.rows) {
        if (row.size() <= static_cast<size_t>(std::max({c_cpu, c_addr, c_loads, c_stores}))) fail("incomplete I/O census row");
        const int cpu = row[c_cpu] == "arm7" ? 1 : 0;
        const u32 address = static_cast<u32>(parse_number(row[c_addr]));
        DeviceCoverage& d = out[io_device_of(cpu, address)];
        ++d.census;
        const IoReg* found = nullptr;
        for (const IoReg& r : regs)
            if ((r.cpus & (1u << cpu)) && address >= r.address && address < r.address + r.width) found = &r;
        if (cpu == 1 && address >= 0x04800000 && address < 0x04810000 && (!parse_number(row[c_loads]) || wifi_models(address, false)) &&
            (!parse_number(row[c_stores]) || wifi_models(address, true))) {  // the wireless window is modelled outside the table (wifi.cpp)
            ++d.implemented;
            if (m && wifi_touched(*const_cast<Machine*>(m), address)) ++d.hit;
        } else if (found && (!parse_number(row[c_loads]) || found->read) && (!parse_number(row[c_stores]) || found->write)) {
            ++d.implemented;
            if (found->ignored) ++d.ignored;
            if (found->reads[cpu] + found->writes[cpu]) ++d.hit;
        } else {
            d.unimplemented_sites += parse_number(row[c_loads]) + parse_number(row[c_stores]);
        }
    }
    return out;
}

// The host functions of this tool by address, from the link map beside it (/MAP: "Publics by Value" lines "seg:offset  name  Rva+Base  f  lib:object"); empty when
// there is none. The names are the linker's (decorated C++ names).
std::vector<std::pair<u64, std::string>> read_link_map() {
    std::vector<std::pair<u64, std::string>> out;
#ifdef _WIN32
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n) return out;
    std::filesystem::path map = std::filesystem::path(std::wstring(path, n)).replace_extension(".map");
    std::ifstream in(map);
    if (!in) return out;
    const u64 base = reinterpret_cast<u64>(GetModuleHandleW(nullptr));
    u64 preferred = 0;
    bool publics = false;
    std::string line;
    while (std::getline(in, line)) {
        if (line.find("Preferred load address is") != std::string::npos) preferred = std::strtoull(line.c_str() + line.find("is") + 2, nullptr, 16);
        if (line.find("Publics by Value") != std::string::npos) {
            publics = true;
            continue;
        }
        if (!publics) continue;
        std::istringstream words(line);
        std::string segment, name, address;
        if (!(words >> segment >> name >> address) || segment.size() < 6 || segment[4] != ':' || segment.compare(0, 4, "0001") != 0) continue;
        out.emplace_back(std::strtoull(address.c_str(), nullptr, 16) - preferred + base, name);
    }
    std::sort(out.begin(), out.end());
#endif
    return out;
}

void write_report(JsonWriter& json, const RunState& rs, const char* outcome, const std::string* stop_report) {
    Machine& m = *rs.machine;
    json.field("outcome", outcome);
    json.field("survey", rs.options.survey);
    if (stop_report) json.key("stop").json(*stop_report);
    json.key("progress").begin_object();
    json.field("frames_requested", rs.options.frames).field("frames", m.frames);
    json.key("vblank_interrupts").begin_object().field("arm9", m.vblank_irqs[0]).field("arm7", m.vblank_irqs[1]).end_object();
    json.key("livelock").begin_object().field("checks", m.stall_checks).field("longest_run_of_unchanged_checks", m.max_stalled_checks).field("unchanged_checks_now", m.stalled_checks)
        .field("verdict", m.stalled_checks >= 4 ? "livelock: the guest's RAM has not changed for the last 64 frames while the frames advance" : "advancing").end_object();
    json.field("virtual_cycles", m.now).field("virtual_seconds", static_cast<double>(m.now) / static_cast<double>(kMasterClockHz));
    json.field("scheduler_rounds", m.scheduler_rounds).field("time_jumps", m.time_jumps).field("events", m.events_fired);
    json.end_object();
    json.key("host").begin_object();
    json.field("seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - rs.start).count());
    json.field("scheduler_seconds", m.host_seconds).field("peak_private_bytes", host_peak_bytes()).field("private_bytes", host_private_bytes()).field("video_memory_bytes", vk_vram_use().allocated);
    json.field("view_map_calls", m.mem.map_calls()).field("memory_view_rebuilds", m.remap_calls);
    json.end_object();
    json.key("cpus").begin_array();
    for (int i = 0; i < 2; ++i) write_cpu_state(json, m, i);
    json.end_array();
    json.key("checks").begin_array();
    for (const Machine::Check& c : m.checks) json.begin_object().field("what", c.what).field("ok", c.ok).field("bytes", c.bytes).field("detail", c.detail).end_object();
    json.end_array();
    json.key("overlays_loaded").begin_array();
    for (const u32 o : m.overlay_loads) json.value(o);
    json.end_array();
    // Every overlay load, with the result of its image check (a load without a passing check fails the run).
    u64 unchecked = 0;
    json.key("overlays").begin_array();
    for (size_t i = 0; i < m.overlay_loads.size(); ++i) {
        const bool checked = i < m.overlay_checked.size() && m.overlay_checked[i];
        if (!checked) ++unchecked;
        json.begin_object().field("overlay", m.overlay_loads[i]).field("loaded_in_frame", i < m.overlay_load_frames.size() ? m.overlay_load_frames[i] : 0).field("image_check", checked ? "passed" : "missing").end_object();
    }
    json.end_array();
    json.field("overlays_without_a_passing_check", unchecked);
    // The bindings and how often each fired: a binding or a check that never fires shows up here with zeros.
    json.key("bindings").begin_array();
    for (const Machine::BindingRow& b : m.bindings)
        json.begin_object().field("cpu", b.cpu == 0 ? "arm9" : "arm7").field("address", hex32(b.address)).field("name", b.name).field("kind", b.kind).field("calls", b.calls).field("condition_matched", b.matched).field("never_fired", b.matched == 0).end_object();
    json.end_array();
    json.key("events_by_source").begin_object();
    {
        static const char* names[] = {"line", "hblank", "wake", "timer", "spi", "sound", "card", "wifi", "geometry"};
        for (int k = 0; k < 9; ++k) json.field(names[k], m.events_by_kind[k]);
        json.field("per_frame_line", m.frames ? static_cast<double>(m.events_by_kind[0]) / static_cast<double>(m.frames) : 0.0);
    }
    json.end_object();
    json.key("swi_hits").begin_object();
    for (int i = 0; i < 2; ++i) {
        json.key(i == 0 ? "arm9" : "arm7").begin_object();
        for (u32 n = 0; n < 256; ++n)
            if (m.swi_hits[i][n]) json.field(std::format("0x{:02x} {}", n, swi_name(i == 0 ? Cpu::arm9 : Cpu::arm7, n)), m.swi_hits[i][n]);
        json.end_object();
    }
    json.end_object();

    {
        u64 divisions = 0, roots = 0;
        math_counts(divisions, roots);
        const Machine::DeviceStats& d = m.stats;
        json.key("devices").begin_object()
            .field("dma_transfers", d.dma_transfers).field("dma_units", d.dma_units).field("timer_overflows", d.timer_overflows)
            .field("divisions", divisions).field("square_roots", roots)
            .field("spi_bytes", d.spi_bytes).field("rtc_commands", d.rtc_commands).field("sound_mixer_steps", d.sound_steps)
            .field("sound_mixer_steps_if_it_ran_all_the_time", m.now / 1024).field("sound_channel_starts", d.sound_channel_starts).field("sound_capture_starts", d.sound_capture_starts).field("sound_steps_taken_with_the_master_disabled", d.sound_steps_master_off)
            .field("card_rom_blocks", d.card_blocks).field("card_rom_bytes", d.card_bytes)
            .field("backup_spi_bytes", d.backup_bytes).field("backup_programs", d.backup_programs).field("backup_erases", d.backup_erases)
            .field("geometry_commands", d.geometry_commands).field("geometry_swap_buffers", d.geometry_swaps).field("swaps_with_w_buffering", m.stats.swaps_w_buffering).field("swap_depth_mode_changes", m.stats.swap_depth_mode_changes).field("swap_depth_mode_first_change", m.stats.swap_depth_mode_changes ? std::format("swap {} (frame {})", m.stats.swap_depth_mode_first_change_swap, m.stats.swap_depth_mode_first_change_frame) : std::string("none")).field("geometry_fifo_high_water", d.geometry_fifo_high)
            .field("wifi_baseband_transfers", d.wifi_bb).field("wifi_rf_transfers", d.wifi_rf).field("wifi_frames_sent", d.wifi_frames)
            .field("mirror_canary_violations", m.mirror_canary_violations())
            .end_object();
        json.key("microphone").begin_object().field("aux_conversions", m.mic->conversions()).field("first_conversion_cycle", m.mic->first_conversion_cycle()).field("last_conversion_cycle", m.mic->last_conversion_cycle())
            .field("conversions_with_the_amplifier_off", m.mic->amplifier_off_conversions()).field("conversions_clipped", m.mic->clipped_conversions())
            .field("amplifier_register_2", m.a7->power_regs[2]).field("amplifier_gain_register_3", m.a7->power_regs[3]).end_object();
    }
    json.key("hardware").begin_object();
    for (const auto& [device, d] : coverage_by_device(&m, *rs.paths))
        json.key(device).begin_object().field("census_registers", d.census).field("implemented", d.implemented).field("ignored_on_purpose", d.ignored).field("hit_by_the_run", d.hit).field("unimplemented_access_sites", d.unimplemented_sites).end_object();
    json.end_object();

    json.key("frontier").begin_array();
    std::vector<FrontierEntry> queue = m.frontier;
    std::stable_sort(queue.begin(), queue.end(), [](const FrontierEntry& a, const FrontierEntry& b) { return a.hits > b.hits; });
    for (const FrontierEntry& f : queue)
        json.begin_object().field("device", f.device).field("what", f.what).field("cpu", f.cpu == 0 ? "arm9" : "arm7").field("address", hex32(f.address)).field("width", f.width)
            .field("access", f.write ? "write" : "read").field("value", hex32(f.value)).field("first_pc", hex32(f.pc)).field("thread", hex32(f.thread)).field("hits", f.hits).end_object();
    json.end_array();

    {
        // The registers the guest accessed most (a polling loop or a command port shows up here): the I/O handlers' share of a frame follows from these.
        struct Row {
            const IoReg* reg;
            u64 reads, writes;
        };
        std::vector<Row> rows;
        for (const IoReg& r : m.regs)
            if (r.reads[0] + r.reads[1] + r.writes[0] + r.writes[1]) rows.push_back({&r, r.reads[0] + r.reads[1], r.writes[0] + r.writes[1]});
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.reads + a.writes > b.reads + b.writes; });
        u64 total = 0;
        for (const Row& r : rows) total += r.reads + r.writes;
        json.key("io_accesses").begin_object().field("total_through_the_register_table", total);
        json.key("most_accessed").begin_array();
        for (size_t i = 0; i < rows.size() && i < 16; ++i)
            json.begin_object().field("register", rows[i].reg->name).field("address", hex32(rows[i].reg->address)).field("device", rows[i].reg->device).field("reads", rows[i].reads).field("writes", rows[i].writes).end_object();
        json.end_array().end_object();
    }
    observe_finish(m);
    observe_report(m, json);
    video_report(m, json);
    if (m.options.profile && !stop_report) {
        const Machine::Profile& p = m.prof;
        const double seconds = m.host_seconds, ticks_per_second = p.loop_ticks && seconds > 0 ? static_cast<double>(p.loop_ticks) / seconds : 1.0;
        json.key("profile").begin_object();
        json.key("timing").begin_object().field("note", "rdtsc around the guest slices, the event processing and the I/O handlers (which run inside the slices)")
            .field("loop_seconds", seconds).field("guest_slices_seconds", static_cast<double>(p.guest_ticks) / ticks_per_second)
            .field("events_seconds", static_cast<double>(p.event_ticks) / ticks_per_second).field("sound_mixer_seconds_inside_events", static_cast<double>(p.sound_ticks) / ticks_per_second)
            .field("scheduler_other_seconds", static_cast<double>(p.loop_ticks - p.guest_ticks - p.event_ticks) / ticks_per_second)
            .field("io_handlers_seconds_inside_slices", static_cast<double>(p.io_ticks) / ticks_per_second).field("io_accesses", p.io_calls)
            .field("slices", m.cpu[0].slices + m.cpu[1].slices).field("scheduler_rounds", m.scheduler_rounds).end_object();
        const auto names = read_link_map();
        const RunState::Samples& s = rs.samples;
        auto top = [&](const std::unordered_map<u64, u64>& table, size_t n) {
            std::vector<std::pair<u64, u64>> v(table.begin(), table.end());
            std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second || (a.second == b.second && a.first < b.first); });
            if (v.size() > n) v.resize(n);
            return v;
        };
        json.key("samples").begin_object().field("total", s.total);
        u64 guest_total = 0, runtime_total = 0, foreign_total = 0;
        for (const auto& [k, c] : s.guest) guest_total += c;
        for (const auto& [k, c] : s.runtime) runtime_total += c;
        for (const auto& [k, c] : s.foreign) foreign_total += c;
        json.field("in_translated_guest_code", guest_total).field("in_the_runtime_and_devices", runtime_total).field("in_other_modules", foreign_total);
        json.key("other_modules").begin_object();
        for (const auto& [k, c] : s.foreign) json.field(k, c);
        json.end_object();
        json.key("top_guest_functions").begin_array();
        for (const auto& [key, c] : top(s.guest, 12))
            json.begin_object().field("cpu", (key >> 32) == 9 ? "arm9" : "arm7").field("function", hex32(static_cast<u32>(key))).field("samples", c).field("share", s.total ? static_cast<double>(c) / static_cast<double>(s.total) : 0.0).end_object();
        json.end_array();
        json.key("top_runtime_functions").begin_array();
        for (const auto& [rva, c] : top(s.runtime, 14)) {
            const u64 address = rs.module_base + rva;
            std::string name = "(no link map)";
            if (!names.empty()) {
                const auto it = std::upper_bound(names.begin(), names.end(), std::make_pair(address, std::string(1, '\xff')));
                if (it != names.begin()) name = std::prev(it)->second;
            }
            json.begin_object().field("rva", hex32(static_cast<u32>(rva))).field("function", name).field("samples", c).field("share", s.total ? static_cast<double>(c) / static_cast<double>(s.total) : 0.0).end_object();
        }
        json.end_array();
        json.end_object();
        json.end_object();
    }

    json.field("dispatch_targets_dropped", dispatch_trace_dropped());
    json.key("dispatch_targets_taken").begin_array();
    for (const DispatchTrace& t : dispatch_trace_collect()) {
        json.begin_object().field("cpu", t.cpu == 9 ? "arm9" : "arm7").field("target", hex32(t.target));
        if (t.overlay != kNoOverlay) json.field("overlay", t.overlay);
        json.field("first_site", hex32(t.site)).field("count", t.count).end_object();
    }
    json.end_array();
}

void emit_run_json(RunState& rs, const char* outcome, const std::string* stop_report) {
    JsonWriter json;
    json.begin_object().field("command", "run");
    write_report(json, rs, outcome, stop_report);
    json.field("ok", false);
    json.end_object();
    std::print(stdout, "{}", json.text());
    std::fflush(stdout);
    try {
        write_text(rs.paths->local / "reports" / "run.json", json.text());
    } catch (...) {
    }
}

void stop_hook(const std::string& report) {
    if (g_run && !g_run->finished.exchange(true)) {
        emit_run_json(*g_run, "stopped", &report);
        if (g_run->options.play && g_run->options.play->stopped) g_run->options.play->stopped(report);
    }
}

// ---- guest memory faults --------------------------------------------------------------------------------------------------------------------
// A load or store at an address no view maps faults in the host. The fault becomes a stop that names the guest address, the access and the guest
// function that made it (DESIGN.txt section 2: faults become structured guest crash reports).
#ifdef _WIN32
LONG CALLBACK fault_handler(PEXCEPTION_POINTERS info) {
    if (!g_run || !g_run->machine) return EXCEPTION_CONTINUE_SEARCH;
    Machine& m = *g_run->machine;
    if (m.mem.step_over_ignored_store(info)) return EXCEPTION_CONTINUE_EXECUTION;   // the ARM7 stored to its BIOS
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    const u64 address = info->ExceptionRecord->ExceptionInformation[1];
    const bool write = info->ExceptionRecord->ExceptionInformation[0] == 1;
    int cpu = -1;
    u64 guest = 0;
    for (int i = 0; i < 2; ++i) {
        const u64 base = reinterpret_cast<u64>(arena_ptr(i == 0 ? Cpu::arm9 : Cpu::arm7, 0));
        if (address >= base && address < base + layout::kSpace) cpu = i, guest = address - base;
    }
    if (info->ExceptionRecord->ExceptionInformation[0] <= 1 && video_capture_fault(m, address, cpu, static_cast<u32>(cpu < 0 ? address : guest), write)) return EXCEPTION_CONTINUE_EXECUTION;   // a page of a display capture (owned by the GPU, or being written by the capture now): the access goes on
    StopDetail d;
    const Symbol* s = symbol_of(info->ContextRecord->Rip);
    d.pc = s ? s->guest : 0;
    d.value = static_cast<u32>(info->ContextRecord->Rip & 0xFFFFFFFF);
    if (cpu < 0) {
        d.address = static_cast<u32>(address);
        d.text = "the host faulted outside the guest address spaces (a bug in the runtime); value is the low half of the host instruction pointer";
        guest_stop(*m.ctx[m.current_cpu < 0 ? 0 : m.current_cpu], StopReason::Internal, d);
    }
    d.address = static_cast<u32>(guest);
    d.width = 0;
    d.text = write ? "store to an unmapped address (the guest function is the nearest generated one below the faulting host instruction)" : "load from an unmapped address (the guest function is the nearest generated one below the faulting host instruction)";
    if (guest >= 0x06000000 && guest < 0x07000000 && !m.vram_conflict.empty()) d.text = m.vram_conflict.c_str();
    guest_stop(*m.ctx[cpu], StopReason::UnmappedAccess, d);
}
#endif

// ---- the hang watchdog -----------------------------------------------------------------------------------------------------------------------

std::atomic<u64> g_beats{0};   // run_beat

// Virtual time has moved on, or the emulation thread is in a host wait that says so (the pacer's, which includes the pause, and the GPU's).
u64 progress_of(const Machine& m) { return m.heartbeat.load(std::memory_order_relaxed) + (m.pacer ? m.pacer->heartbeat() : 0) + g_beats.load(std::memory_order_relaxed); }

void watchdog_main(RunState& rs) {
    const Machine& m = *rs.machine;
    u64 last = progress_of(m);
    // A hang is watchdog_ms / 100 looks in a row without progress. Counting looks rather than reading a clock means a machine waking from sleep (whose clock jumped while
    // nothing ran) needs as many fresh looks as ever before it is called a hang.
    const u32 looks_for_hang = std::max(1u, (rs.options.watchdog_ms + 99) / 100);
    u32 still = 0;
    for (;;) {
        // 100 ms between looks, in slices of 5: the thread is joined when the run ends (a detached one could look at the machine after it was freed: a rare crash at exit)
        for (int slice = 0; slice < 20 && !rs.finished.load(); ++slice) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (rs.finished.load()) return;
        const u64 now = progress_of(m);
        if (now != last) {
            last = now;
            still = 0;
            continue;
        }
        if (++still < looks_for_hang) continue;
        if (rs.finished.exchange(true)) return;
        // No progress: dump both CPUs, the guest threads and the host stack of the thread that is spinning, and end.
        std::string stack = "[]";
#ifdef _WIN32
        if (rs.emulation_thread) {
            HANDLE thread = static_cast<HANDLE>(rs.emulation_thread);
            if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
                CONTEXT context{};
                context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
                JsonWriter json;
                json.begin_array();
                if (GetThreadContext(thread, &context)) {
                    const Symbol* last_symbol = nullptr;
                    for (int depth = 0; depth < 64 && context.Rip; ++depth) {
                        if (const Symbol* s = symbol_of(context.Rip); s && s != last_symbol) {
                            last_symbol = s;
                            json.value(describe_symbol(*s, context.Rip));
                        }
                        DWORD64 image_base = 0;
                        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &image_base, nullptr);
                        if (!entry) {
                            context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);
                            context.Rsp += 8;
                            continue;
                        }
                        void* handler_data = nullptr;
                        DWORD64 establisher = 0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, context.Rip, entry, &context, &handler_data, &establisher, nullptr);
                    }
                }
                json.end_array();
                stack = json.text();
            }
        }
#endif
        StopDetail d;
        d.text = "no progress: virtual time stands still while the guest spins in code that never waits (a polling loop the analysis missed?), the two CPUs' polling loops keep waking each other, or the scheduler cannot go on";
        // Build the report by hand: the running CPU's context is the one the stop report prints; the dump adds both CPUs.
        JsonWriter report;
        report.begin_object().key("hang").begin_object();
        report.field("message", d.text).field("no_progress_ms", rs.options.watchdog_ms);
        report.key("cpus").begin_array();
        for (int i = 0; i < 2; ++i) write_cpu_state(report, m, i);
        report.end_array();
        report.key("host_stack_guest_functions").json(stack);
        report.end_object().end_object();
        std::fprintf(stderr, "%s\n", report.text().c_str());
        emit_run_json(rs, "hang", &report.text());
        std::fflush(stderr);
        if (rs.options.play && rs.options.play->stopped) rs.options.play->stopped(report.text());   // play tells the player (the emulation thread stays suspended meanwhile)
        std::_Exit(kStopExitCode);
    }
}

// `run --profile`: samples where the emulation thread's instruction pointer is, a few thousand times a second, from another thread.
void profile_main([[maybe_unused]] RunState& rs) {
#ifdef _WIN32
    HANDLE thread = static_cast<HANDLE>(rs.emulation_thread);
    rs.module_base = reinterpret_cast<u64>(GetModuleHandleW(nullptr));
    while (!rs.finished.load()) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(200);
        while (std::chrono::steady_clock::now() < until) std::this_thread::yield();
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) continue;
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        const BOOL captured = GetThreadContext(thread, &context);
        ResumeThread(thread);
        if (captured) {
            ++rs.samples.total;
            DWORD64 image_base = 0;
            PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &image_base, nullptr);
            const Symbol* s = symbol_of(context.Rip);
            if (s) {
                ++rs.samples.guest[(static_cast<u64>(s->cpu) << 32) | s->guest];
            } else if (entry && image_base == rs.module_base) {
                ++rs.samples.runtime[entry->BeginAddress];
            } else {
                HMODULE module = nullptr;
                wchar_t name[MAX_PATH] = L"?";
                if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(context.Rip), &module)) GetModuleFileNameW(module, name, MAX_PATH);
                std::wstring w(name);
                const size_t slash = w.find_last_of(L"\\/");
                std::string narrow;
                for (size_t i = slash == std::wstring::npos ? 0 : slash + 1; i < w.size(); ++i) narrow += static_cast<char>(w[i] < 128 ? w[i] : '?');
                ++rs.samples.foreign[narrow];
            }
        }
    }
#endif
}

}  // namespace

// ---- the static frontier (also printed by boot --plan) -------------------------------------------------------------------------------------

void write_static_frontier(JsonWriter& json, const InstallPaths& paths) {
    const std::vector<IoReg> table = make_io_table();
    struct Row {
        std::string device;
        u64 registers = 0, sites = 0;
        std::vector<std::string> names;
    };
    std::map<std::string, Row> devices;
    const Tsv census = read_tsv(paths.knowledge / "io_registers.tsv");
    const int c_cpu = census.column("cpu"), c_addr = census.column("address"), c_name = census.column("register"), c_loads = census.column("loads"), c_stores = census.column("stores");
    if (std::min({c_cpu, c_addr, c_name, c_loads, c_stores}) < 0) fail("incomplete I/O census header");
    for (const auto& row : census.rows) {
        if (row.size() <= static_cast<size_t>(std::max({c_cpu, c_addr, c_name, c_loads, c_stores}))) fail("incomplete I/O census row");
        const int cpu = row[c_cpu] == "arm7" ? 1 : 0;
        const u32 address = static_cast<u32>(parse_number(row[c_addr]));
        bool implemented = false;
        for (const IoReg& r : table)
            if ((r.cpus & (1u << cpu)) && address >= r.address && address < r.address + r.width && (!parse_number(row[c_loads]) || r.read) && (!parse_number(row[c_stores]) || r.write)) implemented = true;
        if (cpu == 1 && address >= 0x04800000 && address < 0x04810000 && (!parse_number(row[c_loads]) || wifi_models(address, false)) && (!parse_number(row[c_stores]) || wifi_models(address, true)))
            implemented = true;
        if (implemented) continue;
        Row& d = devices[io_device_of(cpu, address)];
        d.device = io_device_of(cpu, address);
        ++d.registers;
        d.sites += parse_number(row[c_loads]) + parse_number(row[c_stores]);
        if (d.names.size() < 40) d.names.push_back(std::format("{} {}", cpu ? "arm7" : "arm9", row[c_name]));
    }
    std::vector<Row> ranked;
    for (auto& [name, d] : devices) ranked.push_back(std::move(d));
    std::stable_sort(ranked.begin(), ranked.end(), [](const Row& a, const Row& b) { return a.sites > b.sites; });
    json.begin_array();
    for (const Row& d : ranked) {
        json.begin_object().field("device", d.device).field("registers_unimplemented", d.registers).field("access_sites", d.sites);
        json.key("registers").begin_array();
        for (const std::string& n : d.names) json.value(n);
        json.end_array().end_object();
    }
    json.end_array();
}

void run_beat() { g_beats.fetch_add(1, std::memory_order_relaxed); }

std::vector<std::pair<u64, fs::path>> parse_ram_dumps(const std::string& spec, u64 frames) {
    std::vector<std::pair<u64, fs::path>> dumps;
    for (size_t at = 0; at < spec.size();) {
        size_t end = spec.find(',', at);
        if (end == std::string::npos) end = spec.size();
        const std::string item = spec.substr(at, end - at);
        at = end + 1;
        const size_t colon = item.find(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 >= item.size()) fail_usage("--ram-dump wants FRAME:FILE, not '{}'", item);
        const u64 frame = option_number<u64>("--ram-dump's frame", std::string_view(item).substr(0, colon), 1, ~u64{0});
        if (frames && frame >= frames) fail_usage("--ram-dump {}: frame {} ends after the run's last VBlank, so --frames must be above {}", item, frame, frame);
        dumps.emplace_back(frame, utf8_path(item.substr(colon + 1)));
    }
    return dumps;
}

int command_run(const InstallPaths& paths, const RunOptions& options, JsonWriter& result) {
    RunState rs;
    rs.paths = &paths;
    rs.options = options;
    rs.start = std::chrono::steady_clock::now();
    build_symbols();
    dispatch_trace_enable();
    vk_set_wait_hook(run_beat);

    // A headless run saves to a scratch backup image of its own, blank (0xFF: erased flash), never the player's save: the card device (phase 2) serves it.
    // (--save starts it from a given .sav instead: a copy, the file itself is never touched. Play serves the player's own save instead, kept by its SaveWriter.)
    PlayHooks* const play = options.play;
    const fs::path scratch_save = paths.local / "run_scratch.sav";
    MachineOptions mo;
    if (!play) mo.save_image = options.save.empty() ? std::vector<u8>(kSaveBytes, 0xFF) : save_load(utf8_path(options.save), true);
    mo.survey = options.survey;
    if (play) {
        mo.save_image = play->save_image;
        mo.present_ring = play->ring;
        mo.rtc_host_clock = play->rtc_host_clock;
        mo.owner_profile = play->owner_profile;
        mo.frame_capture_request = play->frame_capture_request;
        mo.debug_pixel = play->debug_pixel;
        mo.debug_dir = play->debug_dir;
    }
    mo.state_hashes = options.state_hashes;
    mo.snapshot_spec = options.snapshot;
    mo.snapshot_dir = paths.local / "snapshots";
    if (!options.capture.empty()) {
        // A capture is a snapshot of the frame (knowledge/snapshot_format.txt: one format) kept in its own folder, with a summary line for every VBlank (video_system.cpp).
        for (u64 f : parse_frame_list(options.capture, "--capture")) mo.snapshot_spec += (mo.snapshot_spec.empty() ? "" : ",") + std::to_string(f);
        mo.snapshot_dir = paths.local / "captures";
        mo.capture_summary_file = paths.local / "captures" / "summary.tsv";
    }
    mo.report_dir = paths.local / "reports";
    mo.watch_file = paths.knowledge / "hints" / "watch.tsv";
    mo.profile = options.profile;
    mo.video_gpu = options.render || options.check_video || (!options.no_render && !options.reference) || play;
    mo.video_reference = options.reference;
    mo.video_check = options.check_video;
    mo.vk_validation = options.vk_validation;
    mo.eager_capture = options.eager_capture;
    mo.render_scale = options.render_scale;
    mo.screenshot_dir = options.screenshot_dir.empty() ? paths.local / "screenshots" : utf8_path(options.screenshot_dir);
    mo.script_file = options.script;
    if (!options.frame_hashes.empty()) mo.frame_hashes_file = utf8_path(options.frame_hashes);
    mo.ram_dumps = parse_ram_dumps(options.ram_dump, options.frames);
    for (size_t at = 0; at < options.vram_hashes.size();) {
        size_t end = options.vram_hashes.find(',', at);
        if (end == std::string::npos) end = options.vram_hashes.size();
        const std::string token = options.vram_hashes.substr(at, end - at);
        at = end + 1;
        if (token.empty()) continue;
        mo.vram_hash_frames.push_back(option_number<u64>("--vram-hashes", token, 1, ~u64{0}));
    }
    if (options.screenshots == "refs") {   // the frames the reference catalogue wants for this script (its scenes' search windows)
        for (u64 f : reference_windows(paths.knowledge / "references.json", options.script)) mo.screenshot_frames.push_back(f);
    } else {
        for (u64 f : parse_frame_list(options.screenshots, "--screenshots")) mo.screenshot_frames.push_back(f);
    }
    mo.max_frames = options.frames;
    if (!options.touch_trace.empty()) {
        mo.touch_trace_file = utf8_path(options.touch_trace);
        mo.touch_trace_first = 1, mo.touch_trace_last = 1000000;
        if (!options.touch_trace_frames.empty()) {
            const std::string_view range = options.touch_trace_frames;
            const size_t dash = range.find('-');
            if (dash == range.npos) fail_usage("--touch-trace-frames wants A-B");
            mo.touch_trace_first = option_number<u64>("--touch-trace-frames", range.substr(0, dash), 0, ~u64{0});
            mo.touch_trace_last = option_number<u64>("--touch-trace-frames", range.substr(dash + 1), 0, ~u64{0});
            if (mo.touch_trace_first > mo.touch_trace_last) fail_usage("--touch-trace-frames range is reversed");
        }
    }
    {
        using namespace std::chrono;
        const std::string_view t = options.rtc;
        const bool with_time = t.size() == 19;
        if ((t.size() != 10 && !with_time) || t[4] != '-' || t[7] != '-' ||
            (with_time && (t[10] != 'T' || t[13] != ':' || t[16] != ':')) || !t.starts_with("20"))
            fail_usage("--rtc wants YYYY-MM-DD or YYYY-MM-DDTHH:MM:SS between 2000 and 2099");
        auto two = [&](size_t pos) { return option_number<unsigned>("--rtc", t.substr(pos, 2), 0, 99); };
        const year_month_day date{year{2000 + static_cast<int>(two(2))}, month{two(5)}, day{two(8)}};
        const unsigned h = with_time ? two(11) : 0, mi = with_time ? two(14) : 0, s = with_time ? two(17) : 0;
        if (!date.ok() || h >= 24 || mi >= 60 || s >= 60) fail_usage("--rtc invalid date or time '{}'", t);
        mo.rtc_start_seconds = static_cast<u64>((sys_days{date} - sys_days{year{2000}/1/1}).count()) * 86400 + h * 3600 + mi * 60 + s;
    }
    if (!options.frames && !play) mo.max_cycles = 30 * kMasterClockHz;  // no frame target: thirty virtual seconds (play runs until the player quits)
    mo.host_memory_limit = std::min<u64>(1024, options.memory_limit_mb) << 20;
    BootData data;
    std::unique_ptr<Machine> machine_ptr = boot_machine(paths, mo, data);
    rs.machine = machine_ptr.get();
    if (play) {
        machine_ptr->live = play->live;
        machine_ptr->pacer = play->pacer;
        machine_ptr->save_writer = play->save_writer;
    }
    std::println(stderr, "run: booted; {} view mappings in {:.2f} s", machine_ptr->mem.map_calls(), std::chrono::duration<double>(std::chrono::steady_clock::now() - rs.start).count());

    std::vector<SoundLogRecord> sound_records;
    if (!options.sound_log.empty()) {
        sound_records.reserve(1 << 22);
        sound_set_log(*machine_ptr, &sound_records);
    }
    if (!options.mic_wav.empty()) machine_ptr->mic->keep_values(true);
    std::unique_ptr<WavSink> wav;
    if (!options.audio_wav.empty()) {
        wav = std::make_unique<WavSink>(static_cast<u64>(options.frames ? options.frames : 1800) * 548);
        sound_set_sink(*machine_ptr, wav.get());
    }
    // Keep the machine and its sinks alive until all observers have gone away, including on errors.
    struct RunGuard {
        RunState& state;
        std::thread watchdog, sampler;
#ifdef _WIN32
        void* handler = nullptr;
#endif
        explicit RunGuard(RunState& run) : state(run) {}
        void finish() {
            state.finished = true;
            if (watchdog.joinable()) watchdog.join();
            if (sampler.joinable()) sampler.join();
            if (PlayHooks* hooks = state.options.play) {
                state.options.play = nullptr;
                if (hooks->finished) hooks->finished();
                if (hooks->save_writer) hooks->save_writer->poll(*state.machine, true);
            }
        }
        ~RunGuard() {
            finish();
            stop_set_hook(nullptr);
            stop_set_backtrace_provider(nullptr);
            g_run = nullptr;
#ifdef _WIN32
            if (handler) RemoveVectoredExceptionHandler(handler);
            std::lock_guard lock(sample_lock);
            sample_thread = nullptr;
            if (state.emulation_thread) CloseHandle(state.emulation_thread);
#endif
        }
    } guard(rs);
    g_run = &rs;
    stop_set_backtrace_provider(backtrace_of_this_stack);
    stop_set_hook(stop_hook);
#ifdef _WIN32
    guard.handler = AddVectoredExceptionHandler(1, fault_handler);
    if (!guard.handler || !DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &rs.emulation_thread, 0, FALSE, DUPLICATE_SAME_ACCESS))
        fail("cannot install the emulation thread diagnostics (Windows error {})", GetLastError());
    {
        std::lock_guard lock(sample_lock);
        sample_thread = rs.emulation_thread;
    }
#endif
    if (play && play->booted) play->booted(*machine_ptr);
    guard.watchdog = std::thread(watchdog_main, std::ref(rs));
    if (options.profile) guard.sampler = std::thread(profile_main, std::ref(rs));
    const Machine::Exit why = machine_ptr->run();
    guard.finish();
    if (!play) {
        std::error_code ec;
        const bool same_file = !options.save.empty() && fs::equivalent(utf8_path(options.save), scratch_save, ec);
        const fs::path output = same_file ? paths.local / "run_scratch_next.sav" : scratch_save;
        save_write_atomic(output, machine_ptr->card->save);
        result.field("scratch_save", display(output));
    }
    if (!mo.touch_trace_file.empty()) {
        std::string text = "time\tframe\tkind\tchannel\tvalue\tpc\n";
        for (const Machine::TouchTraceRow& r : machine_ptr->touch_trace)
            text += std::format("{}\t{:.3f}\t{}\t{}\t{}\t0x{:08x}\n", r.time, static_cast<double>(r.time) / 560190.0 + 0.0, r.kind == 1 ? "conversion" : "extkeyin", r.kind == 1 ? std::to_string(r.channel) : std::string("-"), r.kind == 1 ? std::format("{}", r.value) : std::format("0x{:04x}", r.value), r.pc);
        write_text(mo.touch_trace_file, text);
    }
    if (!options.sound_log.empty()) {
        machine_ptr->snd->log = nullptr;
        write_sound_log(utf8_path(options.sound_log), sound_records);
    }
    if (!options.mic_wav.empty()) {
        const std::vector<Mic::Reading>& rd = machine_ptr->mic->readings();
        std::vector<s16> out;
        if (!rd.empty()) {
            const u64 first = rd.front().cycle, last = rd.back().cycle;
            const u64 n = static_cast<u64>(static_cast<double>(last - first) / static_cast<double>(Mic::kCyclesPerSecond) * 8000.0) + 1;
            out.assign(n, 0);
            size_t at = 0;
            for (u64 i = 0; i < n; ++i) {
                const u64 t = first + static_cast<u64>(static_cast<double>(i) * static_cast<double>(Mic::kCyclesPerSecond) / 8000.0);
                while (at + 1 < rd.size() && rd[at + 1].cycle <= t) ++at;
                if (t - rd[at].cycle < Mic::kCyclesPerSecond / 1000 * 2) out[i] = static_cast<s16>((static_cast<int>(rd[at].value) - 2048) * 16);   // within 2 ms of a conversion
            }
        }
        write_wav(utf8_path(options.mic_wav), out, 1, 8000);
    }
    if (wav) {
        sound_flush(*machine_ptr);
        write_wav(utf8_path(options.audio_wav), wav->samples(), 2, kWavRate);
    }
    const bool done = why == Machine::Exit::FramesDone;
    const bool powered_off = machine_ptr->powered_off;
    write_report(result, rs, done ? "frames_completed" : powered_off ? "powered_off" : play ? "player_exit" : "virtual_time_limit", nullptr);
    u64 unchecked = 0;
    for (size_t i = 0; i < machine_ptr->overlay_loads.size(); ++i)
        if (i >= machine_ptr->overlay_checked.size() || !machine_ptr->overlay_checked[i]) ++unchecked;
    if (wav) {
        result.key("audio").begin_object().field("file", options.audio_wav).key("analysis").json([&] {
            JsonWriter a;
            audio_analyse(wav->samples(), a);
            return a.text();
        }()).end_object();
    }
    const auto& video = machine_ptr->video->stats;
    const bool ok = (done || (play && (!options.frames || powered_off))) && !options.survey && machine_ptr->frontier.empty() && unchecked == 0 &&
                    !machine_ptr->mirror_canary_violations() && !video.frames_with_problems && !video.mismatches;
    result.field("ok", ok);
    std::println(stderr, "run: {} frames, {:.3f} virtual s, {:.2f} host s{}", machine_ptr->frames, static_cast<double>(machine_ptr->now) / static_cast<double>(kMasterClockHz), machine_ptr->host_seconds,
                 powered_off ? "; the game powered the console off" : "");
    return ok ? 0 : 1;
}


// Play's F10 (DESIGN.txt section 11): the emulation thread's instruction pointer sampled for `seconds` from the calling thread, mapped to guest functions as `run --profile` does.
std::string sample_emulation_thread(double seconds, size_t top, const std::atomic<bool>& abort) {
    JsonWriter json;
    json.begin_object();
#ifdef _WIN32
    HANDLE thread = nullptr;
    {
        std::lock_guard lock(sample_lock);
        if (sample_thread) DuplicateHandle(GetCurrentProcess(), sample_thread, GetCurrentProcess(), &thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    }
    if (!thread) {
        json.field("error", "the game is not running").end_object();
        return json.text();
    }
    const u64 module_base = reinterpret_cast<u64>(GetModuleHandleW(nullptr));
    std::unordered_map<u64, u64> guest, runtime;
    std::map<std::string, u64> foreign;
    u64 total = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < end && !abort.load()) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(200);
        while (std::chrono::steady_clock::now() < until) std::this_thread::yield();
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) break;   // the thread has ended
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        const BOOL captured = GetThreadContext(thread, &context);
        ResumeThread(thread);
        if (captured) {
            ++total;
            DWORD64 image_base = 0;
            PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &image_base, nullptr);
            if (const Symbol* s = symbol_of(context.Rip)) ++guest[(static_cast<u64>(s->cpu) << 32) | s->guest];
            else if (entry && image_base == module_base) ++runtime[entry->BeginAddress];
            else {
                HMODULE module = nullptr;
                wchar_t name[MAX_PATH] = L"?";
                if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(context.Rip), &module)) GetModuleFileNameW(module, name, MAX_PATH);
                std::wstring w(name);
                const size_t slash = w.find_last_of(L"\\/");
                std::string narrow;
                for (size_t i = slash == std::wstring::npos ? 0 : slash + 1; i < w.size(); ++i) narrow += static_cast<char>(w[i] < 128 ? w[i] : '?');
                ++foreign[narrow];
            }
        }
    }
    CloseHandle(thread);
    auto sorted = [&](const auto& map) {
        std::vector<std::pair<u64, u64>> v(map.begin(), map.end());
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
        if (v.size() > top) v.resize(top);
        return v;
    };
    json.field("samples", total).field("interval_us", 200);
    json.key("guest_functions").begin_array();
    for (const auto& [key, n] : sorted(guest))
        json.begin_object().field("cpu", (key >> 32) == 9 ? "arm9" : "arm7").field("function", std::format("0x{:08x}", static_cast<u32>(key))).field("samples", n).field("share", total ? static_cast<double>(n) / static_cast<double>(total) : 0.0).end_object();
    json.end_array();
    json.key("runtime_functions").begin_array();
    for (const auto& [rva, n] : sorted(runtime))
        json.begin_object().field("rva", std::format("0x{:x}", rva)).field("samples", n).field("share", total ? static_cast<double>(n) / static_cast<double>(total) : 0.0).end_object();
    json.end_array();
    json.key("other_modules").begin_object();
    for (const auto& [name, n] : foreign) json.field(name, n);
    json.end_object();
    json.field("note", "runtime_functions are relative to the executable: its map file (build/release/nintendogs.map) names them");
#else
    (void)seconds, (void)top, (void)abort;
    json.field("error", "sampling is implemented on Windows only");
#endif
    json.end_object();
    return json.text();
}
}  // namespace ndogs
