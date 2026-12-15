#pragma once
// The emitter's view of an instruction: every operand of an ARM or Thumb instruction decoded into
// one structure, with Thumb mapped onto the equivalent ARM operation (a Thumb ALU instruction is a
// data-processing operation that sets flags, PUSH is STMDB SP!, and so on). The classification the
// analysis uses (flow, targets, registers written) stays in arm_decode.h; this decoder is
// independent of it, and `check_agreement` compares the two on every reached instruction.

#include "recompiler/arm_decode.h"

namespace ndogs {

enum class Kind : u8 {
    dp,         // data processing: AND, EOR, SUB, RSB, ADD, ADC, SBC, RSC, TST, TEQ, CMP, CMN, ORR, MOV, BIC, MVN
    mul,        // MUL, MLA
    mull,       // UMULL, UMLAL, SMULL, SMLAL
    smulxy,     // SMLAxy, SMULxy
    smulwy,     // SMLAWy, SMULWy
    smlalxy,    // SMLALxy
    qarith,     // QADD, QSUB, QDADD, QDSUB
    clz,
    ldst,       // LDR, STR, LDRB, STRB, LDRH, STRH, LDRSB, LDRSH, LDRD, STRD
    ldm,        // LDM, STM, PUSH, POP
    swp,        // SWP, SWPB
    b,          // direct branch
    bl,         // direct call (BL, BLX immediate: `target_mode` tells which)
    bx,         // BX Rm
    blx_reg,    // BLX Rm
    mrs,
    msr,
    swi,
    bkpt,
    cop,        // MCR, MRC, CDP, LDC, STC
    pld,        // preload hint
    lone_half,  // a Thumb BL/BLX prefix or suffix without its other half
    undefined,
};

// Data-processing opcodes, in encoding order.
enum DpOp : u8 { kAnd, kEor, kSub, kRsb, kAdd, kAdc, kSbc, kRsc, kTst, kTeq, kCmp, kCmn, kOrr, kMov, kBic, kMvn };

struct Op {
    Kind kind = Kind::undefined;
    u8 cond = 14;
    Mode mode = Mode::arm;
    Isa isa = Isa::v5te;
    u32 address = 0;
    u8 size = 4;
    u32 word = 0;
    u32 pc = 0;          // the value a read of R15 gives: address + 8 (ARM) or + 4 (Thumb)
    u32 pc_base = 0;     // the PC as a load's base: Thumb aligns it down to a word

    u8 rd = 0, rn = 0, rm = 0, rs = 0;  // the registers the encoding names
    u8 rdhi = 0, rdlo = 0;              // long multiplies
    bool s = false;                     // sets flags

    // The second operand of data processing, and the offset of a single transfer.
    bool imm_operand = false;  // an immediate (`imm`)
    u32 imm = 0;
    bool imm_rotated = false;  // data-processing immediate with a nonzero rotate: carry-out is bit 31 of `imm`
    Shift shift = Shift::lsl;
    u8 shift_amount = 0;       // immediate shift amount; LSR and ASR #0 are already 32; 0 with `rrx` set is RRX
    bool rrx = false;
    bool reg_shift = false;    // the amount is the bottom byte of Rs

    u8 opcode = 0;             // DpOp for dp; the multiply, DSP or QADD sub-operation otherwise

    // single and block transfers
    bool load = false;
    u8 width = 4;              // bytes: 1, 2, 4, 8 (LDRD/STRD)
    bool sign = false;
    bool pre = true, up = true, writeback = false;
    bool offset_register = false;  // single transfer: the offset is Rm (shifted) rather than `imm`
    u16 reglist = 0;
    bool s_bit = false;        // LDM/STM with the S bit (user registers, or CPSR := SPSR with PC)

    // multiplies and DSP
    bool accumulate = false;
    bool signed_mul = false;
    bool x = false, y = false;  // which halves

    // PSR transfers
    bool spsr = false;
    u8 mask = 0;               // MSR field mask: bit 0 c, 1 x, 2 s, 3 f

    // SWI and coprocessors
    u32 swi_number = 0, comment = 0;
    u8 cp = 0, opc1 = 0, crn = 0, crm = 0, opc2 = 0;
    bool cop_read = false, cop_transfer = false;

    // direct branches
    u32 target = 0;
    Mode target_mode = Mode::arm;

    std::string_view why;  // for undefined
};

Op decode_op(const Insn& insn, Isa isa);

// The classification of arm_decode.h and the operands above must agree on every instruction (which
// registers it writes, its flow, targets and memory operation). Returns a description of the first
// disagreement, or an empty string.
std::string check_agreement(const Insn& insn, const Op& op);

}  // namespace ndogs
