#pragma once
// Where Unicorn's QEMU model differs from the real cores (knowledge/hints/cpu_reference_exceptions.tsv). Each exception has an id
// that names a row of that file and applies only to the cases the row describes. A case under an exception does not take
// Unicorn's word: the reference runs on an equivalent input the model handles as the hardware does (an aligned address, an
// instruction without the unsupported writeback) and what GBATEK documents for the difference is applied to its result, so the
// translated code is still checked against the documented behaviour, never tuned to Unicorn where the documentation says otherwise.

#include <string>
#include <vector>

#include "cpu/cpu_cases.h"
#include "cpu/cpu_guard.h"

namespace ndogs {

// What the reference runs, and what to do with its result.
struct ReferencePlan {
    const char* id = nullptr;       // the exception this case follows (null: the reference runs as it is)
    ArchState input;                // the state the reference starts from
    u32 word = 0;                   // the instruction word it executes
    bool word_changed = false;
    int rd = -1, rotate = 0;        // after the run: rotate this register right by `rotate` bits (an unaligned load's rotation)
    int signed_byte_rd = -1;        // or load it with the sign-extended byte at `byte_address` (ARM7 LDRSH at an odd address)
    u32 byte_address = 0;
    int base = -1;                  // after the run: add `delta` to this register (writeback of an unaligned base) ...
    u32 delta = 0;
    bool set_base = false;          // ... or set it to `new_base` (a writeback the model does not do)
    u32 new_base = 0;
    u32 run_offset = 0;             // the reference runs the instruction this many bytes further on (PC reads see that much more)
    struct Patch {
        u32 address = 0, value = 0, bytes = 0;
    } patch;                        // after the run: store `value` (`bytes` of it) at the address in the reference's memory
    bool patched = false;
};

void plan_reference(const TestDesc& d, const Case& k, ReferencePlan& plan);
void finish_reference(const TestDesc& d, const Case& k, const ReferencePlan& plan, ArchState& reference, u8* reference_window);

// The state a core ends in where Unicorn cannot run the instruction at all and its documented effect is nothing (a CP15 cache
// operation: the translated code emits none, host memory is coherent). Returns the exception's id or null.
const char* reference_without_oracle(const TestDesc& d, const Case& k, ArchState& reference);

// Everything a rule may look at once both sides have run.
struct ReferenceCase {
    const TestDesc& desc;
    const Case& input;
    const ArchState& reference;
    const ArchState& actual;
    const GuardOutcome& outcome;
    std::vector<std::string>& differences;
};

// Clears the differences of a case a rule explains. Returns the id of the rule, or null.
const char* apply_reference_exceptions(ReferenceCase& c);

// The ids this build knows, for the check that the hand-written file and the code agree.
const std::vector<std::string>& reference_exception_ids();

}  // namespace ndogs
