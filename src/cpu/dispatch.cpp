#include "cpu/dispatch.h"

#include <algorithm>

#include "cpu/layout.h"
#include "cpu/stop.h"

namespace ndogs {

u32 g_resident_overlay = kNoOverlay;

namespace {
const GuestTables* g_tables = nullptr;

bool g_trace = false;
constexpr u32 kTraceSlots = 8192;  // open addressing; a full table drops new targets (counted in g_trace_dropped)
DispatchTrace g_trace_table[kTraceSlots];
u64 g_trace_dropped = 0;

bool in_overlay(const GuestTables& t, u32 address) {
    return (address & ~1u) >= t.overlay_base && (address & ~1u) < t.overlay_end;
}

void trace_note(Cpu cpu, u32 target, u32 site) {
    const u32 cpu_index = cpu == Cpu::arm7 ? 7 : 9;
    const u32 overlay = cpu == Cpu::arm9 && g_tables && in_overlay(*g_tables, target) ? resident_overlay() : kNoOverlay;
    u32 slot = ((target * 2654435761u) ^ cpu_index ^ (overlay * 0x85ebca6bu)) & (kTraceSlots - 1);
    for (u32 probe = 0; probe < 64; ++probe, slot = (slot + 1) & (kTraceSlots - 1)) {
        DispatchTrace& t = g_trace_table[slot];
        if (t.count == 0) {
            t = {cpu_index, target, site, overlay, 1};
            return;
        }
        if (t.cpu == cpu_index && t.target == target && t.overlay == overlay) {
            ++t.count;
            return;
        }
    }
    ++g_trace_dropped;
}
}  // namespace

void dispatch_trace_enable() {
    std::fill_n(g_trace_table, kTraceSlots, DispatchTrace{});
    g_trace_dropped = 0;
    g_trace = true;
}
u64 dispatch_trace_dropped() { return g_trace_dropped; }

std::vector<DispatchTrace> dispatch_trace_collect() {
    std::vector<DispatchTrace> out;
    for (const DispatchTrace& t : g_trace_table)
        if (t.count) out.push_back(t);
    std::sort(out.begin(), out.end(), [](const DispatchTrace& a, const DispatchTrace& b) {
        if (a.cpu != b.cpu) return a.cpu > b.cpu;
        return a.target != b.target ? a.target < b.target : a.overlay < b.overlay;
    });
    return out;
}

void tables_install(const GuestTables* tables) {
    g_tables = tables;
    set_resident_overlay(kNoOverlay);
    g_trace = false;
}
const GuestTables* tables_installed() { return g_tables; }

GuestFn dispatch_lookup(const DispatchTable& table, u32 address) {
    if (!table.count) return nullptr;
    const DispatchEntry* begin = table.entries;
    const DispatchEntry* end = begin + table.count;
    const DispatchEntry* it = std::lower_bound(begin, end, address, [](const DispatchEntry& e, u32 v) { return e.address < v; });
    return it != end && it->address == address ? it->fn : nullptr;
}

GuestFn dispatch_find(Cpu cpu, u32 address) {
    const GuestTables* t = g_tables;
    if (!t) return nullptr;
    if (cpu == Cpu::arm7) return dispatch_lookup(t->arm7, address);
    if (in_overlay(*t, address)) {
        const u32 overlay = g_resident_overlay;
        return overlay < layout::kOverlayCount ? dispatch_lookup(t->overlays[overlay], address) : nullptr;
    }
    return dispatch_lookup(t->arm9, address);
}

int overlay_select(const s8* candidates, u32 resident) {
    for (const s8* c = candidates; *c >= 0; ++c)
        if (static_cast<u32>(*c) == resident) return *c;
    return -1;
}

u32 dispatch_call(Context& c, u32 target, u32 site) {
    if (g_trace) trace_note(c.cpu == 7 ? Cpu::arm7 : Cpu::arm9, target, site);
    const GuestFn fn = dispatch_find(c.cpu == 7 ? Cpu::arm7 : Cpu::arm9, target);
    if (!fn) guest_stop(c, StopReason::DispatchMiss, site, target, target == 0 ? "call to address 0" : nullptr);
    return fn(c);
}

u32 dispatch_jump(Context& c) {
    const u32 target = c.jump_target;
    if (g_trace) trace_note(c.cpu == 7 ? Cpu::arm7 : Cpu::arm9, target, c.jump_site);
    const GuestFn fn = dispatch_find(c.cpu == 7 ? Cpu::arm7 : Cpu::arm9, target);
    if (!fn) guest_stop(c, StopReason::DispatchMiss, c.jump_site, target, target == 0 ? "jump to address 0" : nullptr);
    [[clang::musttail]] return fn(c);
}

std::string_view guest_image_at(Cpu cpu, u32 address) {
    const GuestTables* t = g_tables;
    if (!t) return {};
    const int want = cpu == Cpu::arm7 ? 7 : 9;
    for (u32 i = 0; i < t->image_count; ++i) {
        const GuestImageInfo& im = t->images[i];
        if (im.cpu != want || address < im.base || address - im.base >= im.size) continue;
        if (im.overlay >= 0 && static_cast<u32>(im.overlay) != g_resident_overlay) continue;
        return im.name;
    }
    return {};
}

}  // namespace ndogs
