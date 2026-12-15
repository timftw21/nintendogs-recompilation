#include "cpu/cpu_exceptions.h"

#include <bit>
#include <cstring>

namespace ndogs {

namespace {

u32 flipped_rotate(u32 v, int bits) { return std::rotr(v, bits & 31); }

// The lowest address of a block transfer (before the low bits are dropped), as the core computes it.
u32 block_start(const Op& op, u32 base, u32 n) {
    const s32 offset = op.up ? (op.pre ? 4 : 0) : (op.pre ? -static_cast<s32>(4 * n) : -static_cast<s32>(4 * n) + 4);
    return (base + static_cast<u32>(offset)) & ~3u;
}

}  // namespace

const std::vector<std::string>& reference_exception_ids() {
    static const std::vector<std::string> ids = {
        "ldr-unaligned-rotate",       "swp-unaligned-rotate",      "str-unaligned-forced-alignment", "ldrh-unaligned-arm7",         "ldrsh-unaligned-arm7",
        "ldrh-unaligned-arm9",        "ldrsh-unaligned-arm9",       "ldrd-strd-unaligned-forced-alignment",      "ldm-stm-unaligned-base",         "ldm-user-bank-writeback",      "cp15-cache-operations",
        "msr-invalid-mode",           "ldm-base-in-list-arm9",     "stm-base-in-list-arm7",          "store-of-pc-plus-12",          "pc-operand-with-register-shift",
    };
    return ids;
}

void plan_reference(const TestDesc& d, const Case& k, ReferencePlan& plan) {
    plan.input = k.in;
    plan.word = d.test->word;
    const Op& op = d.op;
    if (op.cond != 14 && op.cond != 15 && !condition_passes(op.cond, k.in.cpsr)) return;  // the instruction does nothing
    const u32 core = d.cpu;
    // R15 read as the register of a register-specified shift reads address + 12 (GBATEK); the model reads + 8. The reference runs the
    // instruction four bytes on (its word copied there), so every PC read sees what the core would give.
    if (op.kind == Kind::dp && op.reg_shift && (op.rm == 15 || op.rn == 15)) {
        plan.id = "pc-operand-with-register-shift";
        plan.run_offset = 4;
        return;
    }
    // A store of R15 writes address + 12 (GBATEK); the model writes + 8.
    if ((op.kind == Kind::ldst && !op.load && op.rd == 15 && op.rn != 15) || (op.kind == Kind::ldm && !op.load && ((op.reglist >> 15) & 1))) {
        plan.id = "store-of-pc-plus-12";
        plan.patched = true;
        plan.patch.value = d.test->address + 12;
        if (op.kind == Kind::ldst) {
            plan.patch.address = effective_address(op, k.in) & (op.width == 4 ? ~3u : ~0u);
            plan.patch.bytes = op.width == 4 ? 4 : 1;
        } else {
            const u32 n = static_cast<u32>(std::popcount(op.reglist));
            plan.patch.address = block_start(op, arch_reg(k.in, op.rn), n) + 4 * (n - 1);
            plan.patch.bytes = 4;
        }
        return;
    }
    // A block transfer with the base in the list and writeback: the cores differ from each other and from the model.
    if (op.kind == Kind::ldm && op.writeback && !op.s_bit && ((op.reglist >> op.rn) & 1)) {
        const u32 n = static_cast<u32>(std::popcount(op.reglist));
        const u32 base = arch_reg(k.in, op.rn);
        const u32 nb = op.up ? base + 4 * n : base - 4 * n;
        const bool last = (31 - std::countl_zero(static_cast<u32>(op.reglist))) == static_cast<int>(op.rn);
        if (op.load && core == 9) {
            // ARMv5: writeback when the base is the only register or not the last one (GBATEK); the model keeps the loaded value.
            if (n == 1 || !last) {
                plan.id = "ldm-base-in-list-arm9";
                plan.set_base = true;
                plan.base = op.rn;
                plan.new_base = nb;
            }
        } else if (!op.load && core == 7 && (op.reglist & ((1u << op.rn) - 1)) != 0) {
            // ARMv4: the new base is stored unless the base is the first register in the list (GBATEK); the model stores the old one.
            plan.id = "stm-base-in-list-arm7";
            plan.patched = true;
            plan.patch.value = nb;
            plan.patch.bytes = 4;
            plan.patch.address = block_start(op, base, n) + 4 * static_cast<u32>(std::popcount(op.reglist & ((1u << op.rn) - 1)));
        }
        return;
    }
    if (!may_misalign(op) && !(op.kind == Kind::ldm && op.s_bit && op.writeback)) return;
    if (op.kind == Kind::ldst) {
        const u32 address = effective_address(op, k.in);
        const u32 delta = address & (op.width == 8 ? 3 : op.width - 1);
        if (delta == 0) return;
        arch_set_reg(plan.input, op.rn, arch_reg(k.in, op.rn) - delta);
        plan.delta = delta;
        plan.base = !(op.load && op.rd == op.rn) ? static_cast<int>(op.rn) : -1;  // the aligned input moved the base: put it back (a writeback moved it too)
        if (op.width == 8) {
            plan.id = "ldrd-strd-unaligned-forced-alignment";  // forced to a word boundary, no rotation
        } else if (!op.load) {
            plan.id = "str-unaligned-forced-alignment";
        } else if (op.width == 4) {
            plan.id = "ldr-unaligned-rotate";
            plan.rd = op.rd;
            plan.rotate = static_cast<int>(8 * delta);
        } else if (core == 7) {
            if (op.sign) {
                plan.id = "ldrsh-unaligned-arm7";
                plan.signed_byte_rd = op.rd;
                plan.byte_address = address;
            } else {
                plan.id = "ldrh-unaligned-arm7";
                plan.rd = op.rd;
                plan.rotate = 8;
            }
        } else {
            plan.id = op.sign ? "ldrsh-unaligned-arm9" : "ldrh-unaligned-arm9";
        }
    } else if (op.kind == Kind::swp) {
        const u32 address = arch_reg(k.in, op.rn);
        const u32 delta = address & 3;
        if (delta == 0) return;
        arch_set_reg(plan.input, op.rn, address - delta);
        plan.id = "swp-unaligned-rotate";
        plan.delta = delta;
        plan.base = op.rd != op.rn ? static_cast<int>(op.rn) : -1;
        plan.rd = op.rd;
        plan.rotate = static_cast<int>(8 * delta);
    } else if (op.kind == Kind::ldm && op.s_bit && op.writeback) {
        // Unicorn refuses LDM and STM with ^ and writeback (GBATEK: "should not be used"); the game does it (the IRQ dispatch loops).
        if (op.load && ((op.reglist >> 15) & 1)) return;  // the exception return form has no such restriction
        const u32 n = static_cast<u32>(std::popcount(op.reglist));
        const bool in_list = (op.reglist >> op.rn) & 1;
        if (!op.load && in_list && core == 7) return;
        plan.id = "ldm-user-bank-writeback";
        plan.word = d.test->word & ~(1u << 21);
        plan.word_changed = true;
        const u32 base = arch_reg(k.in, op.rn);
        const u32 nb = op.up ? base + 4 * n : base - 4 * n;
        bool writes_back = true;
        if (op.load && in_list) writes_back = core == 9 && (n == 1 || (31 - std::countl_zero(static_cast<u32>(op.reglist))) != static_cast<int>(op.rn));
        if (writes_back) {
            plan.set_base = true;
            plan.base = op.rn;
            plan.new_base = nb;
        }
    } else if (op.kind == Kind::ldm) {
        const u32 base = arch_reg(k.in, op.rn);
        const u32 delta = base & 3;
        if (delta == 0) return;
        arch_set_reg(plan.input, op.rn, base & ~3u);
        plan.id = "ldm-stm-unaligned-base";
        plan.base = static_cast<int>(op.rn);
        plan.delta = delta;
    }
}

void finish_reference(const TestDesc& d, const Case& k, const ReferencePlan& plan, ArchState& ref, u8* window) {
    if (!plan.id) return;
    ref.pc -= plan.run_offset;
    if (plan.patched) {
        const auto& p = plan.patch;
        if (p.address >= kWindowBase && p.address - kWindowBase + p.bytes <= kWindowSize) std::memcpy(window + (p.address - kWindowBase), &p.value, p.bytes);
    }
    // The documented rotation of an unaligned load, on the value the aligned reference loaded.
    if (plan.rd >= 0) arch_set_reg(ref, plan.rd, flipped_rotate(arch_reg(ref, plan.rd), plan.rotate));
    if (plan.signed_byte_rd >= 0) arch_set_reg(ref, plan.signed_byte_rd, static_cast<u32>(static_cast<s32>(static_cast<s8>(k.window[plan.byte_address - kWindowBase]))));
    if (plan.base >= 0) {
        if (plan.set_base) arch_set_reg(ref, plan.base, plan.new_base);
        else arch_set_reg(ref, plan.base, arch_reg(ref, plan.base) + plan.delta);
    }
    (void)d;
}

const char* reference_without_oracle(const TestDesc& d, const Case& k, ArchState& ref) {
    const Op& op = d.op;
    // MCR p15 cache maintenance (c7): the ARM946E-S model has no such register and raises UNDEFINED; the core runs it, and the
    // translated code does nothing (host memory is coherent), so the state after is the state before with the pc advanced.
    if (op.kind == Kind::cop && op.cp == 15 && op.cop_transfer && !op.cop_read && op.crn == 7 && d.cpu == 9) {
        ref = k.in;
        ref.pc = d.test->address + d.test->size + (d.thumb ? 1u : 0u);
        return "cp15-cache-operations";
    }
    return nullptr;
}

const char* apply_reference_exceptions(ReferenceCase& c) {
    const Op& op = c.desc.op;
    // MSR with a mode no core defines: the translated code stops by design (never fake success), Unicorn ignores the write.
    if (c.outcome.kind == GuardOutcome::Kind::stopped && c.outcome.reason == StopReason::UnsupportedInstruction && op.kind == Kind::msr) {
        c.differences.clear();
        return "msr-invalid-mode";
    }
    return nullptr;
}

}  // namespace ndogs
