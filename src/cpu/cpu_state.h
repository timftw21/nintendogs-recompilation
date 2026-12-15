#pragma once
// The architectural state of one CPU as the checks compare it, and its conversions: the registers of every mode, the CPSR and
// the PC. A Context keeps the running mode's registers in r[] and parks the others in bank arrays; Unicorn keeps them the
// same way and shows the banked registers of a mode only after the CPSR selects it. ArchState is the neutral form both
// convert to, so a difference is a difference of state and never of representation.

#include <string>
#include <vector>

#include "cpu/context.h"

namespace ndogs {

struct ArchState {
    u32 r[8] = {};                              // r0-r7
    u32 usr_r8_12[5] = {};                      // r8-r12 of every mode but FIQ
    u32 fiq_r8_12[5] = {};                      // r8-r12 of FIQ
    u32 sp[kBankCount] = {}, lr[kBankCount] = {}, spsr[kBankCount] = {};  // by bank_index; bank 0 (User and System) has no SPSR
    u32 cpsr = 0;                               // N Z C V Q, I, F, T and the mode
    u32 pc = 0;                                 // before: the address of the instruction. after: where control continues (bit 0: Thumb)
};

// The mode each bank is read and written through.
inline constexpr u32 kBankModes[kBankCount] = {kModeSys, kModeFiq, kModeIrq, kModeSvc, kModeAbt, kModeUnd};

bool valid_mode(u32 mode);

// The Context a state describes: the running mode's registers in r[], the other banks parked, T not stored.
void arch_to_context(const ArchState& s, Context& c, u32 cpu);
// The state a Context describes, with `pc` as the address control continues at (bit 0 gives T).
ArchState arch_from_context(const Context& c, u32 pc);

// What differs, as short descriptions ("r3 0x00000001 != 0x00000002", "cpsr.N"). `full` compares every bank, otherwise only the
// running mode's view. The CPSR compares N Z C V, Q (ARM9 only), I, F and the mode; T is carried by the pc.
void arch_compare(const ArchState& reference, const ArchState& actual, bool full, u32 cpu, std::vector<std::string>& differences);

std::string arch_describe(const ArchState& s, bool full);

}  // namespace ndogs
