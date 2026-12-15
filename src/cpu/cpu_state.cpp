#include "cpu/cpu_state.h"

#include <format>

#include "cpu/runtime.h"

namespace ndogs {

bool valid_mode(u32 mode) {
    switch (mode & kModeMask) {
        case kModeUsr: case kModeFiq: case kModeIrq: case kModeSvc: case kModeAbt: case kModeUnd: case kModeSys: return true;
        default: return false;
    }
}

void arch_to_context(const ArchState& s, Context& c, u32 cpu) {
    context_init(c, cpu);
    const u32 mode = s.cpsr & kModeMask;
    const int bank = bank_index(mode);
    const bool fiq = mode == kModeFiq;
    for (int i = 0; i < 8; ++i) c.r[i] = s.r[i];
    for (int i = 0; i < 5; ++i) {
        c.r[8 + i] = fiq ? s.fiq_r8_12[i] : s.usr_r8_12[i];
        c.usr_r8_12[i] = s.usr_r8_12[i];
        c.fiq_r8_12[i] = s.fiq_r8_12[i];
    }
    for (int k = 0; k < kBankCount; ++k) {
        c.bank_sp[k] = s.sp[k];
        c.bank_lr[k] = s.lr[k];
        c.bank_spsr[k] = s.spsr[k];
    }
    c.r[13] = s.sp[bank];
    c.r[14] = s.lr[bank];
    c.spsr = s.spsr[bank];
    c.flags = s.cpsr & kFlagsMask;
    c.cpsr = s.cpsr & (kCpsrI | kCpsrF | kModeMask);
}

ArchState arch_from_context(const Context& c, u32 pc) {
    ArchState s;
    const u32 mode = c.cpsr & kModeMask;
    const int bank = bank_index(mode);
    const bool fiq = mode == kModeFiq;
    for (int i = 0; i < 8; ++i) s.r[i] = c.r[i];
    for (int i = 0; i < 5; ++i) {
        s.usr_r8_12[i] = fiq ? c.usr_r8_12[i] : c.r[8 + i];
        s.fiq_r8_12[i] = fiq ? c.r[8 + i] : c.fiq_r8_12[i];
    }
    for (int k = 0; k < kBankCount; ++k) {
        s.sp[k] = c.bank_sp[k];
        s.lr[k] = c.bank_lr[k];
        s.spsr[k] = c.bank_spsr[k];
    }
    s.sp[bank] = c.r[13];
    s.lr[bank] = c.r[14];
    s.spsr[bank] = c.spsr;
    s.cpsr = c.flags | c.cpsr | ((pc & 1) ? kCpsrT : 0);
    s.pc = pc;
    return s;
}

void arch_compare(const ArchState& ref, const ArchState& act, bool full, u32 cpu, std::vector<std::string>& out) {
    auto word = [&](const char* name, int index, u32 a, u32 b) {
        if (a == b) return;
        out.push_back(index < 0 ? std::format("{} 0x{:08x} != 0x{:08x}", name, a, b) : std::format("{}{} 0x{:08x} != 0x{:08x}", name, index, a, b));
    };
    for (int i = 0; i < 8; ++i) word("r", i, ref.r[i], act.r[i]);
    // The bits both cores define: N Z C V, Q (ARM9 only), I, F, T and the mode. Bits 26 to 8 are reserved and read back as the core likes.
    const u32 psr_mask = cpu == 9 ? 0xF80000FFu : 0xF00000FFu;
    const u32 mode = ref.cpsr & kModeMask;
    const int bank = bank_index(mode);
    const bool fiq = mode == kModeFiq;
    if (full) {
        for (int i = 0; i < 5; ++i) {
            word("usr.r", 8 + i, ref.usr_r8_12[i], act.usr_r8_12[i]);
            word("fiq.r", 8 + i, ref.fiq_r8_12[i], act.fiq_r8_12[i]);
        }
        for (int k = 0; k < kBankCount; ++k) {
            word(std::format("sp[{}]", kBankModes[k]).c_str(), -1, ref.sp[k], act.sp[k]);
            word(std::format("lr[{}]", kBankModes[k]).c_str(), -1, ref.lr[k], act.lr[k]);
            if (k != 0) word(std::format("spsr[{}]", kBankModes[k]).c_str(), -1, ref.spsr[k] & psr_mask, act.spsr[k] & psr_mask);
        }
    } else {
        for (int i = 0; i < 5; ++i) word("r", 8 + i, fiq ? ref.fiq_r8_12[i] : ref.usr_r8_12[i], fiq ? act.fiq_r8_12[i] : act.usr_r8_12[i]);
        word("sp", -1, ref.sp[bank], act.sp[bank]);
        word("lr", -1, ref.lr[bank], act.lr[bank]);
        if (bank != 0) word("spsr", -1, ref.spsr[bank] & psr_mask, act.spsr[bank] & psr_mask);
    }
    // The CPSR: T is the low bit of the pc; Q exists on the ARM9 only.
    const u32 mask = cpu == 9 ? 0xF80000DFu : 0xF00000DFu;
    const u32 d = (ref.cpsr ^ act.cpsr) & mask;
    if (d) {
        static constexpr const char* kNames[] = {"N", "Z", "C", "V", "Q"};
        for (int i = 0; i < 5; ++i)
            if ((d >> (31 - i)) & 1) out.push_back(std::format("cpsr.{} ref {} actual {}", kNames[i], (ref.cpsr >> (31 - i)) & 1, (act.cpsr >> (31 - i)) & 1));
        if (d & kCpsrI) out.push_back(std::format("cpsr.I ref {} actual {}", (ref.cpsr >> 7) & 1, (act.cpsr >> 7) & 1));
        if (d & kCpsrF) out.push_back(std::format("cpsr.F ref {} actual {}", (ref.cpsr >> 6) & 1, (act.cpsr >> 6) & 1));
        if (d & kModeMask) out.push_back(std::format("mode 0x{:02x} != 0x{:02x}", ref.cpsr & kModeMask, act.cpsr & kModeMask));
    }
    word("pc", -1, ref.pc, act.pc);
}

std::string arch_describe(const ArchState& s, bool full) {
    std::string text = std::format("cpsr=0x{:08x} (mode 0x{:02x})", s.cpsr, s.cpsr & kModeMask);
    for (int i = 0; i < 8; ++i) text += std::format(" r{}=0x{:08x}", i, s.r[i]);
    const u32 mode = s.cpsr & kModeMask;
    const int bank = bank_index(mode);
    const bool fiq = mode == kModeFiq;
    for (int i = 0; i < 5; ++i) text += std::format(" r{}=0x{:08x}", 8 + i, fiq ? s.fiq_r8_12[i] : s.usr_r8_12[i]);
    text += std::format(" sp=0x{:08x} lr=0x{:08x}", s.sp[bank], s.lr[bank]);
    if (bank != 0) text += std::format(" spsr=0x{:08x}", s.spsr[bank]);
    if (full) {
        for (int i = 0; i < 5; ++i) text += std::format(" usr.r{}=0x{:08x} fiq.r{}=0x{:08x}", 8 + i, s.usr_r8_12[i], 8 + i, s.fiq_r8_12[i]);
        for (int k = 0; k < kBankCount; ++k) text += std::format(" [{:02x}] sp=0x{:08x} lr=0x{:08x} spsr=0x{:08x}", kBankModes[k], s.sp[k], s.lr[k], s.spsr[k]);
    }
    return text;
}

}  // namespace ndogs
