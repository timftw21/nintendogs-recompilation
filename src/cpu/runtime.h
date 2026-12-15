#pragma once
// The runtime helpers generated code calls (DESIGN.txt sections 2 and 3). They are declared here and
// in guest.h and defined in cpu/runtime.cpp: the parts of the CPU that are not straight-line
// arithmetic (mode changes, CP15, SWI, I/O, interrupt safe points).
//
// What a helper may assume: generated code writes the registers it changed back to the context
// before the call, so a helper sees the guest's registers there. After a helper that can change them
// (a mode change, a SWI, an exception return) generated code reloads what it uses; after one that
// cannot (an I/O handler, a CP15 write) it does not.

#include "cpu/context.h"
#include "cpu/stop.h"

namespace ndogs {

// Resets a context to what both cores leave reset in: SVC mode with IRQ and FIQ masked, every register zero.
void context_init(Context& c, u32 cpu);

// ---- I/O (0x04000000-0x04FFFFFF on both CPUs) --------------------------------------------------
// Sites whose address the generator could not prove constant call these after an inline range check;
// constant sites call the per-register stubs in the generated io_stubs.cpp, which end here too until
// the register is implemented (step 3). Phase 2 stops with a structured report: never a faked value.
u32 io_read(Context& c, u32 address, u32 width, u32 pc);
void io_write(Context& c, u32 address, u32 width, u32 value, u32 pc);
[[noreturn]] void io_unhandled(Context& c, u32 address, u32 width, bool write, u32 value, u32 pc);

// ---- Interrupts --------------------------------------------------------------------------------
// Called at a safe point (a function entry, a loop back-edge) when Context::pending is nonzero.
// The registers are in the context. Takes the pending interrupt as the BIOS would (step 3); a no-op now.
void irq_service(Context& c, u32 pc);

// ---- Polling loops (DESIGN.txt section 3, "Virtual time") --------------------------------------
// A loop whose only exit depends on a status register or on memory the other CPU writes calls this at its back-edge, so the
// scheduler can jump the virtual clock to the next event or run the other CPU instead of spinning. `kind` is a PollKind,
// `address` the polled address (0: computed). A no-op until step 3.
enum class PollKind : u32 { memory, vcount, dispstat, timer, ipcsync, ipcfifo, gxstat, card, spi, divsqrt, io };
const char* poll_kind_name(PollKind kind);
void poll_wait(Context& c, u32 kind, u32 address, u32 pc);

// ---- Software interrupts -----------------------------------------------------------------------
// `number` is the BIOS function the CPU's SWI reads (the comment field's top byte in ARM state, its
// low byte in Thumb); `comment` is the whole field. Stops as UnboundSwi until the routine is bound.
// The BIOS may change r0-r3, r12 and LR: generated code reloads.
void guest_swi(Context& c, u32 number, u32 comment, u32 pc);

// ---- CP15 (ARM9) -------------------------------------------------------------------------------
// `op` packs the operation: opc1 << 16 | crn << 12 | crm << 8 | opc2 << 4 (see cp15_op).
constexpr u32 cp15_op(u32 opc1, u32 crn, u32 crm, u32 opc2) { return opc1 << 16 | crn << 12 | crm << 8 | opc2 << 4; }
void cp15_mcr(Context& c, u32 op, u32 value, u32 pc);
u32 cp15_mrc(Context& c, u32 op, u32 pc);
// Wait for interrupt (c7, c0, 4 and c7, c8, 2): the halt hook. Stops until the scheduler exists (step 3).
void cp15_wait(Context& c, u32 pc);

// ---- Modes -------------------------------------------------------------------------------------
// MSR CPSR_<fields>, value for fields beyond the flags (I, F, mode): `mask` is the CPSR byte mask
// the instruction names (bit 0 = c, 1 = x, 2 = s, 3 = f). Flags in the context must be current; the
// registers are reloaded afterwards (a mode change swaps the banked registers).
void msr_cpsr(Context& c, u32 mask, u32 value, u32 pc);
// The CPSR as MRS reads it.
inline u32 cpsr_read(const Context& c) { return c.flags | c.cpsr; }
// SUBS PC, LR, #n / MOVS PC, LR / LDM ... {PC}^: CPSR := SPSR (a mode change), and the PC is `target`.
// Returns the guest address control continues at (bit 0 set when the restored CPSR is Thumb).
u32 exception_return(Context& c, u32 target, u32 pc);
// The registers of the User/System bank, for LDM/STM with the S bit and no PC (r0-r14).
u32 user_reg_get(const Context& c, u32 n);
void user_reg_set(Context& c, u32 n, u32 value);
// Swaps the banked registers for a change of mode (exposed for the selftest and the interrupt entry).
void bank_switch(Context& c, u32 new_mode);

// ---- Stops generated code names ----------------------------------------------------------------
[[noreturn]] void stop_return_mismatch(Context& c, u32 got, u32 expected, u32 site);
// A call through a register at a site listed in knowledge/hints/outer_frame_returns.tsv came back to `got` instead of `expected`. It is allowed only when the callee is the one the
// row lists (`callee` is where the call went, `listed_callee` what the row says) and a native frame active on this guest thread expects `got` (Context::frames: the interrupt entry's
// expects the BIOS return address): the call then returns `got` in turn and control unwinds to that frame. Anything else stops with ReturnMismatch, as every other call does.
u32 unwind_return(Context& c, u32 got, u32 expected, u32 site, u32 callee, u32 listed_callee);
[[noreturn]] void stop_not_entry(Context& c, u32 target, u32 site, const char* text);
[[noreturn]] void stop_flow_off_end(Context& c, u32 pc);
[[noreturn]] void stop_jump_table(Context& c, u32 index, u32 size, u32 site);
[[noreturn]] void stop_overlay(Context& c, u32 target, u32 site);
[[noreturn]] void stop_undefined(Context& c, u32 pc, u32 word);
[[noreturn]] void stop_unsupported(Context& c, u32 pc, u32 word, const char* text);
[[noreturn]] void stop_breakpoint(Context& c, u32 pc);
[[noreturn]] void stop_coprocessor(Context& c, u32 pc, u32 word);

}  // namespace ndogs
