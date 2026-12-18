#include "cpu/cpu_cases.h"

#include <bit>
#include <cstring>

namespace ndogs {

int find_image(const ImageSet& images, u32 cpu, int overlay, u32 address) {
    for (size_t i = 0; i < images.images.size(); ++i) {
        const Image& im = images.images[i];
        if ((im.cpu == Cpu::arm9) != (cpu == 9) || !im.code()) continue;
        if (overlay >= 0 ? im.overlay != overlay : im.overlay >= 0) continue;
        if (im.contains(address)) return static_cast<int>(i);
    }
    return -1;
}

bool describe_test(const ImageSet& images, const InsnTest& t, TestDesc& d) {
    const int index = find_image(images, t.cpu, t.overlay, t.address);
    if (index < 0) return false;
    const Image& im = images.images[index];
    if ((t.size != 4 && !(t.thumb && t.size == 2)) || t.size > im.size - (t.address - im.base)) return false;
    d.test = &t;
    d.image = index;
    d.cpu = t.cpu;
    d.thumb = t.thumb != 0;
    // From the test's word: a probe's differs from the image's.
    u8 bytes[4];
    std::memcpy(bytes, &t.word, 4);
    d.insn = decode(std::span<const u8>(bytes, t.size), t.address, t.address, d.thumb ? Mode::thumb : Mode::arm, im.isa());
    if (d.insn.flow == Flow::undefined || d.insn.size != t.size) return false;
    d.op = decode_op(d.insn, im.isa());
    const Op& op = d.op;
    d.code_base = (t.address & ~0xFFFu) - 0x1000;
    d.memory = (op.kind == Kind::ldst && (op.rn != 15 || op.offset_register)) || op.kind == Kind::ldm || op.kind == Kind::swp;
    d.stores = (op.kind == Kind::ldst && !op.load) || (op.kind == Kind::ldm && !op.load) || op.kind == Kind::swp || (op.kind == Kind::ldst && op.rn == 15);
    const bool exception_form = (op.kind == Kind::dp && op.s && op.rd == 15 && !(op.opcode >= kTst && op.opcode <= kCmn)) || (op.kind == Kind::ldm && op.load && op.s_bit && ((op.reglist >> 15) & 1));
    const bool user_bank = op.kind == Kind::ldm && op.s_bit && !exception_form;
    const bool psr = (op.kind == Kind::msr || op.kind == Kind::mrs);
    d.privileged = exception_form || user_bank || (psr && op.spsr);
    d.full = exception_form || user_bank || (op.kind == Kind::msr && !op.spsr);
    u64 seed = 0x9E3779B97F4A7C15ull ^ (u64{t.address} * 0xBF58476D1CE4E5B9ull) ^ (u64{t.word} * 0x94D049BB133111EBull) ^ (u64{t.cpu} << 56);
    seed ^= seed >> 31;
    d.seed = seed ? seed : 1;
    return true;
}

u32 arch_reg(const ArchState& s, u32 n) {
    const u32 mode = s.cpsr & kModeMask;
    const int bank = bank_index(mode);
    if (n < 8) return s.r[n];
    if (n < 13) return mode == kModeFiq ? s.fiq_r8_12[n - 8] : s.usr_r8_12[n - 8];
    if (n == 13) return s.sp[bank];
    if (n == 14) return s.lr[bank];
    return s.pc;
}

void arch_set_reg(ArchState& s, u32 n, u32 value) {
    const u32 mode = s.cpsr & kModeMask;
    const int bank = bank_index(mode);
    if (n < 8) s.r[n] = value;
    else if (n < 13) (mode == kModeFiq ? s.fiq_r8_12 : s.usr_r8_12)[n - 8] = value;
    else if (n == 13) s.sp[bank] = value;
    else if (n == 14) s.lr[bank] = value;
}

u32 random_word(Rng& rng) {
    static constexpr u32 kHard[] = {0, 1, 2, 3, 4, 7, 8, 0x1F, 0x20, 0x21, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFF, 0xFFFFFFFE,
                                    0xFFFF0000, 0x0000FFFF, 0x55555555, 0xAAAAAAAA, 0x12345678, 0x80008000, 0x7FFF7FFF, 0x00018000, 0xFFFF8000};
    const u32 pick = rng.below(100);
    if (pick < 40) return kHard[rng.below(sizeof kHard / sizeof kHard[0])];
    if (pick < 55) return rng.word() & 0xFF;
    if (pick < 62) return rng.word() & 0xFFFF;
    if (pick < 70) return 0u - (rng.word() & 0xFF);
    return rng.word();
}

namespace {

u32 shifted(u32 m, Shift shift, u32 amount, bool rrx, bool carry) {
    if (rrx) return (static_cast<u32>(carry) << 31) | (m >> 1);
    if (amount == 0) return m;
    switch (shift) {
        case Shift::lsl: return amount >= 32 ? 0u : m << amount;
        case Shift::lsr: return amount >= 32 ? 0u : m >> amount;
        case Shift::asr: return static_cast<u32>(static_cast<s32>(m) >> (amount >= 32 ? 31 : amount));
        case Shift::ror: return std::rotr(m, static_cast<int>(amount & 31));
    }
    return m;
}

constexpr u32 kModes[] = {kModeUsr, kModeFiq, kModeIrq, kModeSvc, kModeAbt, kModeUnd, kModeSys};

u32 pick_mode(Rng& rng, const TestDesc& d) {
    if (d.privileged) {
        static constexpr u32 kPrivileged[] = {kModeFiq, kModeIrq, kModeSvc, kModeAbt, kModeUnd};
        // A user bank transfer with writeback writes the base of the running mode, which FIQ banks for r8-r12.
        if (d.op.kind == Kind::ldm && d.op.s_bit && d.op.writeback) return kPrivileged[1 + rng.below(4)];
        return kPrivileged[rng.below(5)];
    }
    static constexpr u32 kWeighted[] = {kModeSys, kModeSys, kModeSys, kModeSvc, kModeSvc, kModeSvc, kModeIrq, kModeIrq, kModeFiq, kModeFiq, kModeAbt, kModeUnd, kModeUsr, kModeUsr};
    return kWeighted[rng.below(sizeof kWeighted / sizeof kWeighted[0])];
}

u32 random_spsr(Rng& rng, u32 cpu) {
    u32 v = (rng.word() & (cpu == 9 ? 0xF80000C0u : 0xF00000C0u)) | kModes[rng.below(7)];
    if (rng.chance(30)) v |= kCpsrT;
    return v;
}

}  // namespace

bool condition_passes(u32 cond, u32 cpsr) {
    const bool n = (cpsr >> 31) & 1, z = (cpsr >> 30) & 1, c = (cpsr >> 29) & 1, v = (cpsr >> 28) & 1;
    switch (cond) {
        case 0: return z;
        case 1: return !z;
        case 2: return c;
        case 3: return !c;
        case 4: return n;
        case 5: return !n;
        case 6: return v;
        case 7: return !v;
        case 8: return c && !z;
        case 9: return !c || z;
        case 10: return n == v;
        case 11: return n != v;
        case 12: return !z && n == v;
        case 13: return z || n != v;
        default: return true;
    }
}

u32 effective_address(const Op& op, const ArchState& s) {
    const u32 base = op.rn == 15 ? op.pc_base : arch_reg(s, op.rn);
    const u32 off = op.offset_register ? shifted(op.rm == 15 ? op.pc : arch_reg(s, op.rm), op.shift, op.shift_amount, op.rrx, (s.cpsr & kFlagC) != 0) : op.imm;
    return op.pre ? (op.up ? base + off : base - off) : base;
}

bool may_misalign(const Op& op) {
    switch (op.kind) {
        case Kind::ldst:
            if (op.rn == 15 || (op.width != 2 && op.width != 4 && op.width != 8)) return false;
            if (op.offset_register && op.rm == op.rn) return false;
            if (!op.load && op.rd == op.rn) return false;
            if (op.width == 8) return op.rd != op.rn && op.rd + 1 != op.rn;
            return op.rd != 15;
        case Kind::swp: return op.width == 4 && op.rn != op.rm;
        case Kind::ldm: return !op.s_bit && !((op.reglist >> op.rn) & 1) && !((op.reglist >> 15) & 1);
        default: return false;
    }
}

bool make_case(Rng& rng, const TestDesc& d, Case& k) {
    ArchState& s = k.in;
    s = ArchState{};
    const Op& op = d.op;
    for (u32& v : s.r) v = random_word(rng);
    for (u32& v : s.usr_r8_12) v = random_word(rng);
    for (u32& v : s.fiq_r8_12) v = random_word(rng);
    for (int b = 0; b < kBankCount; ++b) {
        s.sp[b] = random_word(rng);
        s.lr[b] = random_word(rng);
        s.spsr[b] = b == 0 ? 0 : random_spsr(rng, d.cpu);
    }
    const u32 mode = pick_mode(rng, d);
    // N Z C V from random bits; Q only where the core has it.
    u32 flags = rng.word() & (d.cpu == 9 ? 0xF8000000u : 0xF0000000u);
    s.cpsr = flags | mode | (rng.chance(50) ? kCpsrI : 0) | (rng.chance(50) ? kCpsrF : 0) | (d.thumb ? kCpsrT : 0);
    s.pc = d.test->address;
    const bool carry = (s.cpsr & kFlagC) != 0;
    // Shifts by register: the amounts the shifter treats specially.
    if (op.kind == Kind::dp && op.reg_shift && op.rs != 15) {
        static constexpr u32 kAmounts[] = {0, 1, 2, 15, 16, 31, 32, 33, 63, 64, 100, 127, 128, 255, 256, 257, 0x1FF, 0x100, 0xFFFFFF20};
        arch_set_reg(s, op.rs, rng.chance(65) ? kAmounts[rng.below(sizeof kAmounts / sizeof kAmounts[0])] : random_word(rng));
    }
    // Memory contents.
    for (size_t i = 0; i < kWindowSize; i += 8) {
        const u64 v = rng.next();
        std::memcpy(k.window.data() + i, &v, 8);
    }
    auto window_address = [&](u32 bytes) { return kWindowBase + 0x100 + rng.below(kWindowSize - 0x200 - bytes); };
    auto put_word = [&](u32 address, u32 value) { std::memcpy(k.window.data() + (address - kWindowBase), &value, 4); };

    // Where a branch lands: bit 0 selects the state, and bits 1:0 of an ARM target are zero.
    auto interwork_target = [&](u32 v) { return rng.chance(50) ? (v & ~3u) : (v | 1u); };

    if (op.kind == Kind::bx || op.kind == Kind::blx_reg) {
        if (op.rm != 15) arch_set_reg(s, op.rm, interwork_target(arch_reg(s, op.rm)));
    } else if (op.kind == Kind::dp && op.rd == 15 && !op.s && op.opcode == kMov && !op.imm_operand && !op.reg_shift && op.shift_amount == 0 && !op.rrx && op.rm != 15) {
        arch_set_reg(s, op.rm, arch_reg(s, op.rm) & (d.thumb ? ~1u : ~3u));
    } else if (op.kind == Kind::msr && !op.imm_operand) {
        u32 v = random_word(rng);
        if (rng.chance(88)) v = (v & ~kModeMask) | kModes[rng.below(7)];
        arch_set_reg(s, op.rm, v);
    } else if (op.kind == Kind::ldst) {
        const u32 width = op.width;
        u32 target = window_address(16);
        if (width == 4 && !(may_misalign(op) && rng.chance(35))) target &= ~3u;
        else if (width == 2 && !(may_misalign(op) && rng.chance(35))) target &= ~1u;
        else if (width == 8) {  // doubleword transfers: 8-aligned or word-aligned (GBATEK: seems okay on the NDS), sometimes not even that
            target &= rng.chance(50) ? ~7u : ~3u;
            if (may_misalign(op) && rng.chance(30)) target += 1 + rng.below(3);
        }
        if (op.rn == 15) {
            if (op.offset_register && !op.rrx && op.shift_amount == 0 && op.pre)
                arch_set_reg(s, op.rm, op.up ? target - op.pc_base : op.pc_base - target);
            return true;
        }
        const bool same = op.offset_register && op.rm == op.rn;
        u32 off = op.imm;
        u32 base = 0;
        bool placed = false;
        if (!op.offset_register) {
            base = op.pre ? (op.up ? target - off : target + off) : target;
            placed = true;
        } else if (!same) {
            u32 m = op.rm == 15 ? op.pc : random_word(rng);
            if (op.rm != 15 && rng.chance(60)) m &= 0xFFF;  // keep the index small so the base is a window address
            off = shifted(m, op.shift, op.shift_amount, op.rrx, carry);
            arch_set_reg(s, op.rm, m);
            base = op.pre ? (op.up ? target - off : target + off) : target;
            placed = true;
        } else {
            // The base is also the index: search around the algebraic solution for an address in the window.
            const u32 lo = kWindowBase + 0x100, hi = kWindowBase + kWindowSize - 0x110;
            const u32 amount = op.rrx ? 0 : op.shift_amount;
            for (u32 guess : {target / (1 + (amount < 32 ? (1u << amount) : 0)), target / (amount < 32 && amount ? (1u << amount) - 1 : 1), 0u - target / (amount < 32 && amount ? (1u << amount) - 1 : 1), target / 2,
                              static_cast<u32>((static_cast<u64>(target) << amount) / ((1ull << amount) + 1)), static_cast<u32>((static_cast<u64>(target) << amount) / ((1ull << amount) - (amount ? 1 : 0) + (amount ? 0 : 1)))}) {
                for (int delta = -4; delta <= 4 && !placed; ++delta) {
                    const u32 m = guess + static_cast<u32>(delta);
                    const u32 o = shifted(m, op.shift, op.shift_amount, op.rrx, carry);
                    const u32 ea = op.pre ? (op.up ? m + o : m - o) : m;
                    if (ea >= lo && ea <= hi && !(ea & (std::min(width, 4u) - 1))) {
                        target = ea;
                        base = m;
                        placed = true;
                    }
                }
                if (placed) break;
            }
            if (!placed) return false;
        }
        arch_set_reg(s, op.rn, base);
        if (op.load && op.rd == 15) put_word(target & ~3u, random_word(rng) & ~2u);
    } else if (op.kind == Kind::ldm) {
        const u32 n = static_cast<u32>(std::popcount(op.reglist));
        const u32 bytes = 4 * n;
        u32 start = (window_address(bytes) + 3) & ~3u;
        if (start + bytes > kWindowBase + kWindowSize - 0x80) start = kWindowBase + 0x200;
        u32 base = op.up ? (op.pre ? start - 4 : start) : (op.pre ? start + bytes : start + bytes - 4);
        if (may_misalign(op) && rng.chance(25)) base += 1 + rng.below(3);  // the low bits of the base are ignored
        arch_set_reg(s, op.rn, base);
        if (op.load && ((op.reglist >> 15) & 1)) put_word(start + 4 * (n - 1), random_word(rng) & ~2u);
    } else if (op.kind == Kind::swp) {
        u32 target = window_address(8);
        if (!(may_misalign(op) && rng.chance(35))) target &= ~3u;
        arch_set_reg(s, op.rn, target);
    }
    return true;
}

}  // namespace ndogs
