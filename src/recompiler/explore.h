#pragma once
// Bounded code discovery over the extracted images, for the census (step 1)
// and as the seed of the recompiler's function maps (step 2).
//
// Reachability starts from the hardware-defined entries (both CPUs' entry
// points and autoload hooks) and the overlays' static-initialiser tables, and
// follows direct branches and calls, PC-relative literal branches, jump tables
// bounded by a compare, and registers whose value a block-local constant pass
// proves (LDR =x; BX Rx). Function pointers found in literal pools and data
// count only when their target starts with a push of LR and decodes cleanly.
// The same constant pass resolves the I/O registers each load and store
// reaches. Nothing here executes guest code.

#include <functional>
#include <map>
#include <set>

#include "recompiler/arm_decode.h"
#include "recompiler/images.h"

namespace ndogs {

enum class Source : u8 { entry, autoload_hook, sinit, call, tail, literal_branch, register_target, jump_table, irq_handler, pointer, gap };
std::string_view source_name(Source s);

struct FunctionEntry {
    int image = -1;
    u32 address = 0;
    Mode mode = Mode::arm;
    Source source = Source::entry;
    int from_image = -1;
    u32 from = 0;
};

struct IoAccess {
    int image = -1;
    u32 site = 0;
    Mode mode = Mode::arm;
    u32 address = 0;
    bool load = false;
    u8 width = 4;
    bool exact = true;  // false: the base is known but the offset is a register
};

struct Site {
    int image = -1;
    u32 address = 0;
    Mode mode = Mode::arm;
    std::string note;
    u32 value = 0;
};

struct Explored {
    std::vector<std::map<u32, Insn>> code;  // per image, by address
    std::vector<std::vector<u8>> marks;     // per image, per halfword: 0 none, 1 ARM, 2 Thumb, 3 literal, 4 table
    std::vector<FunctionEntry> functions;
    std::vector<IoAccess> io;
    std::vector<Site> unresolved;      // indirect branches and calls with no proven target
    std::vector<Site> undefined;       // reached words that are not instructions
    std::vector<Site> conflicts;       // bytes reached both as ARM and Thumb, or as code and data
    std::vector<Site> outside;         // targets in no image (value: the target)
    std::vector<Site> overlay_calls;   // targets in the overlay region from outside it
    std::map<u32, std::vector<int>> overlay_candidates;  // target incl. Thumb bit -> overlays with a matching entry after exploration
    std::vector<Site> irq_handlers;    // constants stored to an IRQ vector (value: the handler)
    std::vector<Site> tables;          // resolved jump tables (value: entries)
    std::vector<Site> table_shapes;    // tables bounded by a shape other than a compare: "range" or "unrolled run" (value: entries)
    std::vector<Site> return_points;   // register transfers whose LR is a proven constant other than the next instruction: the callee returns to `value`
    std::vector<Site> rejected_pointers;  // pointer candidates that failed validation
    int rounds = 0;
};

// Whether the bytes at `start` (ARM state, in a run of unreached bytes) are a function the exploration missed: they decode
// without an undefined word, every path ends in a return or a branch to a known entry, calls go to known entries, literal
// loads read bytes inside an image, nothing runs into marked bytes, and conditional instructions stay a minority (data that
// decodes as code is conditional about as often as not). `marks` is Explored::marks; `is_entry(image, address)` says whether
// a function starts there. `reason` names the first failed rule. With `shares_tails` a branch into the middle of known code is allowed: the C library's float routines
// end in each other's code, which data that happens to decode does too, so gap_scan asks for it only with a function already found on the path.
struct GapVerdict {
    bool ok = false;
    std::string reason;
    u32 instructions = 0, conditional = 0;
    u32 last = 0;     // the highest address of the run
    u32 missing = 0;  // the call or branch target in the same image that made it fail for being no known function (0: none)
};
using IsEntry = std::function<bool(int image, u32 address)>;
GapVerdict judge_gap_code(const ImageSet& set, const std::vector<std::vector<u8>>& marks, const IsEntry& is_entry, int image, u32 start, bool shares_tails = false);

struct Entries {
    std::vector<std::tuple<Cpu, Source, u32>> list;  // from data/local/rom/entries.tsv
};
Entries load_entries(const fs::path& local);

Explored explore(const ImageSet& images, const Entries& entries);

}  // namespace ndogs
