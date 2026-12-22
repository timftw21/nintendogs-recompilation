// The semantics of every instruction as C++ (DESIGN.txt section 2): data processing with the barrel
// shifter's carry-out, multiplies and the ARMv5TE DSP instructions, single and block transfers with
// each core's alignment rules, SWP, branches, calls and returns, PSR transfers, SWI and CP15.
//
// A guest PC read is the constant of the operation (R15 reads address + 8 in ARM state, + 4 in
// Thumb, + 12 through a register-specified shift or as the value a store writes). Stores that name R15
// write address + 12 on both cores (GBATEK).

#include <bit>

#include "cpu/layout.h"
#include "cpu/runtime.h"
#include "recompiler/emit_internal.h"
#include "system/hardware_names.h"

namespace ndogs::emit {

namespace {

bool is_logical(u8 opcode) {
    return opcode == kAnd || opcode == kEor || opcode == kTst || opcode == kTeq || opcode == kOrr || opcode == kMov || opcode == kBic || opcode == kMvn;
}
bool is_test(u8 opcode) { return opcode >= kTst && opcode <= kCmn; }

std::string join(const std::vector<std::string>& lines) {
    std::string s;
    for (const std::string& l : lines) s += (s.empty() ? "" : " ") + l;
    return s;
}

}  // namespace

std::string kind_name(const Op& op) {
    switch (op.kind) {
        case Kind::dp: {
            static constexpr const char* kNames[16] = {"and", "eor", "sub", "rsb", "add", "adc", "sbc", "rsc", "tst", "teq", "cmp", "cmn", "orr", "mov", "bic", "mvn"};
            return kNames[op.opcode & 15];
        }
        case Kind::mul: return op.accumulate ? "mla" : "mul";
        case Kind::mull: return op.signed_mul ? (op.accumulate ? "smlal" : "smull") : (op.accumulate ? "umlal" : "umull");
        case Kind::smulxy: return op.accumulate ? "smlaxy" : "smulxy";
        case Kind::smulwy: return op.accumulate ? "smlawy" : "smulwy";
        case Kind::smlalxy: return "smlalxy";
        case Kind::qarith: {
            static constexpr const char* kNames[4] = {"qadd", "qsub", "qdadd", "qdsub"};
            return kNames[op.opcode & 3];
        }
        case Kind::clz: return "clz";
        case Kind::ldst:
            if (op.width == 8) return op.load ? "ldrd" : "strd";
            return std::format("{}{}{}", op.load ? "ldr" : "str", op.sign ? "s" : "", op.width == 1 ? "b" : op.width == 2 ? "h" : "");
        case Kind::ldm: return op.load ? "ldm" : "stm";
        case Kind::swp: return op.width == 1 ? "swpb" : "swp";
        case Kind::b: return "b";
        case Kind::bl: return op.target_mode != op.mode ? "blx" : "bl";
        case Kind::bx: return "bx";
        case Kind::blx_reg: return "blx";
        case Kind::mrs: return "mrs";
        case Kind::msr: return "msr";
        case Kind::swi: return "swi";
        case Kind::bkpt: return "bkpt";
        case Kind::cop: return op.cp == 15 ? (op.cop_read ? "mrc" : "mcr") : "coprocessor";
        case Kind::pld: return "pld";
        case Kind::lone_half: return "bl_half";
        case Kind::undefined: return "undefined";
    }
    return "?";
}

void FunctionEmitter::emit_unsupported(const std::string& why) {
    const Op& op = cur_->op;
    begin_exit();
    if (!harvesting_) stats_.unsupported.push_back({image_index_, cur_->addr, op.mode, op.word, why});
    line(std::format("{}stop_unsupported(c, {}, 0x{:x}u, \"{}\");", spill(true), site(), op.word, why));
}

void FunctionEmitter::set_dest(const std::string& dest, const std::string& expr) {
    if (dest.size() >= 2 && dest[0] == 'r' && std::isdigit(static_cast<unsigned char>(dest[1]))) {
        W(static_cast<u32>(std::atoi(dest.c_str() + 1)), expr);
        return;
    }
    line(std::format("{} = {};", dest, expr));
}

// ---------------------------------------------------------------------------------------------
// Operand 2 and shifts
// ---------------------------------------------------------------------------------------------

std::string FunctionEmitter::shifted_register(u32 rm, Shift shift, u32 amount, bool rrx, std::string* carry) {
    const std::string v = R(rm);
    if (rrx) {
        flag_use(kC);
        if (carry) *carry = std::format("({} & 1) != 0", v);
        return std::format("(((u32)cf << 31) | ({} >> 1))", v);
    }
    if (amount == 0) return v;  // LSL #0: the value, carry unchanged
    switch (shift) {
        case Shift::lsl:
            if (carry) *carry = std::format("(({} >> {}) & 1) != 0", v, 32 - amount);
            return std::format("({} << {})", v, amount);
        case Shift::lsr:
            if (amount == 32) {
                if (carry) *carry = std::format("({} >> 31) != 0", v);
                return "0u";
            }
            if (carry) *carry = std::format("(({} >> {}) & 1) != 0", v, amount - 1);
            return std::format("({} >> {})", v, amount);
        case Shift::asr:
            if (amount >= 32) {
                if (carry) *carry = std::format("({} >> 31) != 0", v);
                return std::format("((u32)((s32){} >> 31))", v);
            }
            if (carry) *carry = std::format("(({} >> {}) & 1) != 0", v, amount - 1);
            return std::format("((u32)((s32){} >> {}))", v, amount);
        case Shift::ror:
            if (carry) *carry = std::format("(({} >> {}) & 1) != 0", v, amount - 1);
            return std::format("ror32({}, {})", v, amount);
    }
    return v;
}

FunctionEmitter::Operand2 FunctionEmitter::operand2(bool carry_needed) {
    const Op& op = cur_->op;
    Operand2 r;
    if (op.imm_operand) {
        r.value = lit(op.imm);
        if (op.imm_rotated) r.carry = (op.imm >> 31) ? "true" : "false";
        return r;
    }
    if (!op.reg_shift) {
        std::string carry;
        r.value = shifted_register(op.rm, op.shift, op.shift_amount, op.rrx, carry_needed ? &carry : nullptr);
        r.carry = carry;
        return r;
    }
    const std::string v = R(op.rm);
    const std::string s = std::format("({} & 255u)", R(op.rs));
    const char* name = op.shift == Shift::lsl ? "lsl" : op.shift == Shift::lsr ? "lsr" : op.shift == Shift::asr ? "asr" : "ror";
    r.value = std::format("{}_reg({}, {})", name, v, s);
    if (carry_needed) {
        flag_use(kC);
        r.carry = std::format("{}_reg_c({}, {}, cf)", name, v, s);
    }
    return r;
}

// ---------------------------------------------------------------------------------------------
// Data processing
// ---------------------------------------------------------------------------------------------

void FunctionEmitter::emit_dp() {
    const Op& op = cur_->op;
    const bool test = is_test(op.opcode), logical = is_logical(op.opcode);
    const bool carry_needed = op.s && logical && want(kC);
    const Operand2 b = operand2(carry_needed);
    const bool uses_a = op.opcode != kMov && op.opcode != kMvn;
    const std::string a = uses_a ? R(op.rn) : "0u";
    const bool carry_in = op.opcode == kAdc || op.opcode == kSbc || op.opcode == kRsc;
    if (carry_in) flag_use(kC);

    auto expression = [&](const std::string& x, const std::string& y) -> std::string {
        switch (op.opcode) {
            case kAnd: case kTst: return std::format("{} & {}", x, y);
            case kEor: case kTeq: return std::format("{} ^ {}", x, y);
            case kSub: case kCmp: return std::format("{} - {}", x, y);
            case kRsb: return std::format("{} - {}", y, x);
            case kAdd: case kCmn: return std::format("{} + {}", x, y);
            case kAdc: return std::format("{} + {} + (u32)cf", x, y);
            case kSbc: return std::format("{} - {} + (u32)cf - 1u", x, y);
            case kRsc: return std::format("{} - {} + (u32)cf - 1u", y, x);
            case kOrr: return std::format("{} | {}", x, y);
            case kMov: return y;
            case kBic: return std::format("{} & ~{}", x, y);
            default: return std::format("~{}", y);  // kMvn
        }
    };

    const bool to_pc = !test && op.rd == 15;
    if (!op.s) {
        const std::string e = expression(a, b.value);
        if (to_pc) {
            if (cur_->insn->table == TableKind::arm_add_pc) {
                emit_table(R(op.rm));
                return;
            }
            // Data-processing writes to the PC never interwork on either core: ARM state aligns the word, Thumb the halfword.
            line(std::format("u32 pcv = {};", e));
            emit_pc_write("pcv", false, std::nullopt);
            return;
        }
        if (!test) W(op.rd, e);
        return;
    }

    // Flag-setting: temporaries a (first operand), b (second operand) and t (the result).
    const std::string ea = "a", eb = "b";
    if (to_pc) {  // MOVS PC, LR, SUBS PC, LR, #4 ...: the result is the new PC and CPSR := SPSR
        line("{");
        line(std::format("u32 a = {}, b = {}, t = {};", a, b.value, expression(ea, eb)));
        begin_exit();
        if (!harvesting_) ++stats_.exception_returns;
        line(std::format("{}return exception_return(c, t, {});", spill(true), site()));
        line("}");
        return;
    }
    u8 defined = 0;
    std::string flags, shifter_carry;
    if (logical) {
        if (want(kN)) flags += "nf = (s32)t < 0; ";
        if (want(kZ)) flags += "zf = t == 0; ";
        defined = kN | kZ;
        if (!b.carry.empty()) {
            defined |= kC;
            // The shifter's carry-out reads the operand registers, which the result may overwrite (LSLS R2, R2, #1): it is taken before the write.
            if (want(kC)) {
                shifter_carry = b.carry;
                flags += "cf = sc; ";
            }
        }
    } else {
        // Sum: C is a carry out of the 32-bit add, V an overflow. Difference: C is "no borrow".
        const bool diff = op.opcode == kSub || op.opcode == kSbc || op.opcode == kRsb || op.opcode == kRsc || op.opcode == kCmp;
        const bool swapped = op.opcode == kRsb || op.opcode == kRsc;
        const std::string x = swapped ? "b" : "a", y = swapped ? "a" : "b";
        if (want(kN)) flags += "nf = (s32)t < 0; ";
        if (want(kZ)) flags += "zf = t == 0; ";
        if (want(kC)) {
            if (!diff) flags += carry_in ? "cf = (t < a) || (cf && t == a); " : "cf = t < a; ";
            else flags += carry_in ? std::format("cf = ({} > {}) || (cf && {} == {}); ", x, y, x, y) : std::format("cf = {} >= {}; ", x, y);
        }
        if (want(kV)) flags += diff ? std::format("vf = (s32)(({} ^ {}) & ({} ^ t)) < 0; ", x, y, x) : "vf = (s32)((a ^ t) & (b ^ t)) < 0; ";
        defined = kN | kZ | kC | kV;
    }
    flag_def(defined);
    if (!harvesting_) {
        ++stats_.flag_defs;
        if (!flags.empty()) ++stats_.flag_defs_computed;
    }
    line("{");
    line(std::format("u32 a = {}, b = {}, t = {};", a, b.value, expression(ea, eb)));
    if (!shifter_carry.empty()) line(std::format("bool sc = {};", shifter_carry));
    if (!test) W(op.rd, "t");
    if (!flags.empty()) line(flags);
    line("}");
}

// ---------------------------------------------------------------------------------------------
// Multiplies
// ---------------------------------------------------------------------------------------------

void FunctionEmitter::emit_mul() {
    const Op& op = cur_->op;
    std::string e = std::format("{} * {}", R(op.rm), R(op.rs));
    if (op.accumulate) e += " + " + R(op.rn);
    if (!op.s) {
        W(op.rd, e);
        return;
    }
    // MULS and MLAS set N and Z. C is unpredictable on the ARM7TDMI and unaffected on the ARM946E-S; V is unaffected.
    // The ARM7's C is left unchanged here (a TODO for phase 3: confirm against Unicorn's ARMv4T model), and a later read of it is reported.
    std::string flags;
    if (want(kN)) flags += "nf = (s32)t < 0; ";
    if (want(kZ)) flags += "zf = t == 0; ";
    flag_def(kN | kZ);
    if (arm7_) cur_->unpredictable_c = true;
    line("{");
    line(std::format("u32 t = {};", e));
    W(op.rd, "t");
    if (!flags.empty()) line(flags);
    line("}");
}

void FunctionEmitter::emit_mull() {
    const Op& op = cur_->op;
    const std::string rm = R(op.rm), rs = R(op.rs);
    std::string product = op.signed_mul ? std::format("(u64)((s64)(s32){} * (s64)(s32){})", rm, rs) : std::format("(u64){} * {}", rm, rs);
    std::string acc;
    if (op.accumulate) acc = std::format(" + (((u64){} << 32) | {})", R(op.rdhi), R(op.rdlo));
    line("{");
    line(std::format("u64 t = {}{};", product, acc));
    W(op.rdlo, "(u32)t");
    W(op.rdhi, "(u32)(t >> 32)");
    if (op.s) {
        std::string flags;
        if (want(kN)) flags += "nf = (s64)t < 0; ";
        if (want(kZ)) flags += "zf = t == 0; ";
        flag_def(kN | kZ);
        if (arm7_) cur_->unpredictable_c = true;  // C (and V) are unpredictable on the ARM7TDMI
        if (!flags.empty()) line(flags);
    }
    line("}");
}

void FunctionEmitter::emit_dsp() {
    const Op& op = cur_->op;
    switch (op.kind) {
        case Kind::smulxy: {
            const std::string p = std::format("(s64)half({}, {}) * half({}, {})", R(op.rm), op.x ? 1 : 0, R(op.rs), op.y ? 1 : 0);
            if (op.accumulate) {
                flag_use(kQ);
                flag_def(kQ, false);
                line("{");
                line(std::format("s64 p = {};", p));
                W(op.rd, std::format("acc_q(p, {}, qf)", R(op.rn)));
                line("}");
            } else {
                W(op.rd, std::format("(u32)({})", p));
            }
            break;
        }
        case Kind::smulwy: {
            const std::string p = std::format("mul_w({}, {}, {})", R(op.rm), R(op.rs), op.y ? 1 : 0);
            if (op.accumulate) {
                flag_use(kQ);
                flag_def(kQ, false);
                line("{");
                line(std::format("s64 p = {};", p));
                W(op.rd, std::format("acc_q(p, {}, qf)", R(op.rn)));
                line("}");
            } else {
                W(op.rd, std::format("(u32)({})", p));
            }
            break;
        }
        default: {  // SMLALxy: RdHi:RdLo += the signed product, no Q
            line("{");
            line(std::format("u64 t = (((u64){} << 32) | {}) + (u64)((s64)half({}, {}) * half({}, {}));", R(op.rdhi), R(op.rdlo), R(op.rm), op.x ? 1 : 0, R(op.rs), op.y ? 1 : 0));
            W(op.rdlo, "(u32)t");
            W(op.rdhi, "(u32)(t >> 32)");
            line("}");
            break;
        }
    }
}

void FunctionEmitter::emit_qarith() {
    const Op& op = cur_->op;
    static constexpr const char* kNames[4] = {"qadd", "qsub", "qdadd", "qdsub"};
    flag_use(kQ);
    flag_def(kQ, false);
    W(op.rd, std::format("{}({}, {}, qf)", kNames[op.opcode & 3], R(op.rm), R(op.rn)));
}

// ---------------------------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------------------------

std::string FunctionEmitter::plain_load(u8 width, bool sign, const std::string& a) const {
    const char* f = width == 4 ? "ldr" : width == 2 ? (sign ? "ldrsh" : "ldrh") : (sign ? "ldrsb" : "ldrb");
    return std::format("{}::{}({})", mem_, f, a);
}

std::string FunctionEmitter::plain_store(u8 width, const std::string& a, const std::string& v) const {
    const char* f = width == 4 ? "str" : width == 2 ? "strh" : "strb";
    return std::format("{}::{}({}, {});", mem_, f, a, v);
}

// The value a slow-path load of `width` bytes at address expression `a` gives, with the core's alignment rules.
std::string FunctionEmitter::io_load_text(u8 width, bool sign, const std::string& a, bool) const {
    const std::string s = site();
    if (width == 4) return std::format("ror32(io_read(c, {} & ~3u, 4, {}), ({} & 3) << 3)", a, s, a);
    if (width == 2) {
        if (!sign) {
            if (arm7_) return std::format("ror32(io_read(c, {} & ~1u, 2, {}), ({} & 1) << 3)", a, s, a);
            return std::format("io_read(c, {} & ~1u, 2, {})", a, s);
        }
        if (arm7_) return std::format("(({} & 1) ? (u32)(s32)(s8)io_read(c, {}, 1, {}) : (u32)(s32)(s16)io_read(c, {}, 2, {}))", a, a, s, a, s);
        return std::format("(u32)(s32)(s16)io_read(c, {} & ~1u, 2, {})", a, s);
    }
    return sign ? std::format("(u32)(s32)(s8)io_read(c, {}, 1, {})", a, s) : std::format("io_read(c, {}, 1, {})", a, s);
}

void FunctionEmitter::mem_load(const std::string& dest, u8 width, bool sign, const std::string& a, std::optional<u32> k, bool) {
    if (k && !layout::is_io(*k)) {
        if (!harvesting_) {
            ++stats_.plain_constant_sites;
            if ((*k >= 0x05000800 && *k < 0x06000000) || (*k >= 0x07000800 && *k < 0x08000000)) stats_.video_mirror_sites.push_back({image_index_, cur_->addr, *k, false});
        }
        set_dest(dest, plain_load(width, sign, lit(*k)));
        return;
    }
    if (k) {  // a proven constant inside the I/O range: the register's handler, called directly
        if (!harvesting_) ++stats_.io_constant_sites;
        const u32 addr = *k;
        std::string value;
        auto stub = [&](u32 address, u8 w) {
            const IoStub s{arm7_ ? 7 : 9, address, w, false};
            io_stubs_.insert(s);
            return std::format("{}(c, {})", io_stub_name(s), site());
        };
        if (width == 4) {
            value = stub(addr & ~3u, 4);
            if (addr & 3) value = std::format("ror32({}, {})", value, (addr & 3) * 8);
        } else if (width == 2) {
            if (!sign) {
                value = stub(addr & ~1u, 2);
                if (arm7_ && (addr & 1)) value = std::format("ror32({}, 8)", value);
            } else if (arm7_ && (addr & 1)) {
                value = std::format("(u32)(s32)(s8){}", stub(addr, 1));
            } else {
                value = std::format("(u32)(s32)(s16){}", stub(addr & ~1u, 2));
            }
        } else {
            value = sign ? std::format("(u32)(s32)(s8){}", stub(addr, 1)) : stub(addr, 1);
        }
        begin_sync();
        line(spill(true));
        set_dest(dest, value);
        return;
    }
    if (!harvesting_) ++stats_.io_checked_sites;
    const std::string slow = spill(false);
    const std::string io = io_load_text(width, sign, a, false);
    // The slow path writes back before the handler (a stop report shows the registers); it never reloads.
    std::vector<std::string> saved;
    saved.swap(lines_);
    set_dest(dest, io);
    const std::string slow_assign = join(lines_);
    lines_.swap(saved);
    std::vector<std::string> saved2;
    saved2.swap(lines_);
    set_dest(dest, plain_load(width, sign, a));
    const std::string fast_assign = join(lines_);
    lines_.swap(saved2);
    line(std::format("if (G_UNLIKELY(io_range({}))) {{ {}{} }} else {{ {} }}", a, slow, slow_assign, fast_assign));
}

void FunctionEmitter::mem_store(u8 width, const std::string& a, std::optional<u32> k, const std::string& v) {
    if (k && !layout::is_io(*k)) {
        if (!harvesting_) {
            ++stats_.plain_constant_sites;
            if (width == 1 && *k >= 0x05000000 && *k < 0x08000000) ++stats_.byte_stores_to_video;
            if ((*k >= 0x05000800 && *k < 0x06000000) || (*k >= 0x07000800 && *k < 0x08000000)) stats_.video_mirror_sites.push_back({image_index_, cur_->addr, *k, true});
        }
        line(plain_store(width, lit(*k), v));
        return;
    }
    if (k) {
        if (!harvesting_) ++stats_.io_constant_sites;
        const u32 addr = width == 4 ? (*k & ~3u) : width == 2 ? (*k & ~1u) : *k;
        const IoStub s{arm7_ ? 7 : 9, addr, width, true};
        io_stubs_.insert(s);
        begin_sync();
        line(spill(true));
        line(std::format("{}(c, {}, {});", io_stub_name(s), v, site()));
        return;
    }
    if (!harvesting_) ++stats_.io_checked_sites;
    const std::string aligned = width == 4 ? std::format("{} & ~3u", a) : width == 2 ? std::format("{} & ~1u", a) : a;
    line(std::format("if (G_UNLIKELY(io_range({}))) {{ {}io_write(c, {}, {}, {}, {}); }} else {{ {} }}", a, spill(false), aligned, width, v, site(), plain_store(width, a, v)));
}

std::optional<u32> FunctionEmitter::constant_address() {
    const Op& op = cur_->op;
    std::optional<u32> base = op.rn == 15 ? std::optional<u32>(op.pc_base) : known(op.rn);
    if (!base || !op.pre) return base;
    u32 offset = 0;
    if (!op.offset_register) {
        offset = op.imm;
    } else {
        const auto m = known(op.rm);
        if (!m || op.rrx || op.reg_shift) return std::nullopt;
        if (op.shift_amount == 0) {
            offset = *m;
        } else {
            switch (op.shift) {
                case Shift::lsl: offset = op.shift_amount >= 32 ? 0u : *m << op.shift_amount; break;
                case Shift::lsr: offset = op.shift_amount >= 32 ? 0u : *m >> op.shift_amount; break;
                case Shift::asr: offset = static_cast<u32>(static_cast<s32>(*m) >> (op.shift_amount >= 32 ? 31 : op.shift_amount)); break;
                case Shift::ror: offset = std::rotr(*m, static_cast<int>(op.shift_amount & 31)); break;
            }
        }
    }
    const u32 signed_offset = op.up ? offset : 0u - offset;
    return *base + signed_offset;
}

void FunctionEmitter::emit_ldst() {
    const Op& op = cur_->op;
    if (op.load && op.rd == 15 && cur_->insn->table == TableKind::arm_ldr_pc) {  // LDR PC, [PC, Rm, LSL #2]: a jump table
        emit_table(R(op.rm));
        return;
    }
    const bool pc_base = op.rn == 15;
    const std::optional<u32> k = constant_address();

    // PC-relative word loads of the image's own literals become immediates (the exploration treats the
    // literal pools as constants too).
    if (op.load && op.width == 4 && !op.sign && pc_base && !op.offset_register && op.pre && !op.writeback && k) {
        if (const auto value = prog_.word_at(image_index_, *k)) {
            if (!harvesting_) ++stats_.literal_loads_folded;
            if (op.rd == 15) {
                emit_pc_write(lit(*value), !arm7_, *value);
            } else {
                W(op.rd, lit(*value));
            }
            return;
        }
    }

    // The offset and the addresses.
    std::string off;
    if (op.offset_register) off = shifted_register(op.rm, op.shift, op.shift_amount, op.rrx, nullptr);
    else if (op.imm != 0) off = lit(op.imm);
    const std::string base = pc_base ? lit(op.pc_base) : R(op.rn);
    const std::string moved = off.empty() ? base : std::format("{} {} {}", base, op.up ? "+" : "-", off);

    line("{");
    if (op.pre) {
        line(std::format("u32 a = {};", moved));
    } else {
        line(std::format("u32 a = {};", base));
    }
    const std::string new_base = op.pre ? "a" : moved;
    const bool wb = op.writeback && op.rn != 15;
    if (op.load) {
        if (op.width == 8) {  // LDRD: two words
            if (wb) {
                if (!op.pre) line(std::format("u32 nb = {};", new_base));
                W(op.rn, op.pre ? "a" : "nb");
            }
            line("u32 a0 = a & ~3u, a1 = (a & ~3u) + 4u;");
            mem_load(std::format("r{}", op.rd), 4, false, "a0", std::nullopt);
            mem_load(std::format("r{}", op.rd + 1), 4, false, "a1", std::nullopt);
        } else if (op.rd == 15) {
            if (wb) {
                if (!op.pre) line(std::format("u32 nb = {};", new_base));
                W(op.rn, op.pre ? "a" : "nb");
            }
            line("u32 v;");
            mem_load("v", op.width, op.sign, "a", k);
            emit_pc_write("v", !arm7_, std::nullopt);
        } else {
            if (wb) {
                if (!op.pre) line(std::format("u32 nb = {};", new_base));
                W(op.rn, op.pre ? "a" : "nb");  // the loaded value wins when the base is the destination
            }
            mem_load(std::format("r{}", op.rd), op.width, op.sign, "a", k);
        }
    } else {
        if (op.width == 8) {  // STRD
            line(std::format("u32 v0 = {}, v1 = {};", R(op.rd), R(op.rd + 1)));
            if (wb) {
                if (!op.pre) line(std::format("u32 nb = {};", new_base));
                W(op.rn, op.pre ? "a" : "nb");
            }
            line("u32 a0 = a & ~3u, a1 = (a & ~3u) + 4u;");
            mem_store(4, "a0", std::nullopt, "v0");
            mem_store(4, "a1", std::nullopt, "v1");
        } else {
            line(std::format("u32 v = {};", op.rd == 15 ? lit(cur_->addr + 12) : R(op.rd)));
            if (wb) {
                if (!op.pre) line(std::format("u32 nb = {};", new_base));
                W(op.rn, op.pre ? "a" : "nb");
            }
            mem_store(op.width, "a", k, "v");
        }
    }
    line("}");
}

void FunctionEmitter::emit_swp() {
    const Op& op = cur_->op;
    const std::optional<u32> k = known(op.rn);
    line("{");
    line(std::format("u32 a = {}, v = {}, t;", R(op.rn), R(op.rm)));
    if (k && !layout::is_io(*k)) {
        if (!harvesting_) ++stats_.plain_constant_sites;
        line(std::format("t = {}::{}(a, v);", mem_, op.width == 1 ? "swpb" : "swp"));
    } else {
        if (!harvesting_) ++stats_.io_checked_sites;
        const std::string aligned = op.width == 4 ? "a & ~3u" : "a";
        line(std::format("if (G_UNLIKELY(io_range(a))) {{ {}t = {}; io_write(c, {}, {}, v, {}); }} else {{ t = {}::{}(a, v); }}", spill(false),
                         io_load_text(op.width, false, "a", false), aligned, op.width, site(), mem_, op.width == 1 ? "swpb" : "swp"));
    }
    W(op.rd, "t");
    line("}");
}

// ---------------------------------------------------------------------------------------------
// Block transfers
// ---------------------------------------------------------------------------------------------

void FunctionEmitter::emit_ldm() {
    const Op& op = cur_->op;
    const u32 n = static_cast<u32>(std::popcount(op.reglist));
    const u32 bytes = 4 * n;
    const bool has_pc = (op.reglist >> 15) & 1;
    const bool wb = op.writeback;
    if (!harvesting_) ++stats_.block_transfers;

    // The lowest address and the new base. IA: start at the base; IB: one word above; DA and DB end at / below it.
    s64 start_offset;
    if (op.up) start_offset = op.pre ? 4 : 0;
    else start_offset = op.pre ? -static_cast<s64>(bytes) : -static_cast<s64>(bytes) + 4;

    const std::string base = R(op.rn);
    std::optional<u32> kb = known(op.rn);
    std::optional<u32> kstart;
    if (kb) kstart = *kb + static_cast<u32>(start_offset);

    // Which registers a word goes to: ascending order.
    std::vector<int> regs;
    for (int r = 0; r < 16; ++r)
        if ((op.reglist >> r) & 1) regs.push_back(r);

    const bool user_bank = op.s_bit && !(op.load && has_pc);
    const bool exception_form = op.s_bit && op.load && has_pc;

    line("{");
    line(std::format("u32 b0 = {}, a = (b0 {} {}u) & ~3u;", base, start_offset < 0 ? "-" : "+", static_cast<u32>(start_offset < 0 ? -start_offset : start_offset)));
    line(std::format("u32 nb = b0 {} {}u;", op.up ? "+" : "-", bytes));

    // Writeback rules by core when the base is in the list.
    const bool base_in_list = (op.reglist >> op.rn) & 1;
    bool load_wb = wb, store_new_base_slot = false;
    if (op.load && base_in_list && wb) {
        if (arm7_ || op.mode == Mode::thumb) load_wb = false;                    // ARMv4, and Thumb on both cores: no writeback, the loaded value wins
        else load_wb = (n == 1) || regs.back() != op.rn;                         // ARMv5 in ARM state: writeback if the base is the only or not the last register
    }
    if (!op.load && base_in_list && wb && arm7_) store_new_base_slot = regs.front() != op.rn;  // ARMv4: the new base unless the base is first

    if (user_bank) {
        // The User/System bank: registers go through the context, so write back first and reload after.
        begin_sync();
        line(spill(true));
    }

    // Per-word access classification.
    const std::string span = std::format("io_span(a, {}u)", bytes - 4);
    auto word_addr = [&](u32 k) { return k == 0 ? std::string("a") : std::format("(a + {}u)", 4 * k); };
    auto const_addr = [&](u32 k) -> std::optional<u32> {
        if (!kstart) return std::nullopt;
        return (*kstart & ~3u) + 4 * k;
    };
    bool any_io_const = false, all_plain_const = kstart.has_value();
    if (kstart)
        for (u32 k = 0; k < n; ++k) {
            if (layout::is_io(*const_addr(k))) any_io_const = true;
        }
    all_plain_const = kstart && !any_io_const;

    std::vector<std::string> value_names;  // the loaded values, assigned after the transfer for a user bank or PC
    if (op.load) {
        auto load_word = [&](int reg, u32 k, bool checked_slow) {
            const std::string dest = reg == 15 ? "pcv" : user_bank ? std::format("t{}", k) : std::format("r{}", reg);
            if (checked_slow) {
                set_dest(dest, std::format("block_read(c, {}, {})", word_addr(k), site()));
            } else if (const auto ca = const_addr(k)) {
                mem_load(dest, 4, false, word_addr(k), ca);
            } else {
                set_dest(dest, std::format("{}::ld32({})", mem_, word_addr(k)));
            }
        };
        if (has_pc) line("u32 pcv;");
        if (user_bank)
            for (u32 k = 0; k < n; ++k) line(std::format("u32 t{};", k));
        if (kstart) {
            u32 k = 0;
            for (const int reg : regs) load_word(reg, k++, false);
        } else {
            if (!harvesting_) ++stats_.io_checked_sites;
            // One range test for the whole transfer; the slow path reads each word through the bus dispatcher.
            const std::string writeback = spill(false);
            std::vector<std::string> fast, slow;
            std::vector<std::string> saved;
            saved.swap(lines_);
            u32 k = 0;
            for (const int reg : regs) load_word(reg, k++, false);
            fast = lines_;
            lines_.clear();
            k = 0;
            for (const int reg : regs) load_word(reg, k++, true);
            slow = lines_;
            lines_.swap(saved);
            line(std::format("if (G_UNLIKELY({})) {{ {}{} }} else {{ {} }}", span, writeback, join(slow), join(fast)));
        }
        if (user_bank) {
            u32 k = 0;
            for (const int reg : regs) line(std::format("user_reg_set(c, {}, t{});", reg, k++));
        }
        if (user_bank) {
            line(reload_text());
            after_reload();
        }
        if (load_wb) W(op.rn, "nb");  // after a reload, which would overwrite it
        if (has_pc) {
            if (exception_form) {
                begin_exit();
                if (!harvesting_) ++stats_.exception_returns;
                line(std::format("{}return exception_return(c, pcv, {});", spill(true), site()));
            } else {
                emit_pc_write("pcv", !arm7_, std::nullopt);
            }
        }
    } else {
        std::vector<std::string> values;
        for (size_t i = 0; i < regs.size(); ++i) {
            const int reg = regs[i];
            std::string v;
            if (reg == 15) v = lit(cur_->addr + 12);
            else if (user_bank) v = std::format("user_reg_get(c, {})", reg);
            else if (reg == op.rn && store_new_base_slot) v = "nb";
            else v = R(reg);
            line(std::format("u32 v{} = {};", i, v));
        }
        auto store_word = [&](u32 k, bool slow) {
            if (slow) line(std::format("block_write(c, {}, v{}, {});", word_addr(k), k, site()));
            else if (const auto ca = const_addr(k)) mem_store(4, word_addr(k), ca, std::format("v{}", k));
            else line(std::format("{}::st32({}, v{});", mem_, word_addr(k), k));
        };
        if (wb && op.rn != 15 && !user_bank) W(op.rn, "nb");
        if (kstart) {
            for (u32 k = 0; k < n; ++k) store_word(k, false);
        } else {
            if (!harvesting_) ++stats_.io_checked_sites;
            std::vector<std::string> saved;
            saved.swap(lines_);
            for (u32 k = 0; k < n; ++k) store_word(k, false);
            const std::string fast = join(lines_);
            lines_.clear();
            for (u32 k = 0; k < n; ++k) store_word(k, true);
            const std::string slow = join(lines_);
            lines_.swap(saved);
            line(std::format("if (G_UNLIKELY({})) {{ {}{} }} else {{ {} }}", span, spill(false), slow, fast));
        }
        if (user_bank) {
            line(reload_text());
            after_reload();
            if (wb && op.rn != 15) W(op.rn, "nb");
        }
    }
    (void)all_plain_const;
    line("}");
}

// ---------------------------------------------------------------------------------------------
// Control flow
// ---------------------------------------------------------------------------------------------

void FunctionEmitter::note_unresolved_overlay(u32 target) {
    ++stats_.overlay_calls_without_candidate;
    auto& entry = stats_.overlay_targets_without_candidate[target];
    if (entry.calls++ == 0) {
        entry.first_site = std::format("{}:{:08x}", image_.label(), cur_->addr);
        entry.image = image_index_;
        entry.site = cur_->addr;
    }
}

void FunctionEmitter::emit_back_edge_check(u32 target) {
    if (!harvesting_) ++stats_.interrupt_checks_back_edge;
    line("back_edge_barrier();");
    line(std::format("if (G_UNLIKELY(c.pending)) {{ {}irq_service(c, {}); {} }}", spill(false), irq_site(target), reload_text()));
}

void FunctionEmitter::emit_goto(u32 target) {
    if (target <= cur_->addr) {
        if (!harvesting_) ++stats_.back_edges;
        emit_back_edge_check(target);
    }
    if (!harvesting_) ++stats_.internal_branches;
    if (cur_->poll >= 0 && target == polls_[cur_->poll].head) {
        const PollingLoop& p = polls_[cur_->poll];
        line(std::format("{}poll_wait(c, {}, {}, {});", spill(false), p.kind_id, lit(p.address), site()));
    }
    line(std::format("goto {};", label(target)));
}

std::string FunctionEmitter::capture_tail(const Resolved& r, u32 target, Mode mode) {
    std::vector<std::string> saved;
    saved.swap(lines_);
    const u16 dirty = running_dirty_;
    const bool fdirty = running_fdirty_;
    emit_tail(r, target, mode);
    running_dirty_ = dirty;
    running_fdirty_ = fdirty;
    const std::string text = join(lines_);
    lines_.swap(saved);
    return text;
}

void FunctionEmitter::emit_tail(const Resolved& r, u32 target, Mode mode) {
    begin_exit();
    if (test_) {
        line(std::format("{}return {};", spill(true), lit(target | (mode == Mode::thumb ? 1u : 0u))));
        return;
    }
    switch (r.kind) {
        case Resolved::Kind::function: {
            const std::string name = prog_.function_name(r.image, target);
            externs_.insert(name);
            if (!harvesting_) ++stats_.tail_calls;
            line(std::format("{}[[clang::musttail]] return {}(c);", spill(true), name));
            return;
        }
        case Resolved::Kind::overlay_stub: {
            const std::string name = overlay_stub_name(target, mode);
            line(std::format("c.jump_site = {};", site()));
            externs_.insert(name);
            if (!harvesting_) {
                ++stats_.tail_calls;
                ++stats_.overlay_stub_tail_calls;
                if (r.overlays.empty()) note_unresolved_overlay(target | (mode == Mode::thumb ? 1u : 0u));
            }
            line(std::format("{}[[clang::musttail]] return {}(c);", spill(true), name));
            return;
        }
        case Resolved::Kind::not_entry:
        case Resolved::Kind::outside:
            if (!harvesting_) (r.kind == Resolved::Kind::not_entry ? ++stats_.not_entry_stops : ++stats_.outside_stops);
            line(std::format("{}stop_not_entry(c, {}, {}, \"{}\");", spill(true), lit(target | (mode == Mode::thumb ? 1u : 0u)), site(), r.note));
            return;
    }
}

// Where a call returns to and what the caller does when the callee says otherwise.
void FunctionEmitter::emit_call_resolved(const Resolved& r, u32 target, u32 ret, bool explicit_return) {
    if (!explicit_return) W(14, lit(ret));
    if (test_) {
        begin_exit();
        line(std::format("{}return {};", spill(true), lit(target | (r.mode == Mode::thumb ? 1u : 0u))));
        return;
    }
    std::string callee;
    switch (r.kind) {
        case Resolved::Kind::function:
            callee = prog_.function_name(r.image, target);
            externs_.insert(callee);
            if (!harvesting_) ++stats_.direct_calls;
            break;
        case Resolved::Kind::overlay_stub:
            callee = overlay_stub_name(target, r.mode);
            line(std::format("c.jump_site = {};", site()));
            externs_.insert(callee);
            if (!harvesting_) {
                ++stats_.overlay_stub_calls;
                if (r.overlays.empty()) note_unresolved_overlay(target | (r.mode == Mode::thumb ? 1u : 0u));
            }
            break;
        default:
            begin_exit();
            if (!harvesting_) (r.kind == Resolved::Kind::not_entry ? ++stats_.not_entry_stops : ++stats_.outside_stops);
            line(std::format("{}stop_not_entry(c, {}, {}, \"{}\");", spill(true), lit(target | (r.mode == Mode::thumb ? 1u : 0u)), site(), r.note));
            return;
    }
    begin_sync();
    line(spill(true));
    line(std::format("u32 t = {}(c);", callee));
    line(return_check(ret, lit(target | (r.mode == Mode::thumb ? 1u : 0u))));
    line(reload_text());
    after_reload();
}

void FunctionEmitter::emit_call_dynamic(const std::string& value, u32 ret) {
    if (!harvesting_) ++stats_.indirect_calls;
    line(std::format("u32 tg = {};", value));
    W(14, lit(ret));
    begin_sync();
    line(spill(true));
    line(std::format("u32 t = dispatch_call(c, tg, {});", site()));
    line(return_check(ret));
    line(reload_text());
    after_reload();
}

std::string FunctionEmitter::return_check(u32 ret, std::string_view target) const {
    // A call through a register that comes back to the wrong address stops, except at a site listed in knowledge/hints/outer_frame_returns.tsv, whose callee leaves through an outer
    // frame (cpu/runtime.h unwind_return verifies the callee and that a native frame on this thread expects the address).
    const auto listed = prog_.outer_returns.find({image_.cpu == Cpu::arm7 ? 7 : 9, cur_->addr});
    if (listed != prog_.outer_returns.end()) return std::format("if (G_UNLIKELY(t != {})) return unwind_return(c, t, {}, {}, {}, {});", lit(ret), lit(ret), site(), target, lit(listed->second));
    return std::format("if (G_UNLIKELY(t != {})) stop_return_mismatch(c, t, {}, {});", lit(ret), lit(ret), site());
}

void FunctionEmitter::emit_continue_after_call(u32 ret) {
    // A call with an explicit return address: control continues where the callee returns to.
    const u32 k = ret & ~1u;
    const Mode mode = (ret & 1) ? Mode::thumb : Mode::arm;
    const int idx = index_at(k);
    if (idx >= 0 && insts_[idx].op.mode == mode) {
        emit_goto(k);
    } else {
        emit_tail(prog_.resolve(image_index_, k, mode), k, mode);
    }
}

void FunctionEmitter::emit_return(const std::string& value) {
    begin_exit();
    if (!harvesting_) ++stats_.returns;
    line(std::format("{}return {};", spill(true), value));
}

// Where a target the emitter cannot prove comes from (the queue: knowledge/transfer_classes.tsv).
std::pair<std::string, std::string> FunctionEmitter::origin_of(u32 reg, size_t index, int depth) {
    if (depth > 4) return {"unknown", "a chain of moves"};
    auto bit = [](u32 r) { return static_cast<u16>(1u << r); };
    // Walk back through the instructions that fall into each other.
    for (size_t k = index; k-- > 0;) {
        const Inst& in = insts_[k];
        if (index - k > 40) return {"unknown", "no definition within 40 instructions"};
        if (!in.falls || in.addr + in.insn->size != insts_[k + 1].addr || labels_.contains(insts_[k + 1].addr))
            return {"unknown", "multiple paths or a break in control flow"};
        const u16 writes = in.insn->writes;
        if (in.insn->flow == Flow::call || in.insn->flow == Flow::indirect_call) {
            if (reg <= 3 || reg == 12) return {"call_result", std::format("r{} after the call at 0x{:08x}", reg, in.addr)};
        }
        if (writes & bit(reg)) {
            const Op& op = in.op;
            if (in.insn->conditional() && op.cond != insts_[index].op.cond) return {"unknown", "conditional register definition"};
            if (op.kind == Kind::dp && op.opcode == kMov && !op.imm_operand && !op.reg_shift && op.shift_amount == 0 && !op.rrx) return origin_of(op.rm, k, depth + 1);
            if (op.kind == Kind::ldst && op.load && op.width == 4 && op.rd == reg) {
                if (in.insn->literal) return {"constant", "a literal"};
                const s32 offset = !op.pre ? 0 : static_cast<s32>(op.imm) * (op.up ? 1 : -1);
                if (op.rn == 13) return {"stack_slot", op.pre && op.offset_register ? "[sp, register offset]" : std::format("[sp, #{}] (a spilled pointer)", offset)};
                const std::optional<u32> base = (in.cs.known >> op.rn) & 1 ? std::optional<u32>(in.cs.value[op.rn]) : std::nullopt;
                if (base && (!op.offset_register || !op.pre)) {
                    const u32 address = *base + static_cast<u32>(offset);
                    const auto value = prog_.word_at(image_index_, address);
                    const bool in_image = value.has_value() && address >= image_.base && address - image_.base < image_.size;
                    std::string entry;
                    if (value && in_image) {
                        const int target_image = prog_.set->find(image_.cpu, *value & ~1u, image_index_);
                        if (target_image >= 0 && prog_.find(target_image, *value & ~1u)) entry = " (a function entry)";
                    }
                    return {"static_pointer", std::format("the word at 0x{:08x}{}", address, value && in_image ? std::format(" holds 0x{:08x}{}", *value, entry) : " (writable memory)")};
                }
                if (base && op.offset_register) {
                    u32 run = 0;
                    for (u32 a = *base;; a += 4) {
                        const auto w = prog_.word_at(image_index_, a);
                        if (!w || a < image_.base || a - image_.base >= image_.size) break;
                        const int ti = prog_.set->find(image_.cpu, *w & ~1u, image_index_);
                        if (ti < 0 || !prog_.find(ti, *w & ~1u)) break;
                        ++run;
                    }
                    return {"pointer_table", std::format("indexed from 0x{:08x}: {} function entries in a row", *base, run)};
                }
                // An object's field: is the base an argument the function never wrote?
                bool written_before = false;
                for (size_t q = 0; q < k && !written_before; ++q) written_before = (insts_[q].insn->writes & bit(op.rn)) != 0;
                if (!written_before && op.rn <= 3) return {"argument_field", std::format("[r{}, #{}] of the argument in r{} (a callback or virtual call)", op.rn, offset, op.rn)};
                return {"object_field", std::format("[r{}, #{}]{}", op.rn, offset, op.pre && op.offset_register ? " (indexed)" : "")};
            }
            return {"computed", std::format("r{} is computed by {}", reg, kind_name(op))};
        }
    }
    if (reg <= 3) return {"argument", std::format("r{} as the caller passed it (a function pointer parameter)", reg)};
    return {"inherited_register", std::format("r{} as the caller left it", reg)};
}

void FunctionEmitter::note_dynamic_transfer(const std::string& kind, bool constant_target) {
    if (harvesting_) return;
    TransferRecord t;
    t.image = image_index_;
    t.address = cur_->addr;
    t.mode = cur_->op.mode;
    t.kind = kind;
    const Op& op = cur_->op;
    const size_t index = static_cast<size_t>(cur_ - insts_.data());
    if (constant_target) {
        t.target = "constant_not_a_function";
        t.detail = "a proven constant that is no function entry";
    } else if (op.kind == Kind::bx || op.kind == Kind::blx_reg) {
        std::tie(t.target, t.detail) = origin_of(op.rm, index, 0);
    } else if (op.kind == Kind::dp && op.opcode == kMov && !op.imm_operand && !op.reg_shift && !op.rrx && !op.shift_amount) {
        std::tie(t.target, t.detail) = origin_of(op.rm, index, 0);
    } else if (op.kind == Kind::ldst) {
        t.target = "load_into_pc";
        t.detail = std::format("LDR PC, [r{}{}]", op.rn, !op.pre ? "" : op.offset_register ? ", r..." : std::format(", #{}{}", op.up ? "" : "-", op.imm));
    } else if (op.kind == Kind::ldm) {
        t.target = "load_into_pc";
        t.detail = "LDM into PC";
    } else {
        t.target = "computed";
        t.detail = std::string(kind_name(op));
    }
    ++stats_.transfer_classes[t.target];
    stats_.transfers.push_back(std::move(t));
}

void FunctionEmitter::emit_jump_dynamic(const std::string& value) {
    begin_exit();
    if (test_) {
        line(std::format("u32 tg = {};", value));
        line(std::format("{}return tg;", spill(true)));
        return;
    }
    if (!harvesting_) ++stats_.indirect_tail_calls;
    line(std::format("c.jump_target = {}; c.jump_site = {}; {}[[clang::musttail]] return dispatch_jump(c);", value, site(), spill(true)));
}

// A transfer to a computed address. `call`: the CPU returns to `ret` (the return address with the Thumb bit).
void FunctionEmitter::emit_transfer(const std::string& value, const std::optional<u32>& constant, bool call, u32 ret) {
    if (test_) {  // the target and, for a call, the return address in R14: what the instruction does
        line("{");
        line(std::format("u32 tg = {};", value));
        if (call) W(14, lit(ret));
        begin_exit();
        line(std::format("{}return tg;", spill(true)));
        line("}");
        return;
    }
    const auto rp = prog_.return_points[image_index_].find(cur_->addr);
    const bool explicit_return = !call && rp != prog_.return_points[image_index_].end();
    if (call || explicit_return) {
        const u32 return_to = call ? ret : rp->second;
        if (explicit_return && !harvesting_) ++stats_.return_point_calls;
        if (constant) {
            const Mode m = (*constant & 1) ? Mode::thumb : Mode::arm;
            const u32 t = *constant & ~1u;
            const Resolved r = prog_.resolve(image_index_, t, m);
            if (r.kind == Resolved::Kind::function || r.kind == Resolved::Kind::overlay_stub) {
                if (!harvesting_) ++stats_.constant_indirect;
                if (explicit_return) {
                    // The callee returns to the constant LR, which need not be the next instruction.
                    line("{");
                    emit_call_resolved(r, t, return_to, true);
                    emit_continue_after_call(return_to);
                    line("}");
                } else {
                    emit_call_resolved(r, t, return_to, false);
                }
                return;
            }
        }
        line("{");
        if (explicit_return) {
            note_dynamic_transfer("indirect call (explicit return address)", constant.has_value());
            line(std::format("u32 tg = {};", value));
            begin_sync();
            if (!harvesting_) ++stats_.indirect_calls;
            line(spill(true));
            line(std::format("u32 t = dispatch_call(c, tg, {});", site()));
            line(return_check(return_to));
            line(reload_text());
            after_reload();
            emit_continue_after_call(return_to);
        } else {
            note_dynamic_transfer("indirect call", constant.has_value());
            emit_call_dynamic(value, return_to);
        }
        line("}");
        return;
    }
    if (constant) {
        const Mode m = (*constant & 1) ? Mode::thumb : Mode::arm;
        const u32 t = *constant & ~1u;
        const int idx = index_at(t);
        if (idx >= 0 && insts_[idx].op.mode == m && std::ranges::find(cur_->succ, idx) != cur_->succ.end()) {
            if (!harvesting_) ++stats_.constant_indirect;
            emit_goto(t);
            return;
        }
        const Resolved r = prog_.resolve(image_index_, t, m);
        if (r.kind == Resolved::Kind::function || r.kind == Resolved::Kind::overlay_stub) {
            if (!harvesting_) ++stats_.constant_indirect;
            emit_tail(r, t, m);
            return;
        }
    }
    note_dynamic_transfer("indirect branch", constant.has_value());
    emit_jump_dynamic(value);
}

// Writes the PC with `value` (a named u32): returns, jumps and calls by the instruction's flow.
void FunctionEmitter::emit_pc_write(const std::string& value, bool interwork, const std::optional<u32>& constant) {
    const Insn& insn = *cur_->insn;
    const Op& op = cur_->op;
    std::string v = value;
    std::optional<u32> k = constant;
    if (interwork) {
        v = std::format("exchange_target({})", value);
        if (k) k = load_pc_target(Isa::v5te, op.mode, *k);
    } else {
        // No exchange: ARM state aligns to a word, Thumb to a halfword and stays Thumb.
        const bool thumb = op.mode == Mode::thumb;
        v = thumb ? std::format("(({} & ~1u) | 1u)", value) : std::format("({} & ~3u)", value);
        if (k) k = thumb ? ((*k & ~1u) | 1u) : (*k & ~3u);
    }
    switch (insn.flow) {
        case Flow::ret:
            emit_return(v);
            return;
        case Flow::indirect_call:
            emit_transfer(v, k, true, return_address());
            return;
        default:
            emit_transfer(v, k, false, 0);
            return;
    }
}

void FunctionEmitter::emit_table(const std::string& index) {
    const auto it = prog_.tables[image_index_].find(cur_->addr);
    if (test_ || it == prog_.tables[image_index_].end()) {
        // A table the exploration could not bound: the computed address goes through the dispatch table (and misses
        // unless it is a function entry), which names it.
        const Op& op = cur_->op;
        note_dynamic_transfer("unbounded table", false);
        if (op.kind == Kind::ldst) {
            line("{");
            line(std::format("u32 a = {} + ({} << 2), v;", lit(op.pc), index));
            mem_load("v", 4, false, "a", std::nullopt);
            emit_jump_dynamic(arm7_ ? "(v & ~3u)" : "exchange_target(v)");
            line("}");
        } else emit_jump_dynamic(std::format("({} + ({} << 2))", lit(op.pc), index));
        return;
    }
    const TableInfo& ti = it->second;
    if (!harvesting_) {
        ++stats_.jump_table_switches;
        stats_.jump_table_cases += ti.entries;
    }
    begin_exit();  // the default case and the tail-call cases write back
    line(std::format("switch ({}) {{", index));
    const u32 table = cur_->addr + 8;
    for (u32 k = 0; k < ti.entries; ++k) {
        u32 target;
        Mode mode = Mode::arm;
        if (ti.kind == TableKind::arm_add_pc) {
            target = table + 4 * k;
        } else {
            const auto w = prog_.word_at(image_index_, table + 4 * k);
            if (!w) continue;
            target = load_pc_target(image_.isa(), cur_->op.mode, *w);
            mode = (target & 1) ? Mode::thumb : Mode::arm;
            target &= ~1u;
        }
        const int idx = index_at(target);
        if (idx >= 0 && insts_[idx].op.mode == mode) {
            line(std::format("case {}:", k));
            emit_goto(target);
        } else {
            line(std::format("case {}: {}", k, capture_tail(prog_.resolve(image_index_, target, mode), target, mode)));
        }
    }
    line(std::format("default: {}stop_jump_table(c, {}, {}, {});", spill(false), index, ti.entries, site()));
    line("}");
}

void FunctionEmitter::emit_b() {
    const Op& op = cur_->op;
    if (inside(op.target, op.target_mode)) {
        emit_goto(op.target);
        return;
    }
    emit_tail(test_ ? Resolved{} : prog_.resolve(image_index_, op.target, op.target_mode), op.target, op.target_mode);
}

void FunctionEmitter::emit_bl() {
    const Op& op = cur_->op;
    Resolved r = prog_.resolve(image_index_, op.target, op.target_mode);
    if (test_) r.mode = op.target_mode;
    emit_call_resolved(r, op.target, return_address(), false);
}

void FunctionEmitter::emit_bx() {
    const Op& op = cur_->op;
    const Insn& insn = *cur_->insn;
    if (insn.flow == Flow::branch) {  // BX PC: a jump to the aligned PC in ARM state
        const u32 target = op.pc & ~3u;
        if (inside(target, Mode::arm)) emit_goto(target);
        else emit_tail(test_ ? Resolved{} : prog_.resolve(image_index_, target, Mode::arm), target, Mode::arm);
        return;
    }
    emit_pc_write(R(op.rm), true, known(op.rm));
}

void FunctionEmitter::emit_blx_reg() {
    const Op& op = cur_->op;
    emit_pc_write(R(op.rm), true, known(op.rm));
}

// ---------------------------------------------------------------------------------------------
// PSR transfers, SWI and coprocessors
// ---------------------------------------------------------------------------------------------

void FunctionEmitter::emit_psr() {
    const Op& op = cur_->op;
    if (!harvesting_) ++stats_.psr_transfers;
    if (op.kind == Kind::mrs) {
        if (op.spsr) {
            W(op.rd, "c.spsr");
        } else {
            flag_use(kAllFlags);
            W(op.rd, std::format("{} | c.cpsr", pack_flags()));
        }
        return;
    }
    u32 field_mask = 0;
    if (op.mask & 1) field_mask |= 0x000000FF;
    if (op.mask & 2) field_mask |= 0x0000FF00;
    if (op.mask & 4) field_mask |= 0x00FF0000;
    if (op.mask & 8) field_mask |= 0xFF000000;
    const std::string value = op.imm_operand ? lit(op.imm) : R(op.rm);
    if (op.spsr) {
        line(std::format("c.spsr = (c.spsr & ~{}) | ({} & {});", lit(field_mask), value, lit(field_mask)));
        return;
    }
    if (op.mask == 8 || op.mask == 0 || (op.mask & 1) == 0) {  // flags only (the x and s fields are reserved)
        if (op.mask & 8) {
            flag_def(kAllFlags);
            line("{");
            line(std::format("u32 v = {};", value));
            line(arm7_ ? "nf = (v >> 31) & 1; zf = (v >> 30) & 1; cf = (v >> 29) & 1; vf = (v >> 28) & 1;"  // the ARM7TDMI has no Q flag: bit 27 is reserved
                       : "nf = (v >> 31) & 1; zf = (v >> 30) & 1; cf = (v >> 29) & 1; vf = (v >> 28) & 1; qf = (v >> 27) & 1;");
            line("}");
        }
        return;
    }
    // A write to the control field changes the mode and the interrupt masks: the banked registers swap in a helper.
    if (!harvesting_) ++stats_.mode_changes;
    flag_def(kAllFlags);
    line("{");
    line(std::format("u32 v = {};", value));
    begin_sync();
    line(spill(true));
    line(std::format("msr_cpsr(c, {}, v, {}); {}", op.mask, site(), reload_text()));
    after_reload();
    line("}");
}

void FunctionEmitter::emit_swi() {
    const Op& op = cur_->op;
    if (!harvesting_) {
        ++stats_.swi_sites;
        const u32 called = swi_called(op.swi_number, op.comment);
        const std::string_view name = swi_name(arm7_ ? Cpu::arm7 : Cpu::arm9, called);
        ++stats_.swi_by_number[std::format("{} 0x{:02x} {}", arm7_ ? "arm7" : "arm9", called, name)];
    }
    begin_sync();
    line(spill(true));
    line(std::format("guest_swi(c, {}, {}, {}); {}", op.swi_number, op.comment, site(), reload_text()));
    after_reload();
}

void FunctionEmitter::emit_cop() {
    const Op& op = cur_->op;
    if (arm7_ || op.cp != 15 || !op.cop_transfer) {
        begin_exit();
        if (!harvesting_) stats_.unsupported.push_back({image_index_, cur_->addr, op.mode, op.word, std::format("coprocessor instruction for p{}", op.cp)});
        line(std::format("{}stop_coprocessor(c, {}, 0x{:x}u);", spill(true), site(), op.word));
        return;
    }
    const u32 id = cp15_op(op.opc1, op.crn, op.crm, op.opc2);
    if (!harvesting_) {
        ++stats_.cp15_sites;
        ++stats_.cp15_by_op[std::format("{} c{} c{} {} opc1={}", op.cop_read ? "mrc" : "mcr", op.crn, op.crm, op.opc2, op.opc1)];
    }
    if (!op.cop_read) {
        const u32 crm = op.crm, opc2 = op.opc2;
        if (op.crn == 7 && op.opc1 == 0) {
            const bool wait = (crm == 0 && opc2 == 4) || (crm == 8 && opc2 == 2);
            if (wait) {
                begin_sync();
                line(spill(true));
                line(std::format("cp15_wait(c, {}); {}", site(), reload_text()));
                after_reload();
                return;
            }
            // Host memory is coherent, but the runtime still checks privilege and the cache command.
            if (!harvesting_) ++stats_.cp15_noops;
        }
        line("{");
        line(std::format("u32 v = {};", R(op.rd)));
        begin_sync();
        line(spill(true));
        line(std::format("cp15_mcr(c, 0x{:x}u, v, {});", id, site()));
        line("}");
        return;
    }
    if (op.rd == 15) {  // MRC to the flags
        line("{");
        begin_sync();
        line(spill(true));
        flag_def(kN | kZ | kC | kV);
        line(std::format("u32 v = cp15_mrc(c, 0x{:x}u, {});", id, site()));
        line("nf = (v >> 31) & 1; zf = (v >> 30) & 1; cf = (v >> 29) & 1; vf = (v >> 28) & 1;");
        line("}");
        return;
    }
    begin_sync();
    line(spill(true));
    W(op.rd, std::format("cp15_mrc(c, 0x{:x}u, {})", id, site()));
}

}  // namespace ndogs::emit
