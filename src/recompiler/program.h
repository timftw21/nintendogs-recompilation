#pragma once
// The program map the emitter works from: every function body (the instructions reachable from an
// entry without crossing another entry), the jump tables and return points the exploration proved, the
// overlay references, and the names of the generated functions. Built from the Explored result the
// census already computes (nothing is decoded or explored again).

#include <map>
#include <unordered_map>

#include "recompiler/arm_ops.h"
#include "recompiler/explore.h"

namespace ndogs {

// One native function per guest function.
struct FnBody {
    int image = -1;
    u32 entry = 0;
    Mode mode = Mode::arm;
    Source source = Source::entry;
    std::vector<u32> addresses;  // the body's instructions, sorted
    bool contains(u32 address) const { return std::binary_search(addresses.begin(), addresses.end(), address); }
};

struct TableInfo {
    TableKind kind = TableKind::none;
    u32 entries = 0;
};

// Where a direct call or branch lands.
struct Resolved {
    enum class Kind : u8 {
        function,         // a translated function (image, address)
        overlay_stub,     // the overlay region from outside: a generated stub switches on the resident overlay
        not_entry,        // a target inside an image that is not a function entry in that state
        outside,          // a target in no image (the BIOS, unmapped memory)
    } kind = Kind::outside;
    int image = -1;
    u32 address = 0;           // the target without the Thumb bit
    Mode mode = Mode::arm;
    std::vector<int> overlays; // overlay_stub: the overlays that define the target
    std::string note;
};

// How a native binding takes part in a guest function (knowledge/hints/bindings.tsv, DESIGN.txt sections 2 and 3).
enum class BindKind : u8 {
    none,
    wrap,    // the translated body runs under its own name and the binding calls it: bind_<tag>_<address>(Context&, GuestFn translated)
    native,  // the binding replaces the body: bind_<tag>_<address>(Context&)
};

struct Program {
    const ImageSet* set = nullptr;
    std::map<std::pair<int, u32>, BindKind> bindings;  // (CPU 9 or 7, function address) -> how it is bound
    // knowledge/hints/outer_frame_returns.tsv: (CPU 9 or 7, address of an indirect call) -> the callee the row lists. Only these call sites may unwind (cpu/runtime.h unwind_return);
    // every other call that comes back to the wrong address stops.
    std::map<std::pair<int, u32>, u32> outer_returns;
    // The bound functions whose binding can wait (the data key `waits` of a bindings.tsv row) -> the guest word whose change it waits for, or 0 for a time: a loop that
    // calls one is served (recompiler/spins.h).
    std::map<std::pair<int, u32>, u32> waits;
    BindKind binding(int cpu, u32 address) const {
        const auto it = bindings.find({cpu, address});
        return it == bindings.end() ? BindKind::none : it->second;
    }
    const Explored* x = nullptr;
    std::vector<FnBody> functions;                      // sorted by (image, entry)
    std::unordered_map<u64, u32> index;                 // key(image, entry) -> position in `functions`
    std::vector<std::unordered_map<u32, TableInfo>> tables;  // per image, by the address of the branching instruction
    std::vector<std::unordered_map<u32, u32>> return_points; // per image: site -> the address its callee returns to (bit 0: Thumb)

    // Statistics of the construction.
    u64 body_instructions = 0;     // instructions counted once per function that holds them
    u64 unique_instructions = 0;   // distinct instructions covered by at least one body
    u64 shared_instructions = 0;   // distinct instructions held by two or more bodies
    u64 orphan_instructions = 0;   // explored instructions no body holds
    std::vector<std::pair<int, u32>> orphans;  // (image, address) of the first few

    static u64 key(int image, u32 address) { return (static_cast<u64>(image) << 32) | address; }
    const FnBody* find(int image, u32 address) const {
        const auto it = index.find(key(image, address));
        return it == index.end() ? nullptr : &functions[it->second];
    }

    // The tag of an image's functions: a9 (static and ITCM), a9o07 (overlay 7), a7.
    std::string tag(int image) const;
    std::string function_name(int image, u32 address) const { return std::format("{}_{:08x}", tag(image), address); }
    // The image-qualified part of a shard file name.
    std::string shard_tag(int image) const;

    // Where a direct transfer from code in `from_image` to `address` (without the Thumb bit) in `mode` lands.
    Resolved resolve(int from_image, u32 address, Mode mode) const;

    // The word at `address` as code in `from_image` reads it (any image of the CPU), if inside an image.
    std::optional<u32> word_at(int from_image, u32 address) const;

    // The addresses control can reach from `insn` inside its image: fall-through, branch targets,
    // jump-table entries, the literal of an LDR PC, and the return point of a call with an explicit
    // return address. `falls` is whether the next instruction is reached.
    struct Successors {
        std::vector<u32> targets;
        bool falls = false;
    };
    Successors successors(int image, const Insn& insn) const;
};

Program build_program(const ImageSet& set, const Explored& x);

}  // namespace ndogs
