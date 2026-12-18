#include "recompiler/arm_ops.h"

namespace ndogs {

namespace {

constexpr u32 bits(u32 w, int hi, int lo) { return (w >> lo) & ((1u << (hi - lo + 1)) - 1); }
constexpr bool bit(u32 w, int n) { return (w >> n) & 1; }
constexpr s32 sign_extend(u32 value, int width) { return static_cast<s32>(value << (32 - width)) >> (32 - width); }
constexpr u16 reg_bit(u32 r) { return static_cast<u16>(1u << r); }

Op undefined_op(Op op, std::string_view why) {
    op.kind = Kind::undefined;
    op.why = why;
    return op;
}

// Immediate shift fields as an instruction encodes them: LSR and ASR #0 mean #32, ROR #0 means RRX.
void immediate_shift(Op& op, u32 type, u32 amount) {
    op.shift = static_cast<Shift>(type);
    op.shift_amount = static_cast<u8>(amount);
    if (amount == 0 && op.shift != Shift::lsl) {
        if (op.shift == Shift::ror) op.rrx = true;
        else op.shift_amount = 32;
    }
}

Op decode_arm_op(Op op, u32 w) {
    op.size = 4;
    op.word = w;
    op.cond = static_cast<u8>(w >> 28);
    op.pc = op.pc_base = op.address + 8;

    if (op.cond == 15) {
        if (op.isa == Isa::v4t) return undefined_op(op, "condition 0xF on ARMv4T");
        if ((w & 0x0E000000) == 0x0A000000) {  // BLX immediate
            op.cond = 14;
            op.kind = Kind::bl;
            op.target = op.pc + static_cast<u32>(sign_extend(bits(w, 23, 0), 24) << 2) + (bit(w, 24) << 1);
            op.target_mode = Mode::thumb;
            return op;
        }
        if ((w & 0x0D70F000) == 0x0550F000) {  // PLD
            op.cond = 14;
            op.kind = Kind::pld;
            return op;
        }
        return undefined_op(op, "unconditional space");
    }

    const u32 rn = bits(w, 19, 16), rd = bits(w, 15, 12), rm = bits(w, 3, 0);
    switch (bits(w, 27, 25)) {
        case 0b000: {
            if ((w & 0x0FFFFFF0) == 0x012FFF10) {
                op.kind = Kind::bx;
                op.rm = static_cast<u8>(rm);
                return op;
            }
            if ((w & 0x0FFFFFF0) == 0x012FFF30) {
                if (op.isa == Isa::v4t) return undefined_op(op, "BLX register on ARMv4T");
                op.kind = Kind::blx_reg;
                op.rm = static_cast<u8>(rm);
                return op;
            }
            if ((w & 0x0FFF0FF0) == 0x016F0F10) {
                if (op.isa == Isa::v4t) return undefined_op(op, "CLZ on ARMv4T");
                op.kind = Kind::clz;
                op.rd = static_cast<u8>(rd);
                op.rm = static_cast<u8>(rm);
                return op;
            }
            if ((w & 0x0FF000F0) == 0x01200070) {
                if (op.isa == Isa::v4t) return undefined_op(op, "BKPT on ARMv4T");
                op.kind = Kind::bkpt;
                return op;
            }
            if ((w & 0x0F900FF0) == 0x01000050) {  // QADD, QSUB, QDADD, QDSUB
                if (op.isa == Isa::v4t) return undefined_op(op, "saturating arithmetic on ARMv4T");
                op.kind = Kind::qarith;
                op.opcode = static_cast<u8>(bits(w, 22, 21));  // 0 QADD, 1 QSUB, 2 QDADD, 3 QDSUB
                op.rd = static_cast<u8>(rd);
                op.rn = static_cast<u8>(rn);
                op.rm = static_cast<u8>(rm);
                return op;
            }
            if ((w & 0x0F900090) == 0x01000080) {  // halfword multiplies
                if (op.isa == Isa::v4t) return undefined_op(op, "halfword multiply on ARMv4T");
                const u32 sub = bits(w, 22, 21);
                op.x = bit(w, 5);
                op.y = bit(w, 6);
                op.rm = static_cast<u8>(rm);
                op.rs = static_cast<u8>(bits(w, 11, 8));
                if (sub == 0) {  // SMLAxy
                    op.kind = Kind::smulxy;
                    op.accumulate = true;
                    op.rd = static_cast<u8>(rn);  // the encoding puts the destination at bits 19:16
                    op.rn = static_cast<u8>(rd);  // and the accumulator at 15:12
                } else if (sub == 1) {  // SMLAWy (x = 0) and SMULWy (x = 1)
                    op.kind = Kind::smulwy;
                    op.accumulate = !bit(w, 5);
                    op.rd = static_cast<u8>(rn);
                    op.rn = static_cast<u8>(rd);
                } else if (sub == 2) {  // SMLALxy
                    op.kind = Kind::smlalxy;
                    op.rdhi = static_cast<u8>(rn);
                    op.rdlo = static_cast<u8>(rd);
                } else {  // SMULxy
                    op.kind = Kind::smulxy;
                    op.accumulate = false;
                    op.rd = static_cast<u8>(rn);
                }
                return op;
            }
            if ((w & 0x0FBF0FFF) == 0x010F0000) {  // MRS
                op.kind = Kind::mrs;
                op.rd = static_cast<u8>(rd);
                op.spsr = bit(w, 22);
                return op;
            }
            if ((w & 0x0FB0FFF0) == 0x0120F000) {  // MSR register
                op.kind = Kind::msr;
                op.spsr = bit(w, 22);
                op.mask = static_cast<u8>(bits(w, 19, 16));
                op.rm = static_cast<u8>(rm);
                return op;
            }
            if ((w & 0x0F0000F0) == 0x00000090) {  // multiplies
                const u32 sub = bits(w, 23, 21);
                op.s = bit(w, 20);
                op.rm = static_cast<u8>(rm);
                op.rs = static_cast<u8>(bits(w, 11, 8));
                if (sub <= 1) {
                    op.kind = Kind::mul;
                    op.accumulate = sub == 1;
                    op.rd = static_cast<u8>(rn);  // destination at 19:16
                    op.rn = static_cast<u8>(rd);  // accumulator at 15:12
                } else if (sub >= 4) {
                    op.kind = Kind::mull;
                    op.signed_mul = sub >= 6;
                    op.accumulate = (sub & 1) != 0;
                    op.rdhi = static_cast<u8>(rn);
                    op.rdlo = static_cast<u8>(rd);
                } else {
                    return undefined_op(op, "multiply opcode");
                }
                return op;
            }
            if ((w & 0x0FB00FF0) == 0x01000090) {  // SWP, SWPB
                op.kind = Kind::swp;
                op.width = bit(w, 22) ? 1 : 4;
                op.rd = static_cast<u8>(rd);
                op.rn = static_cast<u8>(rn);
                op.rm = static_cast<u8>(rm);
                return op;
            }
            if ((w & 0x0E000090) == 0x00000090) {  // LDRH, STRH, LDRSB, LDRSH, LDRD, STRD
                const u32 sh = bits(w, 6, 5);
                if (sh == 0) return undefined_op(op, "extra load/store space");
                op.kind = Kind::ldst;
                op.rd = static_cast<u8>(rd);
                op.rn = static_cast<u8>(rn);
                op.pre = bit(w, 24);
                op.up = bit(w, 23);
                op.writeback = !op.pre || bit(w, 21);
                if (bit(w, 22)) {
                    op.imm = bits(w, 11, 8) << 4 | rm;
                } else {
                    op.offset_register = true;
                    op.rm = static_cast<u8>(rm);
                }
                if (bit(w, 20)) {
                    op.load = true;
                    op.width = sh == 2 ? 1 : 2;
                    op.sign = sh != 1;
                } else if (sh == 1) {
                    op.width = 2;
                } else {
                    if (op.isa == Isa::v4t) return undefined_op(op, "LDRD/STRD on ARMv4T");
                    if (rd & 1) return undefined_op(op, "LDRD/STRD with an odd register");
                    op.width = 8;
                    op.load = sh == 2;
                }
                return op;
            }
            [[fallthrough]];
        }
        case 0b001: {
            if ((w & 0x0FB0F000) == 0x0320F000) {  // MSR immediate
                op.kind = Kind::msr;
                op.spsr = bit(w, 22);
                op.mask = static_cast<u8>(bits(w, 19, 16));
                op.imm_operand = true;
                op.imm = std::rotr(bits(w, 7, 0), static_cast<int>(bits(w, 11, 8) * 2));
                return op;
            }
            if ((w & 0x0FB00000) == 0x03000000) return undefined_op(op, "MOVW/MOVT space on ARMv5");
            const u32 opcode = bits(w, 24, 21);
            const bool s = bit(w, 20);
            if (opcode >= 8 && opcode <= 11 && !s) return undefined_op(op, "miscellaneous space");
            op.kind = Kind::dp;
            op.opcode = static_cast<u8>(opcode);
            op.s = s;
            op.rn = static_cast<u8>(rn);
            op.rd = static_cast<u8>(rd);
            if (bit(w, 25)) {
                const u32 rot = bits(w, 11, 8) * 2;
                op.imm_operand = true;
                op.imm = std::rotr(bits(w, 7, 0), static_cast<int>(rot));
                op.imm_rotated = rot != 0;
                return op;
            }
            op.rm = static_cast<u8>(rm);
            op.shift = static_cast<Shift>(bits(w, 6, 5));
            if (bit(w, 4)) {
                op.reg_shift = true;
                op.rs = static_cast<u8>(bits(w, 11, 8));
                op.pc = op.address + 12;  // a read of R15 through a register shift sees PC + 12
            } else {
                immediate_shift(op, bits(w, 6, 5), bits(w, 11, 7));
            }
            return op;
        }
        case 0b010:
        case 0b011: {
            if (bits(w, 27, 25) == 0b011 && bit(w, 4)) return undefined_op(op, "media space on ARMv5");
            op.kind = Kind::ldst;
            op.load = bit(w, 20);
            op.width = bit(w, 22) ? 1 : 4;
            op.rn = static_cast<u8>(rn);
            op.rd = static_cast<u8>(rd);
            op.pre = bit(w, 24);
            op.up = bit(w, 23);
            op.writeback = !op.pre || bit(w, 21);
            if (bits(w, 27, 25) == 0b010) {
                op.imm = bits(w, 11, 0);
            } else {
                op.offset_register = true;
                op.rm = static_cast<u8>(rm);
                immediate_shift(op, bits(w, 6, 5), bits(w, 11, 7));
            }
            return op;
        }
        case 0b100: {
            op.kind = Kind::ldm;
            op.load = bit(w, 20);
            op.rn = static_cast<u8>(rn);
            op.reglist = static_cast<u16>(bits(w, 15, 0));
            op.writeback = bit(w, 21);
            op.pre = bit(w, 24);
            op.up = bit(w, 23);
            op.s_bit = bit(w, 22);
            if (op.reglist == 0) return undefined_op(op, "empty register list");
            return op;
        }
        case 0b101:
            op.kind = bit(w, 24) ? Kind::bl : Kind::b;
            op.target = op.pc + static_cast<u32>(sign_extend(bits(w, 23, 0), 24) << 2);
            op.target_mode = Mode::arm;
            return op;
        case 0b110:  // LDC, STC
            op.kind = Kind::cop;
            op.cp = static_cast<u8>(bits(w, 11, 8));
            op.crn = static_cast<u8>(rd);
            op.rn = static_cast<u8>(rn);
            return op;
        default:  // 0b111
            if (bit(w, 24)) {
                op.kind = Kind::swi;
                op.comment = bits(w, 23, 0);
                op.swi_number = bits(w, 23, 16);  // the BIOS reads the comment's top byte in ARM state
                return op;
            }
            op.kind = Kind::cop;
            op.cp = static_cast<u8>(bits(w, 11, 8));
            op.crn = static_cast<u8>(rn);
            op.crm = static_cast<u8>(rm);
            op.opc2 = static_cast<u8>(bits(w, 7, 5));
            if (bit(w, 4)) {
                op.cop_transfer = true;
                op.cop_read = bit(w, 20);
                op.opc1 = static_cast<u8>(bits(w, 23, 21));
                op.rd = static_cast<u8>(rd);
            } else {
                op.opc1 = static_cast<u8>(bits(w, 23, 20));
            }
            return op;
    }
}

// A Thumb data-processing instruction as its ARM equivalent.
Op thumb_dp(Op op, u8 opcode, u8 rd, u8 rn, bool s) {
    op.kind = Kind::dp;
    op.opcode = opcode;
    op.rd = rd;
    op.rn = rn;
    op.s = s;
    return op;
}

Op thumb_immediate(Op op, u8 opcode, u8 rd, u8 rn, u32 imm, bool s) {
    op = thumb_dp(op, opcode, rd, rn, s);
    op.imm_operand = true;
    op.imm = imm;
    return op;
}

Op thumb_register(Op op, u8 opcode, u8 rd, u8 rn, u8 rm, bool s) {
    op = thumb_dp(op, opcode, rd, rn, s);
    op.rm = rm;
    return op;
}

Op decode_thumb_op(Op op, u32 hw, u32 second) {
    op.size = 2;
    op.word = hw;
    op.pc = op.address + 4;
    op.pc_base = op.pc & ~3u;
    const u8 lo = static_cast<u8>(hw & 7), mid = static_cast<u8>(bits(hw, 5, 3));

    switch (hw >> 11) {
        case 0b00000:
        case 0b00001:
        case 0b00010: {  // LSL, LSR, ASR immediate
            op = thumb_register(op, kMov, lo, 0, mid, true);
            op.shift = static_cast<Shift>(hw >> 11);
            op.shift_amount = static_cast<u8>(bits(hw, 10, 6));
            if (op.shift_amount == 0 && op.shift != Shift::lsl) op.shift_amount = 32;
            return op;
        }
        case 0b00011:  // ADD, SUB register or 3-bit immediate
            if (bit(hw, 10)) return thumb_immediate(op, bit(hw, 9) ? kSub : kAdd, lo, mid, bits(hw, 8, 6), true);
            return thumb_register(op, bit(hw, 9) ? kSub : kAdd, lo, mid, static_cast<u8>(bits(hw, 8, 6)), true);
        case 0b00100:
        case 0b00101:
        case 0b00110:
        case 0b00111: {  // MOV, CMP, ADD, SUB 8-bit immediate
            const u8 rd = static_cast<u8>(bits(hw, 10, 8));
            const u32 imm = bits(hw, 7, 0);
            static constexpr u8 kOps[4] = {kMov, kCmp, kAdd, kSub};
            return thumb_immediate(op, kOps[bits(hw, 12, 11)], rd, rd, imm, true);
        }
        case 0b01000: {
            if (!bit(hw, 10)) {  // ALU operations
                const u32 sub = bits(hw, 9, 6);
                switch (sub) {
                    case 0: return thumb_register(op, kAnd, lo, lo, mid, true);
                    case 1: return thumb_register(op, kEor, lo, lo, mid, true);
                    case 2:
                    case 3:
                    case 4:
                    case 7: {  // LSL, LSR, ASR, ROR by register: MOVS Rd, Rd, <shift> Rs
                        op = thumb_register(op, kMov, lo, 0, lo, true);
                        op.shift = sub == 2 ? Shift::lsl : sub == 3 ? Shift::lsr : sub == 4 ? Shift::asr : Shift::ror;
                        op.reg_shift = true;
                        op.rs = mid;
                        return op;
                    }
                    case 5: return thumb_register(op, kAdc, lo, lo, mid, true);
                    case 6: return thumb_register(op, kSbc, lo, lo, mid, true);
                    case 8: return thumb_register(op, kTst, 0, lo, mid, true);
                    case 9: return thumb_immediate(op, kRsb, lo, mid, 0, true);  // NEG
                    case 10: return thumb_register(op, kCmp, 0, lo, mid, true);
                    case 11: return thumb_register(op, kCmn, 0, lo, mid, true);
                    case 12: return thumb_register(op, kOrr, lo, lo, mid, true);
                    case 13:  // MUL Rd, Rm: Rd = Rm * Rd
                        op.kind = Kind::mul;
                        op.rd = lo;
                        op.rm = mid;
                        op.rs = lo;
                        op.s = true;
                        return op;
                    case 14: return thumb_register(op, kBic, lo, lo, mid, true);
                    default: return thumb_register(op, kMvn, lo, 0, mid, true);
                }
            }
            const u32 sub = bits(hw, 9, 8);
            const u8 rd = static_cast<u8>(lo | (bit(hw, 7) << 3)), rm = static_cast<u8>(bits(hw, 6, 3));
            if (sub == 3) {  // BX, BLX
                if (bit(hw, 7)) {
                    if (op.isa == Isa::v4t) return undefined_op(op, "BLX register on ARMv4T");
                    op.kind = Kind::blx_reg;
                } else {
                    op.kind = Kind::bx;
                }
                op.rm = rm;
                return op;
            }
            if (sub == 0) return thumb_register(op, kAdd, rd, rd, rm, false);
            if (sub == 1) return thumb_register(op, kCmp, 0, rd, rm, true);
            return thumb_register(op, kMov, rd, 0, rm, false);
        }
        case 0b01001: {  // LDR Rd, [PC, #imm]
            op.kind = Kind::ldst;
            op.load = true;
            op.rd = static_cast<u8>(bits(hw, 10, 8));
            op.rn = 15;
            op.imm = bits(hw, 7, 0) * 4;
            return op;
        }
        case 0b01010:
        case 0b01011: {  // register offset
            static constexpr u8 kWidth[8] = {4, 2, 1, 1, 4, 2, 1, 2};
            const u32 sub = bits(hw, 11, 9);
            op.kind = Kind::ldst;
            op.load = sub >= 3;
            op.sign = sub == 3 || sub == 7;
            op.width = kWidth[sub];
            op.rn = mid;
            op.rm = static_cast<u8>(bits(hw, 8, 6));
            op.rd = lo;
            op.offset_register = true;
            return op;
        }
        case 0b01100:
        case 0b01101:
        case 0b01110:
        case 0b01111: {  // LDR/STR word or byte, immediate offset
            const bool byte = bit(hw, 12);
            op.kind = Kind::ldst;
            op.load = bit(hw, 11);
            op.width = byte ? 1 : 4;
            op.rn = mid;
            op.rd = lo;
            op.imm = bits(hw, 10, 6) * (byte ? 1 : 4);
            return op;
        }
        case 0b10000:
        case 0b10001:  // LDRH/STRH immediate
            op.kind = Kind::ldst;
            op.load = bit(hw, 11);
            op.width = 2;
            op.rn = mid;
            op.rd = lo;
            op.imm = bits(hw, 10, 6) * 2;
            return op;
        case 0b10010:
        case 0b10011:  // SP-relative
            op.kind = Kind::ldst;
            op.load = bit(hw, 11);
            op.rn = 13;
            op.rd = static_cast<u8>(bits(hw, 10, 8));
            op.imm = bits(hw, 7, 0) * 4;
            return op;
        case 0b10100:
        case 0b10101: {  // ADD Rd, PC/SP, #imm
            const u8 rd = static_cast<u8>(bits(hw, 10, 8));
            const u32 imm = bits(hw, 7, 0) * 4;
            if (bit(hw, 11)) return thumb_immediate(op, kAdd, rd, 13, imm, false);
            return thumb_immediate(op, kMov, rd, 0, op.pc_base + imm, false);
        }
        case 0b10110:
        case 0b10111: {  // miscellaneous
            const u32 sub = bits(hw, 11, 8);
            if (sub == 0) return thumb_immediate(op, bit(hw, 7) ? kSub : kAdd, 13, 13, bits(hw, 6, 0) * 4, false);
            if (sub == 0b0100 || sub == 0b0101) {  // PUSH = STMDB SP!
                const u16 list = static_cast<u16>(bits(hw, 7, 0) | (bit(hw, 8) << 14));
                if (!list) return undefined_op(op, "empty PUSH");
                op.kind = Kind::ldm;
                op.rn = 13;
                op.reglist = list;
                op.pre = true;
                op.up = false;
                op.writeback = true;
                return op;
            }
            if (sub == 0b1100 || sub == 0b1101) {  // POP = LDMIA SP!
                const u16 list = static_cast<u16>(bits(hw, 7, 0) | (bit(hw, 8) << 15));
                if (!list) return undefined_op(op, "empty POP");
                op.kind = Kind::ldm;
                op.load = true;
                op.rn = 13;
                op.reglist = list;
                op.pre = false;
                op.up = true;
                op.writeback = true;
                return op;
            }
            if (sub == 0b1110) {
                if (op.isa == Isa::v4t) return undefined_op(op, "BKPT on ARMv4T");
                op.kind = Kind::bkpt;
                return op;
            }
            return undefined_op(op, "Thumb miscellaneous space");
        }
        case 0b11000:
        case 0b11001: {  // STMIA, LDMIA
            const u16 list = static_cast<u16>(bits(hw, 7, 0));
            if (!list) return undefined_op(op, "empty LDMIA/STMIA");
            op.kind = Kind::ldm;
            op.load = bit(hw, 11);
            op.rn = static_cast<u8>(bits(hw, 10, 8));
            op.reglist = list;
            op.pre = false;
            op.up = true;
            op.writeback = true;
            return op;
        }
        case 0b11010:
        case 0b11011: {
            const u32 cond = bits(hw, 11, 8);
            if (cond == 14) return undefined_op(op, "Thumb condition 0xE");
            if (cond == 15) {
                op.kind = Kind::swi;
                op.comment = bits(hw, 7, 0);
                op.swi_number = op.comment;
                return op;
            }
            op.kind = Kind::b;
            op.cond = static_cast<u8>(cond);
            op.target = op.pc + static_cast<u32>(sign_extend(bits(hw, 7, 0), 8) << 1);
            op.target_mode = Mode::thumb;
            return op;
        }
        case 0b11100:
            op.kind = Kind::b;
            op.target = op.pc + static_cast<u32>(sign_extend(bits(hw, 10, 0), 11) << 1);
            op.target_mode = Mode::thumb;
            return op;
        case 0b11110: {  // BL / BLX prefix, with its suffix in `second` when the pair is whole
            const s32 high = sign_extend(bits(hw, 10, 0), 11) << 12;
            if (op.size == 2 && second != 0xFFFFFFFFu) {
                const u32 low = bits(second, 10, 0) << 1;
                if ((second >> 11) == 0b11111) {
                    op.size = 4;
                    op.word = hw | second << 16;
                    op.kind = Kind::bl;
                    op.target = op.pc + static_cast<u32>(high) + low;
                    op.target_mode = Mode::thumb;
                    return op;
                }
                if ((second >> 11) == 0b11101) {
                    op.size = 4;
                    op.word = hw | second << 16;
                    if (op.isa == Isa::v4t) return undefined_op(op, "BLX immediate on ARMv4T");
                    if (second & 1) return undefined_op(op, "BLX immediate with an odd offset");
                    op.kind = Kind::bl;
                    op.target = (op.pc + static_cast<u32>(high) + low) & ~3u;
                    op.target_mode = Mode::arm;
                    return op;
                }
            }
            op.kind = Kind::lone_half;
            return op;
        }
        default:  // 0b11111, 0b11101: a lone BL or BLX suffix
            op.kind = Kind::lone_half;
            return op;
    }
}

}  // namespace

Op decode_op(const Insn& insn, Isa isa) {
    Op op;
    op.mode = insn.mode;
    op.isa = isa;
    op.address = insn.address;
    if (insn.flow == Flow::undefined) {
        op.size = insn.size;
        op.word = insn.word;
        op.cond = insn.cond;
        op.kind = Kind::undefined;
        op.why = insn.why;
        return op;
    }
    if (insn.mode == Mode::arm) return decode_arm_op(op, insn.word);
    // A Thumb BL/BLX pair arrives as one instruction of four bytes: its second half is in the upper half-word.
    const u32 hw = insn.word & 0xFFFF;
    const u32 second = insn.size == 4 ? insn.word >> 16 : 0xFFFFFFFFu;
    return decode_thumb_op(op, hw, second);
}

// ---------------------------------------------------------------------------------------------

namespace {

// The registers an operation writes, as the emitter understands it.
u16 written_regs(const Op& op) {
    switch (op.kind) {
        case Kind::dp:
            return (op.opcode >= kTst && op.opcode <= kCmn) ? 0 : reg_bit(op.rd);
        case Kind::mul:
        case Kind::smulxy:
        case Kind::smulwy:
        case Kind::qarith:
        case Kind::swp:
        case Kind::clz:
        case Kind::mrs:
            return reg_bit(op.rd);
        case Kind::mull:
        case Kind::smlalxy:
            return static_cast<u16>(reg_bit(op.rdhi) | reg_bit(op.rdlo));
        case Kind::ldst: {
            u16 w = 0;
            if (op.load) {
                w = reg_bit(op.rd);
                if (op.width == 8) w |= reg_bit(op.rd + 1);
            }
            if (op.writeback) w |= reg_bit(op.rn);
            return w;
        }
        case Kind::ldm: {
            u16 w = op.load ? op.reglist : 0;
            if (op.writeback) w |= reg_bit(op.rn);
            return w;
        }
        case Kind::bl:
        case Kind::blx_reg:
            return reg_bit(14);
        case Kind::cop:
            if (op.cp == 15 && op.cop_transfer) return op.cop_read && op.rd != 15 ? reg_bit(op.rd) : 0;
            return op.cop_transfer ? 0 : 0;
        default:
            return 0;
    }
}

}  // namespace

std::string check_agreement(const Insn& insn, const Op& op) {
    if ((insn.flow == Flow::undefined) != (op.kind == Kind::undefined)) return "undefined";
    if (op.kind == Kind::undefined) return {};
    if (op.size != insn.size) return "size";
    if (op.cond != insn.cond) return "condition";
    if (op.kind == Kind::lone_half) return {};
    if (op.kind != Kind::cop) {  // LDC/STC writeback is classified by arm_decode only
        const u16 mine = written_regs(op);
        if (mine != insn.writes) return std::format("writes 0x{:04x} against 0x{:04x}", mine, insn.writes);
    }
    switch (op.kind) {
        case Kind::b:
            if (insn.flow != Flow::branch || insn.target != op.target || insn.target_mode != op.target_mode) return "branch target";
            break;
        case Kind::bl:
            if (insn.flow != Flow::call || insn.target != op.target || insn.target_mode != op.target_mode) return "call target";
            break;
        case Kind::swi:
            if (insn.flow != Flow::swi || insn.swi != op.swi_number) return "swi";
            break;
        case Kind::bkpt:
            if (insn.flow != Flow::trap) return "trap";
            break;
        case Kind::bx:
            if (insn.flow != Flow::ret && insn.flow != Flow::indirect_branch && insn.flow != Flow::indirect_call && insn.flow != Flow::branch) return "bx flow";
            break;
        case Kind::blx_reg:
            if (insn.flow != Flow::indirect_call) return "blx flow";
            break;
        case Kind::ldst:
            if (!insn.memory.valid || insn.memory.load != op.load || insn.memory.width != op.width || insn.memory.rn != op.rn || insn.memory.rt != op.rd) return "single transfer";
            if (insn.memory.writeback != op.writeback || insn.memory.pre != op.pre || insn.memory.sign != op.sign) return "addressing mode or sign";
            if (op.offset_register != (insn.memory.rm != kNoReg)) return "offset register";
            if (op.offset_register) {
                if (insn.memory.rm != op.rm || insn.memory.up != op.up || insn.memory.shift != op.shift ||
                    insn.memory.shift_amount != op.shift_amount || op.rrx != (op.shift == Shift::ror && op.shift_amount == 0)) return "register offset";
            } else if (static_cast<u32>(insn.memory.offset) != (op.up ? op.imm : -op.imm)) return "immediate offset";
            if (insn.literal && (insn.literal_width != op.width || insn.literal_address != op.pc_base + (op.up ? op.imm : -op.imm))) return "literal";
            break;
        case Kind::ldm:
            if (!insn.memory.valid || !insn.memory.multiple || insn.memory.load != op.load || insn.memory.rn != op.rn || insn.memory.reglist != op.reglist) return "block transfer";
            if (insn.memory.pre != op.pre || insn.memory.writeback != op.writeback ||
                insn.memory.offset != (op.up ? (op.pre ? 4 : 0) : (op.pre ? 0 : 4) - 4 * std::popcount(op.reglist))) return "block start or writeback";
            break;
        case Kind::swp:
            if (!insn.memory.swap || insn.memory.rn != op.rn || insn.memory.rt != op.rd || insn.memory.width != op.width) return "swap";
            break;
        case Kind::cop:
            if (!insn.coprocessor.valid || insn.coprocessor.cp != op.cp) return "coprocessor";
            if (insn.coprocessor.transfer != op.cop_transfer || insn.coprocessor.crn != op.crn) return "coprocessor form";
            if (op.cop_transfer && (insn.coprocessor.read != op.cop_read || insn.coprocessor.rt != op.rd ||
                insn.coprocessor.crm != op.crm || insn.coprocessor.opc1 != op.opc1 || insn.coprocessor.opc2 != op.opc2 ||
                insn.sets_flags != (op.cop_read && op.rd == 15))) return "coprocessor transfer";
            break;
        case Kind::msr:
            if (insn.writes_control != (!op.spsr && (op.mask & 1))) return "status register control";
            if (insn.sets_flags != (!op.spsr && (op.mask & 8))) return "status register flags";
            break;
        case Kind::dp:
            if (insn.sets_flags != op.s) return "flag setting";
            if (insn.compare_reg != kNoReg && (op.opcode != kCmp || !op.imm_operand || op.rn != insn.compare_reg || op.imm != insn.compare_imm)) return "immediate comparison";
            break;
        default:
            break;
    }
    return {};
}

}  // namespace ndogs
