#pragma once
// Inputs of the instruction checks (cpu --unicorn): a deterministic random generator, hard values, and for each reached
// instruction a state and a scratch memory window such that the instruction's memory access lands inside it. Both the
// translated test function and Unicorn start from the same ArchState and window.

#include <array>
#include <string>
#include <vector>

#include "cpu/cpu_state.h"
#include "cpu/insn_tests.h"
#include "recompiler/arm_ops.h"
#include "recompiler/images.h"

namespace ndogs {

// xorshift64*: deterministic inputs.
struct Rng {
    u64 state = 0x9E3779B97F4A7C15ull;
    u64 next() {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        return state * 0x2545F4914F6CDD1Dull;
    }
    u32 word() { return static_cast<u32>(next() >> 32); }
    u32 below(u32 n) { return n == 0 ? 0 : static_cast<u32>((next() >> 32) % n); }
    bool chance(u32 percent) { return below(100) < percent; }
};

// The scratch memory both sides see: a window at a fixed guest address, outside every image and the I/O range.
inline constexpr u32 kWindowBase = 0x0A000000, kWindowSize = 0x1000;
// The code around an instruction both sides hold a copy of (literal pools and stores into code are compared too).
inline constexpr u32 kCodeSpan = 0x3000;

// A reached instruction, decoded for the checks.
struct TestDesc {
    const InsnTest* test = nullptr;
    int image = -1;
    Insn insn;
    Op op;
    u32 cpu = 9;
    bool thumb = false;
    u32 code_base = 0;       // first byte of the code span (page aligned, one page below the instruction's page)
    bool memory = false;     // the instruction accesses memory through a base register
    bool stores = false;
    bool full = false;       // every bank is compared: the instruction can change the mode or touch other banks
    bool privileged = false; // the instruction needs a mode with an SPSR
    u64 seed = 0;
    std::string text;        // LLVM's text, for the report
};

// Decodes the test's instruction from its image. Returns false when it cannot be decoded.
bool describe_test(const ImageSet& images, const InsnTest& test, TestDesc& out);
int find_image(const ImageSet& images, u32 cpu, int overlay, u32 address);

struct Case {
    ArchState in;
    std::array<u8, kWindowSize> window;
};

// Fills a case. Returns false when the instruction's memory access cannot be placed in the window.
bool make_case(Rng& rng, const TestDesc& d, Case& k);

u32 random_word(Rng& rng);  // hard values and random bits

// Whether the case generator may give the instruction an unaligned address: where the reference's behaviour on one can be
// reconstructed from the documented one (cpu_exceptions.h), and nothing else about the instruction makes that ambiguous.
bool may_misalign(const Op& op);
// The effective address of a single transfer (rn != 15) for a state, and a condition code's value for a CPSR.
u32 effective_address(const Op& op, const ArchState& s);
bool condition_passes(u32 cond, u32 cpsr);

// Register access in an ArchState by number, as the running mode sees it.
u32 arch_reg(const ArchState& s, u32 n);
void arch_set_reg(ArchState& s, u32 n, u32 value);

}  // namespace ndogs
