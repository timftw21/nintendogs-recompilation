#pragma once
// Guest address to host function (DESIGN.txt sections 2 and 9): the tables of the generated code.
//
// Direct calls and branches are native C++ calls. Indirect ones (BX and BLX by register, LDR and
// MOV PC that are not returns) go through a generated table of verified targets keyed by CPU,
// overlay and address: every function entry is a target, and a miss stops the run naming the
// address. An address carries bit 0 set for a Thumb entry.
//
// The ARM9's overlays all load at 0x0215A0C0, so a function there is identified by the resident
// overlay and its address. The resident overlay is a variable the generated code reads and the SDK's
// overlay loader, once bound (step 3), writes. A call from outside the region goes through a
// generated stub that switches on it among the overlays that define the target, and stops when
// the resident one is not among them.

#include "cpu/context.h"
#include "cpu/layout.h"

#ifndef NDOGS_MODULE
#include <string>
#include <vector>

#include "install/rom.h"
#endif

namespace ndogs {

struct DispatchEntry {
    u32 address;  // guest address, bit 0 set for Thumb
    GuestFn fn;
};

// A run of entries sorted by address.
struct DispatchTable {
    const DispatchEntry* entries;
    u32 count;
};

// A program image the generated tables describe (for stop reports and the CPU checks).
struct GuestImageInfo {
    const char* name;  // "arm9.static", "arm9.overlay_03", "arm7.wram", ...
    int cpu;           // 9 or 7
    int overlay;       // overlay number, or -1
    u32 base, size;
};

struct GuestTables {
    DispatchTable arm9;                       // ARM9 static, ITCM and anything outside the overlay region
    DispatchTable overlays[layout::kOverlayCount];
    DispatchTable arm7;
    const GuestImageInfo* images;
    u32 image_count;
    u32 overlay_base, overlay_end;            // the shared region [overlay_base, overlay_end)
    // The translated bodies of the functions the machine binds (knowledge/hints/bindings.tsv, kind wrap): the dispatch tables hold the bindings, these
    // the code under them, so that a host address in a body maps to its guest function (guest backtraces). Sorted by address.
    DispatchTable bound_bodies_arm9;
    DispatchTable bound_bodies_arm7;
    // SHA-256 of the C++ the emitter wrote for every function, in order (recompiler/emit_program.h). The CPU tests carry the same (cpu/insn_tests.h): when the
    // two differ, they test another emitter than the one that wrote the game. Empty in tables written before it existed.
    const char* emitted = "";
};

// Defined by the generated tables.cpp (the ndogs_guest library, or the game module), not by the runtime.
const GuestTables& guest_tables();

#ifndef NDOGS_MODULE
void tables_install(const GuestTables* tables);
const GuestTables* tables_installed();  // null until tables_install ran

#endif

// The overlay whose code occupies the shared region, or -1 (written by the overlay loader, step 3).
inline constexpr u32 kNoOverlay = 0xFFFFFFFFu;
extern NDOGS_API u32 g_resident_overlay;
inline u32 resident_overlay() { return g_resident_overlay; }
inline void set_resident_overlay(u32 overlay) { g_resident_overlay = overlay; }

// The function entry at `address` in a sorted table (binary search), or null.
NDOGS_API GuestFn dispatch_lookup(const DispatchTable& table, u32 address);

#ifndef NDOGS_MODULE
// The host function for a guest address on `cpu`, or null. On the ARM9 an address inside the
// overlay region is looked up in the resident overlay's table.
GuestFn dispatch_find(Cpu cpu, u32 address);
#endif

// The overlays among `candidates` (a list of overlay numbers terminated by -1) that is resident, or -1.
NDOGS_API int overlay_select(const s8* candidates, u32 resident);

// BLX / BX through a register: a call looks the target up and runs it, and the target's returned
// address is the caller's to check. `site` is the guest address of the calling instruction. A null
// or unknown target stops the run (DispatchMiss).
NDOGS_API u32 dispatch_call(Context& c, u32 target, u32 site);
// An indirect tail call: reads Context::jump_target and jump_site and tail-calls the target.
NDOGS_API u32 dispatch_jump(Context& c);

#ifndef NDOGS_MODULE

// What a diagnostic run records about the indirect calls and branches that were dispatched at run time (knowledge/transfer_classes.tsv lists the sites):
// each distinct (CPU, overlay, target) with the first calling site and a count. Off until dispatch_trace_enable; the table is preallocated.
struct DispatchTrace {
    u32 cpu = 0, target = 0, site = 0, overlay = kNoOverlay;
    u64 count = 0;
};
void dispatch_trace_enable();
u64 dispatch_trace_dropped();  // targets that did not fit the table
std::vector<DispatchTrace> dispatch_trace_collect();

// Names the program image holding `address` for `cpu` ("" when unknown or no tables are installed).
std::string_view guest_image_at(Cpu cpu, u32 address);
#endif

}  // namespace ndogs
