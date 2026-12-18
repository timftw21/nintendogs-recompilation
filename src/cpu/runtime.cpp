#include "cpu/runtime.h"

#include <cstring>

#include "cpu/arena.h"
#include "cpu/dispatch.h"
#include "system/bios.h"
#include "system/machine.h"

namespace ndogs {

void context_init(Context& c, u32 cpu) {
    std::memset(&c, 0, sizeof c);
    c.cpu = cpu;
    c.cpsr = kModeSvc | kCpsrI | kCpsrF;  // the state both cores leave reset in
    c.pending = 0;
    c.cp15 = Cp15State{};
}

// ---------------------------------------------------------------------------------------------
// I/O
// ---------------------------------------------------------------------------------------------

void io_unhandled(Context& c, u32 address, u32 width, bool write, u32 value, u32 pc) {
    StopDetail d;
    d.pc = pc;
    d.address = address;
    d.width = width;
    d.value = value;
    d.text = write ? "write" : "read";
    guest_stop(c, StopReason::UnimplementedIo, d);
}

// io_read and io_write, the dispatch to the machine's register table, live in system/io.cpp.

u32 block_read(Context& c, u32 address, u32 pc) {
    if (layout::is_io(address)) return io_read(c, address, 4, pc);
    u32 value;
    std::memcpy(&value, arena_ptr(c.cpu == 7 ? Cpu::arm7 : Cpu::arm9, address), 4);
    return value;
}

void block_write(Context& c, u32 address, u32 value, u32 pc) {
    if (layout::is_io(address)) return io_write(c, address, 4, value, pc);
    std::memcpy(arena_ptr(c.cpu == 7 ? Cpu::arm7 : Cpu::arm9, address), &value, 4);
}

// ---------------------------------------------------------------------------------------------
// Interrupts and SWI
// ---------------------------------------------------------------------------------------------

const char* poll_kind_name(PollKind kind) {
    switch (kind) {
        case PollKind::memory: return "memory";
        case PollKind::vcount: return "vcount";
        case PollKind::dispstat: return "dispstat";
        case PollKind::timer: return "timer";
        case PollKind::ipcsync: return "ipcsync";
        case PollKind::ipcfifo: return "ipcfifo";
        case PollKind::gxstat: return "gxstat";
        case PollKind::card: return "card";
        case PollKind::spi: return "spi";
        case PollKind::divsqrt: return "divsqrt";
        case PollKind::io: return "io";
    }
    return "?";
}

// A polling loop's back-edge: the CPU gives way until something it could be waiting for may have changed (system/machine.cpp).
void poll_wait(Context& c, u32 kind, u32 address, u32 pc) {
    Machine* m = machine();
    if (!m) return;
    const int i = Machine::index_of(c);
    CpuRun& s = m->cpu[i];
    s.poll_kind = kind;
    s.poll_address = address;
    s.poll_pc = pc;
    s.wait_pc = pc;
    m->cpu_yield(i, Wait::poll);
}

// A safe point with an interrupt pending: the BIOS's entry, the game's handler, the BIOS's exit (system/threads.cpp).
void irq_service(Context& c, u32 pc) {
    if (Machine* m = machine()) machine_irq_service(*m, c, pc);
}

void guest_swi(Context& c, u32 number, u32 comment, u32 pc) {
    if (Machine* m = machine()) {
        bios_swi(*m, c, number, comment, pc);
        return;
    }
    StopDetail d;
    d.pc = pc;
    d.value = number;
    d.extra = comment;
    guest_stop(c, StopReason::UnboundSwi, d);
}

// ---------------------------------------------------------------------------------------------
// CP15 (ARM946E-S)
// ---------------------------------------------------------------------------------------------

namespace {

constexpr u32 kMainId = 0x41059461;      // ARM946E-S
constexpr u32 kCacheType = 0x0F0D2112;   // as the DS reports it (GBATEK, ARM CP15)
constexpr u32 kTcmSize = 0x00140180;     // ITCM 32 KiB, DTCM 16 KiB

void check_cp15_access(Context& c, u32 op, u32 pc, u32 value = 0) {
    // ARM DDI 0201D, section 2.3. User-mode transfers trap even for cache maintenance.
    if (c.cpu != 9 || (c.cpsr & kModeMask) == kModeUsr)
        guest_stop(c, StopReason::UndefinedInstruction, {pc, op, 4, value, 0, "CP15 requires privileged ARM9 execution"});
}

[[noreturn]] void unknown_cp15(Context& c, u32 op, u32 pc, bool read, u32 value = 0) {
    StopDetail d;
    d.pc = pc;
    d.address = op;
    d.width = 4;
    d.value = value;
    d.text = read ? "MRC p15 operation (opc1 << 16 | crn << 12 | crm << 8 | opc2 << 4)" : "MCR p15 operation (opc1 << 16 | crn << 12 | crm << 8 | opc2 << 4)";
    guest_stop(c, StopReason::UnimplementedCp15, d);
}

// The register a (crn, crm, opc2) names, as a pointer into the recorded state, or null.
u32* cp15_register(Cp15State& s, u32 op) {
    const u32 opc1 = (op >> 16) & 7, crn = (op >> 12) & 15, crm = (op >> 8) & 15, opc2 = (op >> 4) & 15;
    if (opc1 != 0) return nullptr;
    switch (crn) {
        case 1: return crm == 0 && opc2 == 0 ? &s.control : nullptr;
        case 2: return crm == 0 && opc2 == 0 ? &s.data_cachable : crm == 0 && opc2 == 1 ? &s.inst_cachable : nullptr;
        case 3: return crm == 0 && opc2 == 0 ? &s.data_write_buffer : nullptr;
        case 5:
            if (crm != 0) return nullptr;
            if (opc2 == 0 || opc2 == 2) return &s.data_access;
            if (opc2 == 1 || opc2 == 3) return &s.inst_access;
            return nullptr;
        case 6: return crm < 8 && opc2 == 0 ? &s.region[crm] : nullptr;
        case 9:
            if (crm == 0) return opc2 == 0 ? &s.dcache_lockdown : opc2 == 1 ? &s.icache_lockdown : nullptr;
            if (crm == 1) return opc2 == 0 ? &s.dtcm : opc2 == 1 ? &s.itcm : nullptr;
            return nullptr;
        case 13: return opc2 == 1 && (crm == 0 || crm == 1) ? &s.trace_process_id : nullptr;
        default: return nullptr;
    }
}

// GBATEK, ARM CP15 Control Register, PU and TCM. The two c5 formats alias the same
// permissions. A standard write clears the upper two bits of each extended field.
u32 cp15_write_value(u32 op, u32 value) {
    switch (op) {
        case cp15_op(0, 1, 0, 0): return (value & 0x000FF085u) | 0x78;
        case cp15_op(0, 2, 0, 0):
        case cp15_op(0, 2, 0, 1):
        case cp15_op(0, 3, 0, 0): return value & 0xFF;
        case cp15_op(0, 5, 0, 0):
        case cp15_op(0, 5, 0, 1): {
            u32 expanded = 0;
            for (int i = 0; i < 8; ++i) expanded |= ((value >> (2 * i)) & 3) << (4 * i);
            return expanded;
        }
        case cp15_op(0, 9, 0, 0):
        case cp15_op(0, 9, 0, 1): return value & 0x80000003u;
        case cp15_op(0, 9, 1, 0): return value & 0xFFFFF03Eu;
        case cp15_op(0, 9, 1, 1): return value & 0x3E;  // fixed ITCM base at zero
        default: return (op >> 12) == 6 ? value & 0xFFFFF03Fu : value;
    }
}

}  // namespace

void cp15_mcr(Context& c, u32 op, u32 value, u32 pc) {
    check_cp15_access(c, op, pc, value);
    // ARM946E-S cache commands and write buffer drain. Only these are no-ops on coherent
    // host memory. The SDK also invalidates by index (c7,c6,2, knowledge/cp15_operations.tsv).
    switch (op) {
        case cp15_op(0, 7, 0, 4):
        case cp15_op(0, 7, 8, 2): return cp15_wait(c, pc);
        case cp15_op(0, 7, 5, 0):
        case cp15_op(0, 7, 5, 1):
        case cp15_op(0, 7, 6, 0):
        case cp15_op(0, 7, 6, 1):
        case cp15_op(0, 7, 6, 2):
        case cp15_op(0, 7, 10, 1):
        case cp15_op(0, 7, 10, 2):
        case cp15_op(0, 7, 10, 4):
        case cp15_op(0, 7, 13, 1):
        case cp15_op(0, 7, 14, 1):
        case cp15_op(0, 7, 14, 2): return;
    }
    if (u32* reg = cp15_register(c.cp15, op)) {
        Machine* m = machine();
        if (m && reg == &c.cp15.control && (value & 0xA8080u))
            guest_stop(c, StopReason::UnimplementedRegisterBit, {pc, op, 4, value, 0, "CP15 big endian, pre-v5 interworking or TCM load mode"});
        *reg = cp15_write_value(op, value);
        // The control register and the TCM region registers decide where ITCM and DTCM show in the ARM9's space.
        if (m && (reg == &c.cp15.control || reg == &c.cp15.dtcm || reg == &c.cp15.itcm)) {
            if (const std::string e = m->remap_arm9(); !e.empty())
                guest_stop(c, StopReason::UnimplementedRegisterBit, {pc, op, 4, value, 0, e.c_str()});
        }
        return;
    }
    unknown_cp15(c, op, pc, false, value);
}

u32 cp15_mrc(Context& c, u32 op, u32 pc) {
    check_cp15_access(c, op, pc);
    const u32 opc1 = (op >> 16) & 7, crn = (op >> 12) & 15, crm = (op >> 8) & 15, opc2 = (op >> 4) & 15;
    if (opc1 == 0 && crn == 0 && crm == 0) {
        if (opc2 == 0 || (opc2 >= 3 && opc2 <= 7)) return kMainId;
        if (opc2 == 1) return kCacheType;
        if (opc2 == 2) return kTcmSize;
    }
    if (op == cp15_op(0, 13, 0, 0)) return 0;  // NDS has no FCSE
    if (const u32* reg = cp15_register(c.cp15, op)) {
        if (crn != 5 || opc2 >= 2) return *reg;
        u32 packed = 0;
        for (int i = 0; i < 8; ++i) packed |= ((*reg >> (4 * i)) & 3) << (2 * i);
        return packed;
    }
    unknown_cp15(c, op, pc, true);
}

void cp15_wait(Context& c, u32 pc) {
    check_cp15_access(c, cp15_op(0, 7, 0, 4), pc);
    if (Machine* m = machine()) {
        m->cpu[0].wait_pc = pc;
        m->cpu_halt(0);
        return;
    }
    StopDetail d;
    d.pc = pc;
    guest_stop(c, StopReason::WaitForInterrupt, d);
}

// ---------------------------------------------------------------------------------------------
// Modes
// ---------------------------------------------------------------------------------------------

void bank_switch(Context& c, u32 new_mode) {
    const u32 old_mode = c.cpsr & kModeMask;
    new_mode &= kModeMask;
    if (old_mode == new_mode) return;
    const int old_bank = bank_index(old_mode), new_bank = bank_index(new_mode);
    if (old_bank != new_bank) {
        c.bank_sp[old_bank] = c.r[13];
        c.bank_lr[old_bank] = c.r[14];
        c.r[13] = c.bank_sp[new_bank];
        c.r[14] = c.bank_lr[new_bank];
        c.bank_spsr[old_bank] = c.spsr;
        c.spsr = c.bank_spsr[new_bank];
    }
    const bool was_fiq = old_mode == kModeFiq, now_fiq = new_mode == kModeFiq;
    if (was_fiq != now_fiq) {
        u32* current = c.r + 8;
        u32* inactive = now_fiq ? c.fiq_r8_12 : c.usr_r8_12;
        u32* parked = now_fiq ? c.usr_r8_12 : c.fiq_r8_12;
        for (int i = 0; i < 5; ++i) {
            parked[i] = current[i];
            current[i] = inactive[i];
        }
    }
    c.cpsr = (c.cpsr & ~kModeMask) | new_mode;
}

// The flag bits a core has: the ARM9 has Q (bit 27), the ARM7TDMI does not.
static u32 flags_of(const Context& c, u32 value) { return value & (c.cpu == 7 ? kFlagsMask & ~kFlagQ : kFlagsMask); }

void msr_cpsr(Context& c, u32 mask, u32 value, u32 pc) {
    // User mode writes the flags only: the control fields (interrupt masks and mode) are privileged and the write leaves them alone.
    if ((c.cpsr & kModeMask) == kModeUsr) mask &= 8;
    if (mask & 1) {
        const u32 mode = value & kModeMask;
        if (!valid_mode(mode)) guest_stop(c, StopReason::InvalidMsrMode, {pc, 0, 4, value});
        bank_switch(c, mode);
        c.cpsr = (c.cpsr & ~(kCpsrI | kCpsrF)) | (value & (kCpsrI | kCpsrF));  // T is the running function's state; a write to it is unpredictable
    }
    if (mask & 8) c.flags = flags_of(c, value);
    if (Machine* m = machine()) m->irq_recompute(Machine::index_of(c));  // the I bit may have changed
}

u32 exception_return(Context& c, u32 target, u32 pc) {
    const u32 saved = c.spsr;
    if (bank_index(c.cpsr) == 0 || !valid_mode(saved))
        guest_stop(c, StopReason::UnsupportedInstruction, {pc, target, 4, saved, 0, "exception return with missing or invalid SPSR"});
    bank_switch(c, saved & kModeMask);
    c.flags = flags_of(c, saved);
    c.cpsr = (c.cpsr & ~(kCpsrI | kCpsrF)) | (saved & (kCpsrI | kCpsrF));
    if (Machine* m = machine()) m->irq_recompute(Machine::index_of(c));
    return (saved & kCpsrT) ? (target | 1u) : (target & ~3u);
}

u32 user_reg_get(const Context& c, u32 n) {
    const u32 mode = c.cpsr & kModeMask;
    if (n >= 8 && n <= 12 && mode == kModeFiq) return c.usr_r8_12[n - 8];
    if (n >= 13 && bank_index(mode) != 0) return n == 13 ? c.bank_sp[0] : c.bank_lr[0];
    return c.r[n];
}

void user_reg_set(Context& c, u32 n, u32 value) {
    const u32 mode = c.cpsr & kModeMask;
    if (n >= 8 && n <= 12 && mode == kModeFiq) c.usr_r8_12[n - 8] = value;
    else if (n >= 13 && bank_index(mode) != 0) (n == 13 ? c.bank_sp[0] : c.bank_lr[0]) = value;
    else c.r[n] = value;
}

// ---------------------------------------------------------------------------------------------
// Stops generated code names
// ---------------------------------------------------------------------------------------------

void stop_return_mismatch(Context& c, u32 got, u32 expected, u32 site) {
    StopDetail d;
    d.pc = site;
    d.address = got;
    d.extra = expected;
    d.text = "address returned to, then the caller's return address in extra";
    guest_stop(c, StopReason::ReturnMismatch, d);
}

u32 unwind_return(Context& c, u32 got, u32 expected, u32 site, u32 callee, u32 listed_callee) {
    if (callee == listed_callee) {
        for (const ReturnFrame* f = c.frames; f; f = f->outer) {
            if (f->expected != got) continue;
            u32 k = 0;
            while (k < c.outer_return_sites && !(c.outer_returns[k].site == site && c.outer_returns[k].got == got)) ++k;
            if (k == c.outer_return_sites && k < Context::kOuterReturnSites) {
                c.outer_returns[k] = {site, expected, got, 0};
                ++c.outer_return_sites;
            }
            if (k < Context::kOuterReturnSites) ++c.outer_returns[k].count;
            return got;
        }
    }
    stop_return_mismatch(c, got, expected, site);
}

void stop_not_entry(Context& c, u32 target, u32 site, const char* text) { guest_stop(c, StopReason::NotAnEntry, site, target, text); }
void stop_flow_off_end(Context& c, u32 pc) { guest_stop(c, StopReason::FlowOffEnd, pc, pc); }

void stop_jump_table(Context& c, u32 index, u32 size, u32 site) {
    StopDetail d;
    d.pc = site;
    d.value = index;
    d.extra = size;
    guest_stop(c, StopReason::JumpTableRange, d);
}

void stop_overlay(Context& c, u32 target, u32 site) {
    StopDetail d;
    d.pc = site;
    d.address = target;
    d.value = resident_overlay();
    d.text = "the resident overlay (value) defines no function at the target";
    guest_stop(c, StopReason::OverlayNotResident, d);
}

void stop_undefined(Context& c, u32 pc, u32 word) {
    StopDetail d;
    d.pc = pc;
    d.value = word;
    guest_stop(c, StopReason::UndefinedInstruction, d);
}

void stop_unsupported(Context& c, u32 pc, u32 word, const char* text) {
    StopDetail d;
    d.pc = pc;
    d.value = word;
    d.text = text;
    guest_stop(c, StopReason::UnsupportedInstruction, d);
}

void stop_breakpoint(Context& c, u32 pc) { guest_stop(c, StopReason::Breakpoint, pc, pc); }

void stop_coprocessor(Context& c, u32 pc, u32 word) {
    StopDetail d;
    d.pc = pc;
    d.value = word;
    guest_stop(c, StopReason::UnboundCoprocessor, d);
}

}  // namespace ndogs
