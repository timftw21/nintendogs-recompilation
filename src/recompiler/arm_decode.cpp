#include "recompiler/arm_decode.h"

namespace ndogs {

namespace {

constexpr u32 bits(u32 w, int hi, int lo) { return (w >> lo) & ((1u << (hi - lo + 1)) - 1); }
constexpr bool bit(u32 w, int n) { return (w >> n) & 1; }
constexpr s32 sign_extend(u32 value, int width) { return static_cast<s32>(value << (32 - width)) >> (32 - width); }
constexpr u16 reg(u32 r) { return static_cast<u16>(1u << r); }

Insn undefined(Insn i, std::string_view why) {
    i.flow = Flow::undefined;
    i.why = why;
    i.writes = 0;
    i.literal = false;
    i.sets_flags = false;
    i.value = {};
    i.memory = {};
    return i;
}

// Data processing operand 2 into `value` (imm or shifted register).
void operand2(u32 w, ValueOp& v, bool& reg_shift) {
    reg_shift = false;
    if (bit(w, 25)) {
        const u32 rot = bits(w, 11, 8) * 2;
        v.imm = std::rotr(bits(w, 7, 0), static_cast<int>(rot));
        v.rm = kNoReg;
        return;
    }
    v.rm = static_cast<u8>(bits(w, 3, 0));
    v.shift = static_cast<Shift>(bits(w, 6, 5));
    if (bit(w, 4)) {
        reg_shift = true;  // shift by register: not a simple value
        return;
    }
    v.shift_amount = static_cast<u8>(bits(w, 11, 7));
    if (v.shift_amount == 0 && v.shift != Shift::lsl) {
        if (v.shift == Shift::ror) reg_shift = true;  // RRX: needs the carry
        else v.shift_amount = 32;                       // LSR/ASR #32
    }
}

Insn decode_arm(u32 w, Insn i, Isa isa) {
    i.size = 4;
    i.word = w;
    i.cond = static_cast<u8>(w >> 28);
    const u32 pc = i.address + 8;

    if (i.cond == 15) {
        if (isa == Isa::v4t) return undefined(i, "condition 0xF on ARMv4T");
        if ((w & 0x0E000000) == 0x0A000000) {  // BLX immediate
            i.cond = 14;
            i.flow = Flow::call;
            i.target = pc + static_cast<u32>(sign_extend(bits(w, 23, 0), 24) << 2) + (bit(w, 24) << 1);
            i.target_mode = Mode::thumb;
            i.writes = reg(14);
            return i;
        }
        if ((w & 0x0D70F000) == 0x0550F000 && !(bit(w, 25) && bit(w, 4))) {  // PLD
            i.cond = 14;
            return i;
        }
        return undefined(i, "unconditional space");
    }

    const u32 rn = bits(w, 19, 16), rd = bits(w, 15, 12), rm = bits(w, 3, 0);
    switch (bits(w, 27, 25)) {
        case 0b000: {
            if ((w & 0x0FFFFFF0) == 0x012FFF10) {  // BX
                if (rm == 14) i.flow = Flow::ret;
                else if (rm == 15) {
                    i.flow = Flow::branch;
                    i.target = pc;
                    i.target_mode = Mode::arm;
                } else {
                    i.flow = Flow::indirect_branch;
                    i.table_index = static_cast<u8>(rm);
                }
                return i;
            }
            if ((w & 0x0FFFFFF0) == 0x012FFF30) {  // BLX register
                if (isa == Isa::v4t) return undefined(i, "BLX register on ARMv4T");
                i.flow = Flow::indirect_call;
                i.table_index = static_cast<u8>(rm);
                i.writes = reg(14);
                return i;
            }
            if ((w & 0x0FFF0FF0) == 0x016F0F10) {  // CLZ
                if (isa == Isa::v4t) return undefined(i, "CLZ on ARMv4T");
                i.writes = reg(rd);
                return i;
            }
            if ((w & 0x0FF000F0) == 0x01200070) {  // BKPT
                if (isa == Isa::v4t) return undefined(i, "BKPT on ARMv4T");
                if (i.conditional()) return undefined(i, "conditional BKPT");
                i.flow = Flow::trap;
                return i;
            }
            if ((w & 0x0F900FF0) == 0x01000050) {  // QADD, QSUB, QDADD, QDSUB
                if (isa == Isa::v4t) return undefined(i, "saturating arithmetic on ARMv4T");
                i.writes = reg(rd);
                return i;
            }
            if ((w & 0x0F900090) == 0x01000080) {  // SMLAxy, SMLAWy, SMULWy, SMLALxy, SMULxy
                if (isa == Isa::v4t) return undefined(i, "halfword multiply on ARMv4T");
                i.writes = bits(w, 22, 21) == 2 ? static_cast<u16>(reg(rn) | reg(rd)) : reg(rn);
                return i;
            }
            if ((w & 0x0FBF0FFF) == 0x010F0000) {  // MRS
                i.writes = reg(rd);
                return i;
            }
            if ((w & 0x0FB0FFF0) == 0x0120F000) {  // MSR register
                i.writes_control = !bit(w, 22) && bit(w, 16);
                i.sets_flags = !bit(w, 22) && bit(w, 19);
                return i;
            }
            if ((w & 0x0F0000F0) == 0x00000090) {          // multiplies
                const u32 op = bits(w, 23, 21);
                i.sets_flags = bit(w, 20);
                if (op <= 1) i.writes = reg(rn);
                else if (op >= 4) i.writes = static_cast<u16>(reg(rn) | reg(rd));
                else return undefined(i, "multiply opcode");
                return i;
            }
            if ((w & 0x0FB00FF0) == 0x01000090) {  // SWP, SWPB
                if (rn == 15 || rm == 15) return undefined(i, "SWP with PC");
                i.writes = reg(rd);
                i.memory = {.valid = true, .load = true, .width = static_cast<u8>(bit(w, 22) ? 1 : 4), .rn = static_cast<u8>(rn), .rt = static_cast<u8>(rd)};
                i.memory.swap = true;
                return i;
            }
            if ((w & 0x0E000090) == 0x00000090) {  // LDRH, STRH, LDRSB, LDRSH, LDRD, STRD
                const u32 sh = bits(w, 6, 5);
                if (sh == 0) return undefined(i, "extra load/store space");
                const bool l = bit(w, 20);
                MemoryOp& m = i.memory;
                m.valid = true;
                m.rn = static_cast<u8>(rn);
                m.rt = static_cast<u8>(rd);
                m.pre = bit(w, 24);
                m.writeback = !m.pre || bit(w, 21);
                const bool up = m.up = bit(w, 23);
                if (m.writeback && rn == 15) return undefined(i, "writeback to PC");
                if (!bit(w, 22) && (bits(w, 11, 8) || rm == 15)) return undefined(i, "invalid extra transfer offset");
                if (bit(w, 22)) m.offset = static_cast<s32>(bits(w, 11, 8) << 4 | rm) * (up ? 1 : -1);
                else m.rm = static_cast<u8>(rm);
                if (l) {
                    m.load = true;
                    m.width = sh == 1 ? 2 : sh == 2 ? 1 : 2;
                    m.sign = sh != 1;
                    i.writes = reg(rd);
                } else if (sh == 1) {
                    m.width = 2;
                } else {
                    if (isa == Isa::v4t) return undefined(i, "LDRD/STRD on ARMv4T");
                    if (rd & 1) return undefined(i, "LDRD/STRD with an odd register");
                    if (rd == 14) return undefined(i, "LDRD/STRD with PC");
                    m.width = 8;
                    m.load = sh == 2;
                    if (m.load) i.writes = static_cast<u16>(reg(rd) | reg(rd + 1));
                }
                if (m.writeback) i.writes |= reg(rn);
                if (m.load && rn == 15 && m.pre && m.rm == kNoReg) {
                    i.literal = true;
                    i.literal_address = pc + static_cast<u32>(m.offset);
                    i.literal_width = m.width;
                }
                // Only a word load (LDR) or a block transfer is a branch: a halfword, signed or doubleword load into PC is UNPREDICTABLE.
                if ((i.writes & reg(15)) && m.load) return undefined(i, "a halfword, signed or doubleword load into PC");
                return i;
            }
            [[fallthrough]];
        }
        case 0b001: {
            if ((w & 0x0FB0F000) == 0x0320F000) {  // MSR immediate
                i.writes_control = !bit(w, 22) && bit(w, 16);
                i.sets_flags = !bit(w, 22) && bit(w, 19);
                return i;
            }
            if ((w & 0x0FB00000) == 0x03000000) return undefined(i, "MOVW/MOVT space on ARMv5");
            const u32 opcode = bits(w, 24, 21);
            const bool s = bit(w, 20);
            if (opcode >= 8 && opcode <= 11 && !s) return undefined(i, "miscellaneous space");
            i.sets_flags = s;
            ValueOp v;
            bool reg_shift = false;
            operand2(w, v, reg_shift);
            if (opcode >= 8 && opcode <= 11) {  // TST, TEQ, CMP, CMN
                if (opcode == 10 && v.rm == kNoReg) {
                    i.compare_reg = static_cast<u8>(rn);
                    i.compare_imm = v.imm;
                }
                return i;
            }
            static constexpr Alu kAlu[16] = {Alu::and_, Alu::eor, Alu::sub, Alu::rsb, Alu::add, Alu::none, Alu::none, Alu::none,
                                             Alu::none, Alu::none, Alu::none, Alu::none, Alu::orr, Alu::mov, Alu::bic, Alu::mvn};
            i.writes = reg(rd);
            v.op = reg_shift ? Alu::none : kAlu[opcode];
            v.rd = static_cast<u8>(rd);
            v.rn = (opcode == 13 || opcode == 15) ? kNoReg : static_cast<u8>(rn);
            i.value = v;
            if (rd == 15) {
                // A write to PC is a return or a branch only through MOV, ADD (a jump table) and SUB (SUBS PC, LR, #4): compilers emit no other.
                if (opcode != 13 && opcode != 4 && opcode != 2) i.unusual = true;
                if (s) i.flow = Flow::exception_return;
                else if (opcode == 13 && v.rm == 14 && v.shift_amount == 0 && !reg_shift) i.flow = Flow::ret;
                else {
                    i.flow = Flow::indirect_branch;
                    if (opcode == 4 && rn == 15 && v.rm != kNoReg && v.rm != 15 && v.shift == Shift::lsl && v.shift_amount == 2 && !reg_shift) {
                        i.table = TableKind::arm_add_pc;
                        i.table_index = v.rm;
                    }
                }
            }
            return i;
        }
        case 0b010:
        case 0b011: {
            if (bits(w, 27, 25) == 0b011 && bit(w, 4)) return undefined(i, "media space on ARMv5");
            MemoryOp& m = i.memory;
            m.valid = true;
            m.load = bit(w, 20);
            m.width = bit(w, 22) ? 1 : 4;
            m.rn = static_cast<u8>(rn);
            m.rt = static_cast<u8>(rd);
            m.pre = bit(w, 24);
            m.writeback = !m.pre || bit(w, 21);
            const bool up = m.up = bit(w, 23);
            if (m.writeback && rn == 15) return undefined(i, "writeback to PC");
            bool shifted_index = false;
            if (bits(w, 27, 25) == 0b010) m.offset = static_cast<s32>(bits(w, 11, 0)) * (up ? 1 : -1);
            else {
                m.rm = static_cast<u8>(rm);
                m.shift = static_cast<Shift>(bits(w, 6, 5));
                m.shift_amount = static_cast<u8>(bits(w, 11, 7));
                if (!m.shift_amount && (m.shift == Shift::lsr || m.shift == Shift::asr)) m.shift_amount = 32;
                shifted_index = bits(w, 11, 4) == 0b00010'000 && up;  // LSL #2, added
            }
            if (m.load) i.writes = reg(rd);
            if (m.writeback) i.writes |= reg(rn);
            if (m.load && rn == 15 && m.pre && m.rm == kNoReg) {
                i.literal = true;
                i.literal_address = pc + static_cast<u32>(m.offset);
                i.literal_width = m.width;
            }
            if (m.load && rd == 15 && (m.width == 1 || (!m.pre && bit(w, 21)))) return undefined(i, "a byte or user-mode load into PC");
            if (m.load && rd == 15) {
                if (rn == 13 && !m.pre && m.offset == 4) i.flow = Flow::ret;
                else if (i.literal && m.width == 4) i.flow = Flow::indirect_branch;  // resolved through the literal
                else {
                    i.flow = Flow::indirect_branch;
                    if (rn == 15 && shifted_index && m.pre && !m.writeback) {
                        i.table = TableKind::arm_ldr_pc;
                        i.table_index = m.rm;
                    }
                }
            }
            return i;
        }
        case 0b100: {
            MemoryOp& m = i.memory;
            m.valid = true;
            m.multiple = true;
            m.load = bit(w, 20);
            m.rn = static_cast<u8>(rn);
            m.reglist = static_cast<u16>(bits(w, 15, 0));
            if (rn == 15) return undefined(i, "block transfer with PC as base");
            m.writeback = bit(w, 21);
            m.pre = bit(w, 24);
            m.offset = bit(w, 23) ? (m.pre ? 4 : 0) : -4 * std::popcount(m.reglist) + (m.pre ? 0 : 4);
            if (m.reglist == 0) return undefined(i, "empty register list");
            if (m.load) i.writes = m.reglist;
            if (m.writeback) i.writes |= reg(rn);
            if (m.load && (m.reglist & reg(15))) {
                // A return pops from the stack (or a frame pointer); a load of PC from any other base is not what compilers emit.
                if (bit(w, 22)) i.flow = Flow::exception_return;
                else if (rn == 13 || rn == 11) i.flow = Flow::ret;
                else i.flow = Flow::indirect_branch;
                if (rn != 13 && !(rn == 11 && !bit(w, 22))) i.unusual = true;
            }
            return i;
        }
        case 0b101:
            i.flow = bit(w, 24) ? Flow::call : Flow::branch;
            i.target = pc + static_cast<u32>(sign_extend(bits(w, 23, 0), 24) << 2);
            i.target_mode = Mode::arm;
            if (bit(w, 24)) i.writes = reg(14);
            return i;
        case 0b110:
            i.coprocessor = {.valid = true, .cp = static_cast<u8>(bits(w, 11, 8)), .crn = static_cast<u8>(rd)};
            if (bit(w, 21) || !bit(w, 24)) i.writes = reg(rn);
            return i;
        default:  // 0b111
            if (bit(w, 24)) {
                i.flow = Flow::swi;
                i.swi = bits(w, 23, 16);  // the BIOS reads the comment's top byte in ARM state
                return i;
            }
            i.coprocessor.valid = true;
            i.coprocessor.cp = static_cast<u8>(bits(w, 11, 8));
            i.coprocessor.crn = static_cast<u8>(rn);
            i.coprocessor.crm = static_cast<u8>(rm);
            if (bit(w, 4)) {
                i.coprocessor.transfer = true;
                i.coprocessor.read = bit(w, 20);
                i.coprocessor.opc1 = static_cast<u8>(bits(w, 23, 21));
                i.coprocessor.opc2 = static_cast<u8>(bits(w, 7, 5));
                i.coprocessor.rt = static_cast<u8>(rd);
                if (i.coprocessor.read && rd != 15) i.writes = reg(rd);
                if (i.coprocessor.read && rd == 15) i.sets_flags = true;
            } else {
                i.coprocessor.opc1 = static_cast<u8>(bits(w, 23, 20));
                i.coprocessor.opc2 = static_cast<u8>(bits(w, 7, 5));
            }
            return i;
    }
}

Insn decode_thumb(std::span<const u8> bytes, u32 base, Insn i, Isa isa) {
    const u32 offset = i.address - base;
    const u32 hw = load<u16>(bytes, offset);
    i.size = 2;
    i.word = hw;
    const u32 pc = i.address + 4;
    const u32 lo = hw & 7, mid = bits(hw, 5, 3);

    switch (hw >> 11) {
        case 0b00000:
        case 0b00001:
        case 0b00010: {  // LSL, LSR, ASR immediate
            i.writes = reg(lo);
            i.sets_flags = true;
            u32 amount = bits(hw, 10, 6);
            const Shift shift = static_cast<Shift>(hw >> 11);
            if (amount == 0 && shift != Shift::lsl) amount = 32;
            i.value = {.op = Alu::mov, .rd = static_cast<u8>(lo), .rm = static_cast<u8>(mid), .shift = shift, .shift_amount = static_cast<u8>(amount)};
            return i;
        }
        case 0b00011: {  // ADD, SUB register or 3-bit immediate
            i.writes = reg(lo);
            i.sets_flags = true;
            ValueOp v{.op = bit(hw, 9) ? Alu::sub : Alu::add, .rd = static_cast<u8>(lo), .rn = static_cast<u8>(mid)};
            if (bit(hw, 10)) v.imm = bits(hw, 8, 6);
            else v.rm = static_cast<u8>(bits(hw, 8, 6));
            i.value = v;
            return i;
        }
        case 0b00100:
        case 0b00101:
        case 0b00110:
        case 0b00111: {  // MOV, CMP, ADD, SUB 8-bit immediate
            const u32 rd = bits(hw, 10, 8), imm = bits(hw, 7, 0);
            const u32 op = bits(hw, 12, 11);
            i.sets_flags = true;
            if (op == 1) {
                i.compare_reg = static_cast<u8>(rd);
                i.compare_imm = imm;
                return i;
            }
            i.writes = reg(rd);
            i.value = {.op = op == 0 ? Alu::mov : op == 2 ? Alu::add : Alu::sub, .rd = static_cast<u8>(rd), .rn = op == 0 ? kNoReg : static_cast<u8>(rd), .imm = imm};
            return i;
        }
        case 0b01000: {
            if (!bit(hw, 10)) {  // ALU operations
                const u32 op = bits(hw, 9, 6);
                i.sets_flags = true;
                if (op == 8 || op == 10 || op == 11) return i;  // TST, CMP, CMN
                i.writes = reg(lo);
                static constexpr Alu kAlu[16] = {Alu::and_, Alu::eor, Alu::none, Alu::none, Alu::none, Alu::none, Alu::none, Alu::none,
                                                 Alu::none, Alu::rsb, Alu::none, Alu::none, Alu::orr, Alu::none, Alu::bic, Alu::mvn};
                ValueOp v{.op = kAlu[op], .rd = static_cast<u8>(lo), .rn = static_cast<u8>(lo), .rm = static_cast<u8>(mid)};
                if (op == 9) v = {.op = Alu::rsb, .rd = static_cast<u8>(lo), .rn = static_cast<u8>(mid), .imm = 0};  // NEG
                if (op == 15) v.rn = kNoReg;                                                                         // MVN
                i.value = v;
                return i;
            }
            const u32 op = bits(hw, 9, 8);
            const u32 rd = lo | (bit(hw, 7) << 3), rm = bits(hw, 6, 3);
            if (op == 3) {  // BX, BLX
                if (bit(hw, 7)) {
                    if (isa == Isa::v4t) return undefined(i, "BLX register on ARMv4T");
                    i.flow = Flow::indirect_call;
                    i.table_index = static_cast<u8>(rm);
                    i.writes = reg(14);
                } else if (rm == 14) i.flow = Flow::ret;
                else if (rm == 15) {
                    i.flow = Flow::branch;
                    i.target = pc & ~3u;
                    i.target_mode = Mode::arm;
                } else {
                    i.flow = Flow::indirect_branch;
                    i.table_index = static_cast<u8>(rm);
                }
                return i;
            }
            if (op == 1) {
                i.sets_flags = true;
                return i;  // CMP high registers
            }
            i.writes = reg(rd);
            i.value = {.op = op == 0 ? Alu::add : Alu::mov, .rd = static_cast<u8>(rd), .rn = op == 0 ? static_cast<u8>(rd) : kNoReg, .rm = static_cast<u8>(rm)};
            if (rd == 15) {
                if (op == 2 && rm == 14) i.flow = Flow::ret;
                else {
                    i.flow = Flow::indirect_branch;
                    if (op == 0 && rm != 15) {
                        i.table = TableKind::thumb_add_pc;
                        i.table_index = static_cast<u8>(rm);
                    }
                }
            }
            return i;
        }
        case 0b01001: {  // LDR Rd, [PC, #imm]
            const u32 rd = bits(hw, 10, 8);
            i.writes = reg(rd);
            i.literal = true;
            i.literal_address = (pc & ~3u) + bits(hw, 7, 0) * 4;
            i.memory = {.valid = true, .load = true, .width = 4, .rn = 15, .rt = static_cast<u8>(rd), .offset = static_cast<s32>(bits(hw, 7, 0) * 4)};
            return i;
        }
        case 0b01010:
        case 0b01011: {  // register offset
            static constexpr u8 kWidth[8] = {4, 2, 1, 1, 4, 2, 1, 2};
            const u32 op = bits(hw, 11, 9);
            const bool load = op >= 3;
            i.memory = {.valid = true, .load = load, .sign = op == 3 || op == 7, .width = kWidth[op], .rn = static_cast<u8>(mid), .rm = static_cast<u8>(bits(hw, 8, 6)), .rt = static_cast<u8>(lo)};
            if (load) i.writes = reg(lo);
            return i;
        }
        case 0b01100:
        case 0b01101:
        case 0b01110:
        case 0b01111: {  // LDR/STR word or byte, immediate offset
            const bool byte = bit(hw, 12), load = bit(hw, 11);
            const u32 imm = bits(hw, 10, 6) * (byte ? 1 : 4);
            i.memory = {.valid = true, .load = load, .width = static_cast<u8>(byte ? 1 : 4), .rn = static_cast<u8>(mid), .rt = static_cast<u8>(lo), .offset = static_cast<s32>(imm)};
            if (load) i.writes = reg(lo);
            return i;
        }
        case 0b10000:
        case 0b10001: {  // LDRH/STRH immediate
            const bool load = bit(hw, 11);
            i.memory = {.valid = true, .load = load, .width = 2, .rn = static_cast<u8>(mid), .rt = static_cast<u8>(lo), .offset = static_cast<s32>(bits(hw, 10, 6) * 2)};
            if (load) i.writes = reg(lo);
            return i;
        }
        case 0b10010:
        case 0b10011: {  // SP-relative
            const bool load = bit(hw, 11);
            const u32 rd = bits(hw, 10, 8);
            i.memory = {.valid = true, .load = load, .width = 4, .rn = 13, .rt = static_cast<u8>(rd), .offset = static_cast<s32>(bits(hw, 7, 0) * 4)};
            if (load) i.writes = reg(rd);
            return i;
        }
        case 0b10100:
        case 0b10101: {  // ADD Rd, PC/SP, #imm
            const u32 rd = bits(hw, 10, 8), imm = bits(hw, 7, 0) * 4;
            i.writes = reg(rd);
            if (bit(hw, 11)) i.value = {.op = Alu::add, .rd = static_cast<u8>(rd), .rn = 13, .imm = imm};
            else i.value = {.op = Alu::mov, .rd = static_cast<u8>(rd), .imm = (pc & ~3u) + imm};
            return i;
        }
        case 0b10110:
        case 0b10111: {  // miscellaneous
            const u32 op = bits(hw, 11, 8);
            if (op == 0) {  // ADD/SUB SP, #imm
                i.writes = reg(13);
                i.value = {.op = bit(hw, 7) ? Alu::sub : Alu::add, .rd = 13, .rn = 13, .imm = bits(hw, 6, 0) * 4};
                return i;
            }
            if (op == 0b0100 || op == 0b0101) {  // PUSH
                const u16 list = static_cast<u16>(bits(hw, 7, 0) | (bit(hw, 8) << 14));
                if (!list) return undefined(i, "empty PUSH");
                i.memory = {.valid = true, .multiple = true, .pre = true, .writeback = true, .rn = 13, .offset = -4 * std::popcount(list), .reglist = list};
                i.writes = reg(13);
                return i;
            }
            if (op == 0b1100 || op == 0b1101) {  // POP
                const u16 list = static_cast<u16>(bits(hw, 7, 0) | (bit(hw, 8) << 15));
                if (!list) return undefined(i, "empty POP");
                i.memory = {.valid = true, .load = true, .multiple = true, .pre = false, .writeback = true, .rn = 13, .reglist = list};
                i.writes = static_cast<u16>(list | reg(13));
                if (list & reg(15)) i.flow = Flow::ret;
                return i;
            }
            if (op == 0b1110) {
                if (isa == Isa::v4t) return undefined(i, "BKPT on ARMv4T");
                i.flow = Flow::trap;
                return i;
            }
            return undefined(i, "Thumb miscellaneous space");
        }
        case 0b11000:
        case 0b11001: {  // STMIA, LDMIA
            const bool load = bit(hw, 11);
            const u32 rn = bits(hw, 10, 8);
            const u16 list = static_cast<u16>(bits(hw, 7, 0));
            if (!list) return undefined(i, "empty LDMIA/STMIA");
            i.memory = {.valid = true, .load = load, .multiple = true, .pre = false, .writeback = true, .rn = static_cast<u8>(rn), .reglist = list};
            i.writes = load ? static_cast<u16>(list | reg(rn)) : reg(rn);
            return i;
        }
        case 0b11010:
        case 0b11011: {
            const u32 cond = bits(hw, 11, 8);
            if (cond == 14) return undefined(i, "Thumb condition 0xE");
            if (cond == 15) {
                i.flow = Flow::swi;
                i.swi = bits(hw, 7, 0);
                return i;
            }
            i.cond = static_cast<u8>(cond);
            i.flow = Flow::branch;
            i.target = pc + static_cast<u32>(sign_extend(bits(hw, 7, 0), 8) << 1);
            i.target_mode = Mode::thumb;
            return i;
        }
        case 0b11100:
            i.flow = Flow::branch;
            i.target = pc + static_cast<u32>(sign_extend(bits(hw, 10, 0), 11) << 1);
            i.target_mode = Mode::thumb;
            return i;
        case 0b11110: {  // BL/BLX prefix
            const s32 high = sign_extend(bits(hw, 10, 0), 11) << 12;
            if (offset + 4 <= bytes.size()) {
                const u32 second = load<u16>(bytes, offset + 2);
                const u32 low = bits(second, 10, 0) << 1;
                if ((second >> 11) == 0b11111) {
                    i.size = 4;
                    i.word = hw | second << 16;
                    i.flow = Flow::call;
                    i.target = pc + static_cast<u32>(high) + low;
                    i.target_mode = Mode::thumb;
                    i.writes = reg(14);
                    return i;
                }
                if ((second >> 11) == 0b11101) {
                    i.size = 4;
                    i.word = hw | second << 16;
                    if (isa == Isa::v4t) return undefined(i, "BLX immediate on ARMv4T");
                    if (second & 1) return undefined(i, "BLX immediate with an odd offset");
                    i.flow = Flow::call;
                    i.target = (pc + static_cast<u32>(high) + low) & ~3u;
                    i.target_mode = Mode::arm;
                    i.writes = reg(14);
                    return i;
                }
            }
            i.unusual = true;  // a lone prefix only sets LR
            i.writes = reg(14);
            i.value = {.op = Alu::mov, .rd = 14, .imm = pc + static_cast<u32>(high)};
            return i;
        }
        case 0b11111:
            i.unusual = true;  // a lone BL suffix calls through LR
            i.flow = Flow::indirect_call;
            i.table_index = 14;
            i.writes = reg(14);
            return i;
        default:  // 0b11101: a lone BLX suffix
            if (isa == Isa::v4t) return undefined(i, "BLX suffix on ARMv4T");
            i.unusual = true;
            i.flow = Flow::indirect_call;
            i.table_index = 14;
            i.writes = reg(14);
            return i;
    }
}

}  // namespace

std::string_view flow_name(Flow f) {
    switch (f) {
        case Flow::normal: return "normal";
        case Flow::branch: return "branch";
        case Flow::call: return "call";
        case Flow::indirect_branch: return "indirect_branch";
        case Flow::indirect_call: return "indirect_call";
        case Flow::ret: return "return";
        case Flow::exception_return: return "exception_return";
        case Flow::swi: return "swi";
        case Flow::trap: return "trap";
        case Flow::undefined: return "undefined";
    }
    return "?";
}

Insn decode(std::span<const u8> bytes, u32 base, u32 address, Mode mode, Isa isa) {
    Insn i;
    i.address = address;
    i.mode = mode;
    if (address < base) fail("decode at 0x{:08x} is below its image at 0x{:08x}", address, base);
    if (mode == Mode::arm) {
        if (address & 3) fail("ARM decode at unaligned 0x{:08x}", address);
        i = decode_arm(load<u32>(bytes, address - base), i, isa);
        if (i.flow == Flow::normal && (i.writes & reg(15))) return undefined(i, "invalid PC destination");
        return i;
    }
    if (address & 1) fail("Thumb decode at odd 0x{:08x}", address);
    return decode_thumb(bytes, base, i, isa);
}

}  // namespace ndogs
