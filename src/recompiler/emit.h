#pragma once
// The C++ emitter (DESIGN.txt section 2): one native function per guest function, built from the
// program map. emit_function.cpp holds the function frame (constant flow, flag liveness, dirty
// register tracking, labels and the assembly of the text), emit_insn.cpp the semantics of every
// instruction, emit_program.cpp the shards, dispatch tables and stubs.
//
// Shape of a generated function:
//
//   // a9 0x02000900 arm
//   u32 a9_02000900(Context& c) {                 // returns the guest address control returns to
//       if (G_UNLIKELY(c.pending)) irq_service(c, 0x02000900u);   // the interrupt safe point of a function entry
//       u32 r0 = c.r[0], r1 = c.r[1], ...;        // the registers the function touches, loaded once
//       bool nf = ..., zf = ..., cf = ..., vf = ..., qf = ...;    // the flags, when it reads or sets any
//   L_02000910:;                                  // a label per branch target
//       r4 = r0 + 4u;                             // an instruction; flags only where later code reads them
//       if (!zf) goto L_02000910;
//       c.r[14] = r14; ...; u32 t = a9_02001000(c);   // before a call: write back what changed
//       r0 = c.r[0]; ...; if (t != 0x02000920u) stop_return_mismatch(...);  // after: reload, check the return address
//       c.r[4] = r4; ...; return r14;             // a return: write back, then leave
//   }
//
// Registers live in locals r0-r14 and flags in nf, zf, cf, vf, qf. A register is written back to
// the context only where it may have changed since the last write-back (forward dataflow), and
// reloaded after a call only where the function reads it. Temporaries inside braces are named a,
// b, t, v, w, s so they cannot clash with a guest register, a flag or the context `c`.

#include <map>
#include <set>
#include <string>
#include <tuple>

#include "recompiler/program.h"

namespace ndogs::emit {

inline constexpr u8 kN = 8, kZ = 4, kC = 2, kV = 1, kQ = 16, kAllFlags = 31;

// An I/O register access the generated code calls directly (cpu, address, width in bytes, store).
using IoStub = std::tuple<int, u32, u8, bool>;

struct Unsupported {
    int image = -1;
    u32 address = 0;
    Mode mode = Mode::arm;
    u32 word = 0;
    std::string why;
};

// A flag a core leaves unpredictable that later code reads (DESIGN.txt section 2).
struct UnpredictableUse {
    int image = -1;
    u32 address = 0;
    std::string what;
};

// A site of the exploration's unresolved queue (or one the emitter's dataflow could not prove) and what the target register is.
struct TransferRecord {
    int image = -1;
    u32 address = 0;
    Mode mode = Mode::arm;
    std::string kind;    // "indirect call", "indirect branch", "unbounded table"
    std::string target;  // the class of the target register's origin
    std::string detail;
};

// A loop whose only exit depends on a status register or on memory the other CPU writes.
struct PollingLoop {
    int image = -1;
    u32 function = 0, head = 0;
    std::vector<u32> back_edges;
    std::string kind;     // vcount, dispstat, timer, ipcsync, ipcfifo, gxstat, card, spi, divsqrt, io, memory
    u32 kind_id = 0;      // the PollKind
    u32 address = 0;      // the polled address (0: computed)
    u32 load = 0;         // the instruction that reads it
    u32 flag_setter = 0, exit_branch = 0;
    bool bounded = false; // a counter also ends it (a timeout)
};

// Counters over the whole generation run.
struct Stats {
    u64 functions = 0;
    u64 instructions = 0;  // instructions emitted: one per instruction of every body
    std::map<std::string, u64> by_image;   // "arm9", "overlays", "arm7" by state: "arm9.arm", ...
    std::map<std::string, u64> ops;        // by operation kind
    u64 direct_calls = 0, tail_calls = 0, internal_branches = 0, back_edges = 0;
    u64 indirect_calls = 0, indirect_tail_calls = 0, constant_indirect = 0, return_point_calls = 0;
    u64 jump_table_switches = 0, jump_table_cases = 0;
    u64 overlay_stub_calls = 0, overlay_stub_tail_calls = 0, overlay_calls_without_candidate = 0;
    struct UnresolvedOverlay {
        u64 calls = 0;
        std::string first_site;
        int image = -1;
        u32 site = 0;
    };
    std::map<u32, UnresolvedOverlay> overlay_targets_without_candidate;  // target (bit 0: Thumb): calls from outside the region no overlay can serve
    u64 returns = 0, exception_returns = 0;
    u64 not_entry_stops = 0, outside_stops = 0, flow_off_end_stops = 0;
    u64 io_constant_sites = 0;           // an access whose address is a proven I/O constant: a direct handler call
    u64 io_checked_sites = 0;            // an access whose base is not proven ordinary memory: an inline range check
    u64 plain_constant_sites = 0;        // a proven constant outside the I/O range: a plain access
    u64 literal_loads_folded = 0;        // a PC-relative load of a word in the image, emitted as an immediate
    u64 block_transfers = 0;
    // Constant accesses to the part of the palette and OAM regions the machine does not mirror (0x05000800-0x05FFFFFF, 0x07000800-0x07FFFFFF):
    // the evidence that the game never reaches those mirrors through an address the generator can prove (knowledge/video_mirror_sites.tsv).
    struct MirrorSite {
        int image = -1;
        u32 site = 0, address = 0;
        bool store = false;
    };
    std::vector<MirrorSite> video_mirror_sites;
    u64 byte_stores_to_video = 0;        // TODO step 3: the bus rules for byte writes to palette, OAM and VRAM
    u64 swi_sites = 0, cp15_sites = 0, cp15_noops = 0, mode_changes = 0, psr_transfers = 0;
    u64 interrupt_checks_entry = 0, interrupt_checks_back_edge = 0;
    u64 flag_defs = 0, flag_defs_computed = 0;   // flag-setting instructions, and those that compute at least one flag
    std::map<std::string, u64> swi_by_number;
    std::map<std::string, u64> cp15_by_op;
    std::vector<Unsupported> unsupported;
    std::vector<UnpredictableUse> unpredictable_uses;
    u64 unpredictable_flag_defs = 0;     // MULS and long multiplies on the ARM7, whose C flag is unpredictable
    std::vector<TransferRecord> transfers;
    std::map<std::string, u64> transfer_classes;  // class -> sites, over every transfer the emitter dispatches at run time
    std::vector<PollingLoop> polling_loops;
    u64 decoder_disagreements = 0;
    std::vector<std::string> decoder_disagreement_examples;
};

struct FunctionOut {
    std::string text;
    std::set<std::string> externs;  // functions the text calls (declared in the shard)
    std::set<IoStub> io_stubs;
    u64 instructions = 0;
};

FunctionOut emit_function(const Program& program, const FnBody& function, Stats& stats);

// The CPU test of one reached instruction (recompile --stage tests, DESIGN.txt section 8): the instruction alone, emitted by the
// same emitter as the game code, as a function called `name` that runs it on the context and returns the guest address
// control continues at (bit 0 set: Thumb): the next instruction, a branch or call target, a return, a loaded or computed PC.
// A call also leaves its return address in R14. Nothing in the text calls another function.
// `synthetic` replaces the instruction the image holds at `address` (a probe of semantics the game may not reach).
FunctionOut emit_instruction_test(const Program& program, int image, u32 address, const Insn* synthetic, const std::string& name, Stats& stats);

// The name of the generated stub that dispatches a call into the overlay region on the resident overlay.
std::string overlay_stub_name(u32 address, Mode mode);
std::string io_stub_name(const IoStub& stub);

}  // namespace ndogs::emit
