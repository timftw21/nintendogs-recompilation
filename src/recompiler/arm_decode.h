#pragma once
// ARM and Thumb decoding for control-flow analysis and constant tracking:
// ARMv5TE for the ARM9 (ARM946E-S) and ARMv4T for the ARM7 (ARM7TDMI). The
// decoder classifies each instruction (how control leaves it, which registers
// it writes, what it loads or stores, its simple data effect) rather than
// naming it: text comes from LLVM (recompiler/disasm.h), an independent
// reference.

#include "common/bytes.h"

namespace ndogs {

enum class Mode : u8 { arm, thumb };
inline std::string_view mode_name(Mode m) { return m == Mode::arm ? "arm" : "thumb"; }

enum class Isa : u8 { v4t, v5te };

// Bit zero encodes the destination state. ARM7 loads into PC retain the current state.
constexpr u32 load_pc_target(Isa isa, Mode mode, u32 value) {
    const bool thumb = isa == Isa::v5te ? (value & 1) != 0 : mode == Mode::thumb;
    return thumb ? value | 1u : value & ~3u;
}

enum class Flow : u8 {
    normal,            // falls through
    branch,            // direct branch to `target`
    call,              // direct call to `target`, then falls through
    indirect_branch,   // target in a register or memory
    indirect_call,     // BLX register, or a lone BL suffix
    ret,               // BX LR, MOV PC, LR, POP {PC}, LDM SP/FP with PC, LDR PC, [SP], #4
    exception_return,  // MOVS PC, LR / SUBS PC, LR, #n / LDM with PC and ^
    swi,               // software interrupt, then falls through
    trap,              // BKPT
    undefined,         // not an instruction on this ISA
};
std::string_view flow_name(Flow f);

// A jump-table shape the analysis can bound.
enum class TableKind : u8 {
    none,
    arm_add_pc,   // ADD PC, PC, Rm, LSL #2: a run of branches after the next instruction
    arm_ldr_pc,   // LDR PC, [PC, Rm, LSL #2]: a table of addresses after the next instruction
    thumb_add_pc, // ADD PC, Rm (Thumb): index arithmetic before it
};

enum class Alu : u8 { none, mov, mvn, add, sub, rsb, and_, orr, eor, bic };
enum class Shift : u8 { lsl, lsr, asr, ror };

inline constexpr u8 kNoReg = 0xFF;

// The simple value an instruction writes to `rd`: rd = rn <op> shift(rm or imm).
struct ValueOp {
    Alu op = Alu::none;
    u8 rd = kNoReg, rn = kNoReg, rm = kNoReg;  // rm == kNoReg: the operand is `imm`
    u32 imm = 0;
    Shift shift = Shift::lsl;
    u8 shift_amount = 0;  // immediate shift of rm (0 = none, except LSR/ASR #32 as encoded)
};

struct MemoryOp {
    bool valid = false;
    bool load = false;
    bool multiple = false;  // LDM/STM/PUSH/POP: `reglist`
    bool pre = true;        // address = base + offset (else address = base)
    bool writeback = false;
    bool sign = false;
    u8 width = 4;           // 1, 2, 4, 8 (LDRD/STRD); per register for multiple
    u8 rn = kNoReg, rm = kNoReg, rt = kNoReg;  // base, register offset, transfer register
    s32 offset = 0;         // immediate offset (signed)
    u16 reglist = 0;
    bool swap = false, up = true;
    Shift shift = Shift::lsl;
    u8 shift_amount = 0;
};

struct Coprocessor {
    bool valid = false;
    bool read = false;  // MRC
    u8 cp = 0, opc1 = 0, crn = 0, crm = 0, opc2 = 0, rt = kNoReg;
    bool transfer = false;  // MCR/MRC (else CDP, LDC or STC)
};

struct Insn {
    u32 address = 0;
    Mode mode = Mode::arm;
    u8 size = 4;            // 2 or 4 (a Thumb BL/BLX pair is 4)
    u32 word = 0;           // ARM word, Thumb halfword, or Thumb pair (first | second << 16)
    u8 cond = 14;           // 14 = always
    Flow flow = Flow::normal;
    u32 target = 0;         // direct branch or call target
    Mode target_mode = Mode::arm;
    bool literal = false;   // loads a PC-relative word (`literal_address`, into memory.rt)
    u32 literal_address = 0;
    u8 literal_width = 4;
    TableKind table = TableKind::none;
    u8 table_index = kNoReg;  // the index register of a jump table
    u16 writes = 0;         // registers written (bit n = Rn)
    bool sets_flags = false;
    bool writes_control = false;  // MSR CPSR_c can switch register banks
    u8 compare_reg = kNoReg;  // CMP Rn, #imm
    u32 compare_imm = 0;
    bool unusual = false;   // valid but not what compilers emit (lone Thumb BL halves, data processing into PC other than MOV, ADD and SUB)
    u32 swi = 0;            // the comment field as the BIOS reads it
    ValueOp value;
    MemoryOp memory;
    Coprocessor coprocessor;
    std::string_view why;   // for undefined: which rule
    bool conditional() const { return cond < 14; }
    u32 literal_start() const { return literal_address & (literal_width >= 4 ? ~3u : ~1u); }
};

// MOV LR, PC or ADD LR, PC, #0 (ARM state): the first half of the ARMv4T indirect call, "MOV LR, PC; BX Rn". The instruction after it is a call through Rn that returns to
// the instruction after that (the second form is what the SDK's ARM7 interrupt dispatcher uses: ADD LR, PC, #0; BX R0, found when a key press made it run a handler).
inline bool links_from_pc(const Insn& i) {
    if (i.mode != Mode::arm) return false;
    if (i.value.op == Alu::mov && i.value.rd == 14 && i.value.rm == 15 && i.value.shift == Shift::lsl && i.value.shift_amount == 0) return true;
    return i.value.op == Alu::add && i.value.rd == 14 && i.value.rn == 15 && i.value.rm == kNoReg && i.value.imm == 0;
}

// Decodes the instruction at `address` from `bytes` (which start at `base`).
// Thumb BL/BLX pairs read the second halfword when it is inside `bytes`.
Insn decode(std::span<const u8> bytes, u32 base, u32 address, Mode mode, Isa isa);

}  // namespace ndogs
