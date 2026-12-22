// Self tests of the runtime half of the CPU translation: the helpers every generated function uses,
// the guest address spaces, mode banking, CP15 and the dispatch tables. Known answers are worked out
// by hand from the ARM architecture and GBATEK, not by running the code under test.

#include "common/selftest.h"
#include "cpu/arena.h"
#include "cpu/cpu_checks.h"
#include "cpu/guest.h"

namespace ndogs {

void cpu_selftests(const CheckFn& check) {
    // ---- shifts by register (amounts 0, 32 and above) and the shifter's carry-out
    check("shift by register: LSL 32 is 0 with carry bit 0, LSL 33 is 0 with carry 0, amount 0 keeps the carry",
          lsl_reg(0x80000001u, 32) == 0 && lsl_reg_c(0x80000001u, 32, false) && !lsl_reg_c(0x80000001u, 33, true) && lsl_reg_c(5, 0, true) && lsl_reg(3, 4) == 48 && lsl_reg_c(0x80000000u, 1, false));
    check("shift by register: LSR 32 is 0 with carry bit 31, LSR 33 carry 0, LSR 4 carry is bit 3",
          lsr_reg(0x80000000u, 32) == 0 && lsr_reg_c(0x80000000u, 32, false) && !lsr_reg_c(0x80000000u, 33, true) && lsr_reg(0xF0, 4) == 0xF && !lsr_reg_c(0xF0, 4, true) && lsr_reg_c(0xF0, 5, false));
    check("shift by register: ASR 40 fills with the sign and carries bit 31",
          asr_reg(0x80000000u, 40) == 0xFFFFFFFFu && asr_reg_c(0x80000000u, 40, false) && asr_reg(0x40000000u, 255) == 0 && !asr_reg_c(0x40000000u, 255, true) && asr_reg(0xFFFFFFF0u, 4) == 0xFFFFFFFFu);
    check("shift by register: ROR 32 leaves the value with carry bit 31, ROR 8 rotates, amount 0 keeps the carry",
          ror_reg(0x80000001u, 32) == 0x80000001u && ror_reg_c(0x80000001u, 32, false) && ror_reg(0x12345678u, 8) == 0x78123456u && !ror_reg_c(0x12345678u, 8, true) && ror_reg_c(1, 0, true) && ror_reg_c(0x12345678u, 4, false));

    // ---- ARMv5TE DSP arithmetic: saturation, sticky Q, halfword multiplies
    {
        bool q = false;
        const u32 a = qadd(0x7FFFFFFFu, 1, q);
        check("QADD saturates at INT_MAX and sets Q", a == 0x7FFFFFFFu && q);
        q = false;
        check("QADD without saturation leaves Q alone", qadd(1, 2, q) == 3 && !q);
        q = false;
        check("QSUB saturates at INT_MIN and sets Q", qsub(0x80000000u, 1, q) == 0x80000000u && q);
        q = false;
        const u32 d = qdadd(0x10, 0x7FFFFFFFu, q);
        check("QDADD saturates the doubled operand and the sum", d == 0x7FFFFFFFu && q);
        q = false;
        check("QDSUB doubles with saturation first", qdsub(0, 0x40000000u, q) == 0x80000001u && q);
        q = true;
        check("Q is sticky", qadd(1, 1, q) == 2 && q);
        q = false;
        check("SMLAxy accumulate overflow sets Q and wraps", acc_q(0x7FFFFFFF, 1, q) == 0x80000000u && q);
        q = false;
        check("SMLAxy without overflow leaves Q alone", acc_q(100, 5, q) == 105 && !q);
        check("halfword selection is signed", half(0x00018000u, 1) == 1 && half(0x00018000u, 0) == -32768);
        check("SMULWy takes bits 47:16 of the product", mul_w(0x40000000u, 0x00007FFFu, 0) == 0x1FFFC000 && mul_w(0x40000000u, 0x7FFF0000u, 1) == 0x1FFFC000 && mul_w(0x10000, 0xFFFF, 0) == -1);
        check("CLZ", clz(0) == 32 && clz(1) == 31 && clz(0x80000000u) == 0 && clz(0x00010000u) == 15);
    }
    check("I/O range is the 0x04 top byte; a block transfer is tested by one compare",
          io_range(0x04000208u) && io_range(0x04FFFFFFu) && !io_range(0x03FFFFFFu) && !io_range(0x05000000u) && io_span(0x03FFFFF8u, 8) && !io_span(0x03FFFFF8u, 4) && io_span(0x04FFFFFCu, 4) && !io_span(0x05000000u, 8) &&
              io_span(0x04000000u, 60) && !io_span(0x02000000u, 60));

    // ---- the guest address spaces: a fixed 4 GiB reservation per CPU, plain committed regions, and each core's alignment rules
    bool reserved = true;
    try {
        arena_reserve(Cpu::arm9);
        arena_reserve(Cpu::arm7);
        arena_commit_defaults(Cpu::arm9);
        arena_commit_defaults(Cpu::arm7);
    } catch (const Failure&) {
        reserved = false;
    }
    check("arena: both 4 GiB address spaces reserve at their fixed bases and commit their plain regions", reserved && arena_ptr(Cpu::arm9, 0x02000000) == reinterpret_cast<u8*>(layout::kArm9Base + 0x02000000) && arena_ptr(Cpu::arm7, 0) == reinterpret_cast<u8*>(layout::kArm7Base));
    if (reserved) {
        M9::st32(0x02000100, 0x11223344u);
        check("LDR of an unaligned address rotates the aligned word", M9::ldr(0x02000101) == 0x44112233u && M7::ldr(0x02000100) == 0u && M9::ldr(0x02000102) == 0x33441122u);
        M7::st32(0x02000100, 0x11223344u);
        check("LDRH: the ARM9 reads the aligned halfword, the ARM7 rotates it by 8", M9::ldrh(0x02000101) == 0x3344 && M7::ldrh(0x02000101) == 0x44000033u && M7::ldrh(0x02000102) == 0x1122 && M9::ldrh(0x02000102) == 0x1122);
        M9::st32(0x02000400, 0x00008000u);
        M7::st32(0x02000400, 0x00008000u);
        check("LDRSH: the ARM9 reads the aligned halfword, the ARM7 reads the byte at an odd address (as an LDRSB)", M9::ldrsh(0x02000401) == 0xFFFF8000u && M7::ldrsh(0x02000401) == 0xFFFFFF80u && M7::ldrsh(0x02000400) == 0xFFFF8000u);
        M9::strh(0x02000201, 0xBEEF);
        M9::str(0x02000303, 0xCAFEBABEu);
        check("stores force alignment", M9::ld16(0x02000200) == 0xBEEF && M9::ld32(0x02000300) == 0xCAFEBABEu && M9::ld8(0x02000303) == 0xCA);
        M9::st32(0x02000500, 0x12345678u);
        const u32 old = M9::swp(0x02000500, 0xAAAA5555u);
        check("SWP loads then stores", old == 0x12345678u && M9::ld32(0x02000500) == 0xAAAA5555u);
        M9::st32(0x02000600, 0x11223344u);
        const u32 oldb = M9::swpb(0x02000601, 0x99);
        check("SWPB swaps a byte", oldb == 0x33 && M9::ld32(0x02000600) == 0x11229944u);
        M9::st32(0x01FFC000, 0xA5A5A5A5u);
        M9::st32(0x027C0000, 0x5A5A5A5Au);
        M7::st32(0x037FFFFC, 0x01020304u);
        M7::st32(0x03800000, 0x05060708u);
        check("ITCM, DTCM and the ARM7 WRAM run (across 0x03800000) are plain committed memory",
              M9::ld32(0x01FFC000) == 0xA5A5A5A5u && M9::ld32(0x027C0000) == 0x5A5A5A5Au && M7::ld32(0x037FFFFC) == 0x01020304u && M7::ld32(0x03800000) == 0x05060708u && M7::ld16(0x037FFFFE) == 0x0102);
        arena_release(Cpu::arm9);
        arena_release(Cpu::arm7);
        bool again = true;
        try {
            arena_reserve(Cpu::arm9);
            arena_reserve(Cpu::arm7);
        } catch (const Failure&) {
            again = false;
        }
        check("arena: a released range reserves again", again && arena_reserved(Cpu::arm9) && arena_reserved(Cpu::arm7));
        arena_release(Cpu::arm9);
        arena_release(Cpu::arm7);
    }

    // ---- modes: banked registers swap, flags, exception returns
    {
        Context c;
        context_init(c, 9);
        c.r[13] = 0x1000;
        c.r[14] = 0x2000;
        c.r[8] = 8;
        check("reset state is SVC with interrupts masked", (c.cpsr & kModeMask) == kModeSvc && (c.cpsr & kCpsrI) && (c.cpsr & kCpsrF));
        msr_cpsr(c, 1, kModeIrq | kCpsrI | kCpsrF, 0);
        const bool irq_empty = c.r[13] == 0 && c.r[14] == 0 && c.r[8] == 8;
        c.r[13] = 0x3000;
        msr_cpsr(c, 1, kModeFiq | kCpsrI | kCpsrF, 0);
        const bool fiq_banked = c.r[8] == 0 && c.r[13] == 0;
        c.r[8] = 0x88;
        msr_cpsr(c, 1, kModeSvc | kCpsrI | kCpsrF, 0);
        check("mode changes swap R13, R14 and, for FIQ, R8-R12", irq_empty && fiq_banked && c.r[13] == 0x1000 && c.r[14] == 0x2000 && c.r[8] == 8);
        msr_cpsr(c, 1, kModeIrq | kCpsrI | kCpsrF, 0);
        check("a banked register comes back", c.r[13] == 0x3000);
        msr_cpsr(c, 8, 0xA8000000u, 0);
        check("MSR CPSR_f sets N, C and Q and leaves the mode", c.flags == 0xA8000000u && (c.cpsr & kModeMask) == kModeIrq && cpsr_read(c) == (0xA8000000u | c.cpsr));
        c.spsr = 0x60000010u;  // User, ARM, Z and C set
        const u32 arm_target = exception_return(c, 0x02000007u, 0);
        check("exception return restores CPSR from SPSR and aligns an ARM target", arm_target == 0x02000004u && c.flags == 0x60000000u && (c.cpsr & kModeMask) == kModeUsr);
        bank_switch(c, kModeSvc);  // Enter an exception mode again. User mode cannot select SVC by MSR.
        c.spsr = 0x00000030u;  // User, Thumb
        check("exception return to a Thumb context sets bit 0 of the target", exception_return(c, 0x02000006u, 0) == 0x02000007u);
        bank_switch(c, kModeSvc);  // the exception return above left User mode, which a write to the mode cannot leave
        c.r[13] = 0x7000;
        c.r[14] = 0x7001;
        msr_cpsr(c, 1, kModeUsr, 0);
        c.r[13] = 0x9000;
        bank_switch(c, kModeSvc);  // (a write to the mode from User mode is ignored, as it is on the cores)
        check("LDM/STM with the S bit reach the User bank", user_reg_get(c, 13) == 0x9000 && (user_reg_set(c, 14, 0x55), user_reg_get(c, 14) == 0x55) && c.r[13] == 0x7000 && c.r[14] == 0x7001);
    }

    // ---- what the CPU checks against Unicorn found (phase 3)
    {
        Context c;
        context_init(c, 9);
        msr_cpsr(c, 1, kModeUsr | kCpsrI, 0);
        msr_cpsr(c, 9, 0xF0000000u | kModeSvc, 0);  // from User mode: the control field is privileged and the write leaves it alone
        check("MSR in User mode writes the flags and leaves the mode and the interrupt masks", c.flags == 0xF0000000u && (c.cpsr & kModeMask) == kModeUsr && (c.cpsr & kCpsrI));
        Context a;
        context_init(a, 7);
        msr_cpsr(a, 8, 0xF8000000u, 0);
        check("the ARM7TDMI has no Q flag: MSR CPSR_f drops bit 27 there and the ARM9 keeps it", a.flags == 0xF0000000u && (msr_cpsr(c, 8, 0xF8000000u, 0), c.flags == 0xF8000000u));
        a.spsr = 0xF8000010u;
        exception_return(a, 0x02000000u, 0);
        check("an exception return on the ARM7 restores the flags without Q", a.flags == 0xF0000000u);
    }

    // ---- CP15
    {
        Context c;
        context_init(c, 9);
        cp15_mcr(c, cp15_op(0, 6, 1, 0), 0x0200002Fu, 0);
        cp15_mcr(c, cp15_op(0, 9, 1, 0), 0x027C000Au, 0);
        cp15_mcr(c, cp15_op(0, 1, 0, 0), 0x0005707Du, 0);
        check("CP15 records the protection regions, TCM placement and the control word",
              cp15_mrc(c, cp15_op(0, 6, 1, 0), 0) == 0x0200002Fu && cp15_mrc(c, cp15_op(0, 9, 1, 0), 0) == 0x027C000Au && cp15_mrc(c, cp15_op(0, 1, 0, 0), 0) == 0x0005707Du && c.cp15.region[1] == 0x0200002Fu);
        check("CP15 identifies an ARM946E-S with 32 KiB ITCM and 16 KiB DTCM", cp15_mrc(c, cp15_op(0, 0, 0, 0), 0) == 0x41059461u && cp15_mrc(c, cp15_op(0, 0, 0, 2), 0) == 0x00140180u);
    }

    // ---- dispatch
    {
        static const DispatchEntry entries[] = {{0x02000000u, nullptr}, {0x02000101u, reinterpret_cast<GuestFn>(0x10)}, {0x02000200u, reinterpret_cast<GuestFn>(0x20)}, {0x02001000u, reinterpret_cast<GuestFn>(0x30)}};
        const DispatchTable table{entries, 4};
        check("dispatch lookup finds an entry by address with its Thumb bit and misses elsewhere",
              dispatch_lookup(table, 0x02000101u) == reinterpret_cast<GuestFn>(0x10) && dispatch_lookup(table, 0x02001000u) == reinterpret_cast<GuestFn>(0x30) && dispatch_lookup(table, 0x02000100u) == nullptr && dispatch_lookup(table, 0x02000201u) == nullptr &&
                  dispatch_lookup(table, 0x01000000u) == nullptr && dispatch_lookup(table, 0x03000000u) == nullptr);
        const s8 two[] = {4, 7, -1}, none[] = {-1};
        check("overlay dispatch selects the resident overlay among the candidates and stops otherwise", overlay_select(two, 7) == 7 && overlay_select(two, 4) == 4 && overlay_select(two, 5) == -1 && overlay_select(two, kNoOverlay) == -1 && overlay_select(none, 4) == -1);
        set_resident_overlay(3);
        check("the resident overlay is a variable", resident_overlay() == 3);
        set_resident_overlay(kNoOverlay);
    }

    // ---- the CPU checks: what counts as a pass (the checks themselves need Unicorn: nintendogs-tool cpu)
    {
        check("the CPU tests and the game must carry the same emitter fingerprint, and one must be there",
              same_emitter("ab12", "ab12") && !same_emitter("ab12", "ab13") && !same_emitter("", "") && !same_emitter("ab12", "") && !same_emitter("ab12", nullptr));
        check("only a jump table index whose top bits LSL #2 drops is no table entry; one just past the table is a table recovered too short",
              jump_index_wraps(0x7FFFFFE0u) && jump_index_wraps(0x40000000u) && !jump_index_wraps(48) && !jump_index_wraps(0x3FFFFFFFu));
        const FunctionTotals good{0, 6000, 100, 1'000'000, true};
        FunctionTotals wrong = good, few = good, skipped = good, narrowed = good, none = good;
        wrong.mismatches = 1;
        few.cases = 1;
        skipped.never_compared = 6000;
        narrowed.full = false, narrowed.cases = 1;
        none.full = false, none.functions_run = 0;
        check("a full function check fails when nearly every case or function was skipped, a narrowed one only on a mismatch or with nothing compared",
              function_checks_pass(good) && !function_checks_pass(wrong) && !function_checks_pass(few) && !function_checks_pass(skipped) && function_checks_pass(narrowed) && !function_checks_pass(none));
        struct Echo : IoHandler {
            u32 last = 0;
            u32 read(u32 address, u32 width) override { return address + width; }
            void write(u32 address, u32 width, u32 value) override { last = address + width + value; }
        } echo;
        Context c;
        context_init(c, 9);
        io_set_handler(&echo);
        const u32 read = io_read(c, 0x04000004, 2, 0);
        io_write(c, 0x04000208, 4, 1, 0);
        io_set_handler(nullptr);
        check("without a machine, I/O goes to the handler the CPU checks set", read == 0x04000006 && echo.last == 0x0400020D);
    }

    // ---- stop reports
    {
        Context c;
        context_init(c, 7);
        c.r[0] = 0x1234;
        StopDetail d;
        d.pc = 0x037F8100;
        d.address = 0x04000208;
        d.width = 4;
        d.value = 1;
        const std::string report = stop_report_json(c, StopReason::UnimplementedIo, d);
        check("a stop report names the CPU, reason, register, address, width, value and guest PC",
              report.find("\"cpu\": \"arm7\"") != std::string::npos && report.find("unimplemented_io") != std::string::npos && report.find("\"register\": \"IME\"") != std::string::npos && report.find("0x04000208") != std::string::npos &&
                  report.find("\"width\": 4") != std::string::npos && report.find("0x037f8100") != std::string::npos && report.find("0x00001234") != std::string::npos);
    }
}

}  // namespace ndogs
