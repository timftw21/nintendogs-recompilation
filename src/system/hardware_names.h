#pragma once
// Names of the DS's memory-mapped registers and BIOS calls, after GBATEK, for
// censuses and reports. Each CPU has its own map.

#include "common/bytes.h"
#include "install/rom.h"

namespace ndogs {

struct IoRegister {
    u32 address = 0;
    u8 size = 0;            // bytes the register spans
    std::string_view name;  // empty when the address is not a known register
    u32 offset = 0;         // the address's offset inside it
};

// The register containing `address` on `cpu`, or an empty name.
IoRegister io_register(Cpu cpu, u32 address);

// "DISPCNT", "DMA1CNT+2", "WIFI+0x03c" or "?" for an address in the I/O space.
std::string io_register_label(Cpu cpu, u32 address);

// The comment field of a semihosting call (Arm, "Semihosting for AArch32 and AArch64": SVC 0x123456 in ARM state): a request to a debugger, with the operation in r0, not a BIOS call. The C
// library's console and exit stubs make them. A BIOS would take bits 16-23 of the comment and see function 12h.
inline constexpr u32 kSemihosting = 0x123456;
// What an SVC with this comment field calls: `number`, the function the BIOS reads from it, or kSemihosting.
constexpr u32 swi_called(u32 number, u32 comment) { return comment == kSemihosting ? kSemihosting : number; }

// The BIOS function behind SWI `number` on `cpu` ("semihosting" for kSemihosting), or an empty view.
std::string_view swi_name(Cpu cpu, u32 number);

// The operation a semihosting call asks for in r0, of those the game's C library has, or an empty view.
std::string_view semihosting_operation(u32 r0);

// The memory region an address falls in, by the DS's fixed map
// ("main RAM", "ITCM", "I/O", "VRAM", ...).
std::string_view memory_region(Cpu cpu, u32 address);

}  // namespace ndogs
