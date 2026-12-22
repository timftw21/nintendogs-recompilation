#pragma once
// The generated CPU test tables (nintendogs-tool recompile --stage all, or tests, writes them to data/local/generated_tests/, and the
// ndogs_guest_tests library defines guest_test_tables()). nintendogs-tool cpu --unicorn and --unicorn-functions run them against Unicorn.

#include <cstddef>

#include "cpu/context.h"

namespace ndogs {

// One reached instruction as a test function. The harness decodes `word` again for its operands.
struct InsnTest {
    u32 address;    // where the instruction sits in its image: Unicorn executes it there, and PC reads see this address
    u32 word;       // an ARM word, a Thumb halfword, or a Thumb BL/BLX pair (first | second << 16); a probe's differs from the image's
    u16 form;       // index into GuestTestTables::forms
    u8 cpu;         // 9 or 7
    u8 thumb;       // 1: Thumb state
    s16 overlay;    // the overlay the instruction belongs to, or -1
    u8 size;        // 2 or 4 bytes
    u8 runtime;     // 1: the instruction calls the runtime (a SWI, a CP15 operation): checked against the documented effect, not against Unicorn
    GuestFn run;    // the translated instruction: runs it on the context and returns the guest address control continues at (bit 0: Thumb)
};

// An operand form of reached code, as knowledge/instruction_forms.tsv writes it, for one CPU and state.
struct FormInfo {
    const char* text;    // "ldr r, [r, #]"
    u8 cpu;              // 9 or 7
    u8 thumb;            // 1: Thumb state
    u32 reached;         // how many reached instructions have the form
    u32 tests;           // test functions of the form (0 when `reason` says why not)
    const char* reason;  // why no test runs against Unicorn ("" when tests exist)
    u8 probe;            // 1: not a form of reached code but a probe of semantics the game may not reach (reached is 0)
};

// A function whose body needs no I/O, SWI, CP15 or indirect transfer and whose calls all lead to such functions.
struct FunctionTest {
    u32 address;       // the entry, without the Thumb bit
    u8 cpu;            // 9 or 7
    u8 thumb;
    s16 overlay;       // the overlay it belongs to, or -1
    u32 instructions;  // instructions of its body
    u8 model_differs;  // 1: it holds an instruction Unicorn's model runs differently from the core (knowledge/hints/cpu_reference_exceptions.tsv): not comparable
};

struct GuestTestTables {
    const InsnTest* insns;          // grouped by form, forms in table order
    size_t insn_count;
    const FormInfo* forms;
    size_t form_count;
    const FunctionTest* functions;  // by CPU, overlay and address
    size_t function_count;
    const char* emitted = "";       // as GuestTables::emitted: the emitter these tests come from
};

// Defined by the generated tables.cpp (the ndogs_guest_tests library).
const GuestTestTables& guest_test_tables();

}  // namespace ndogs
