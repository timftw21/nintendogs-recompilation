#pragma once
// The guest CPU context (DESIGN.txt section 2): everything guest code can observe about one CPU.
//
// Generated functions have the shape `u32 f(Context& c)`: they return the guest address control
// returns to (bit 0 set for Thumb), which the caller checks against its own return address. Each
// function promotes the registers it uses to local variables, loads them from the context on entry
// and writes the ones it changed back before every call, indirect transfer, tail call, SWI, CP15
// operation, I/O handler and stop (and reloads after what can change them). The context is
// therefore the only place registers live between functions, and the only thing a call passes.
//
// Registers and modes: `r` holds R0-R14 of the current mode; a mode change swaps the banked
// registers in a runtime helper (cpu/runtime.cpp). `flags` holds N, Z, C, V and Q (bits 31..27 of
// the CPSR) and is valid after a spill; `cpsr` holds the other CPSR bits (I, F and the mode; T is
// the state of the running function and is never stored). R15 holds a PC only at the boundaries
// the runtime reports (stops, services); generated code computes PC reads as constants.

// The C headers, not the C++ ones: the setup compiles the player's translated code as a DLL with Clang's freestanding headers alone (src/setup/,
// NDOGS_MODULE), so the headers that code includes (this one, layout.h, runtime.h, stop.h, dispatch.h, guest.h) need no C++ library there.
#include <stddef.h>
#include <stdint.h>

// What crosses between the game module (nintendogs-guest.dll, NDOGS_MODULE) and the game that loads it (built with NDOGS_PLAYER by the setup preset):
// the runtime functions and data the translated code reaches. Empty in a developer build, where the translated code is linked in.
#if defined(NDOGS_MODULE)
#define NDOGS_API __declspec(dllimport)
#elif defined(NDOGS_PLAYER)
#define NDOGS_API __declspec(dllexport)
#else
#define NDOGS_API
#endif

namespace ndogs {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s8 = int8_t;
using s16 = int16_t;
using s32 = int32_t;
using s64 = int64_t;

// Processor modes (CPSR bits 4..0).
inline constexpr u32 kModeUsr = 0x10, kModeFiq = 0x11, kModeIrq = 0x12, kModeSvc = 0x13, kModeAbt = 0x17, kModeUnd = 0x1B, kModeSys = 0x1F;
inline constexpr u32 kModeMask = 0x1F;
inline constexpr u32 kCpsrI = 0x80, kCpsrF = 0x40, kCpsrT = 0x20;
inline constexpr u32 kFlagN = 1u << 31, kFlagZ = 1u << 30, kFlagC = 1u << 29, kFlagV = 1u << 28, kFlagQ = 1u << 27;
inline constexpr u32 kFlagsMask = 0xF8000000;

// Index into the banked-register arrays: User and System share one set.
constexpr int bank_index(u32 mode) {
    switch (mode & kModeMask) {
        case kModeFiq: return 1;
        case kModeIrq: return 2;
        case kModeSvc: return 3;
        case kModeAbt: return 4;
        case kModeUnd: return 5;
        default: return 0;
    }
}
inline constexpr int kBankCount = 6;

constexpr bool valid_mode(u32 mode) {
    mode &= kModeMask;
    return mode == kModeUsr || mode == kModeSys || bank_index(mode) != 0;
}

// The ARM946E-S control state MCR p15 records (cpu/runtime.cpp). Step 3's memory views follow it.
struct Cp15State {
    u32 control = 0x00000078;  // c1, c0, 0 (reset value)
    u32 data_cachable = 0, inst_cachable = 0, data_write_buffer = 0;  // c2 and c3
    u32 data_access = 0, inst_access = 0;                              // c5, extended permissions
    u32 region[8] = {};                                                // c6, c0..c7
    u32 dtcm = 0, itcm = 0;                                            // c9, c1, 0 and 1
    u32 dcache_lockdown = 0, icache_lockdown = 0;                      // c9, c0
    u32 trace_process_id = 0;                                          // c13
};

// A native frame that expects the guest code it called to come back to `expected`: the interrupt entry's (the BIOS's return address). Frames chain on the host stack of the
// fiber that made the call, innermost first, so the chain is the running guest thread's own (system/threads.cpp saves and restores the head across a thread switch).
struct ReturnFrame {
    ReturnFrame* outer;
    u32 expected;
};

struct alignas(64) Context {
    u32 r[16];        // R0-R14 of the current mode; r[15] only where a boundary stores the PC
    u32 flags;        // N Z C V Q in bits 31..27, the rest zero
    u32 cpsr;         // I, F and the mode (bits 7..0), the rest zero; T is never stored
    u32 spsr;         // the current mode's SPSR (all bits; modes without one leave it unused)
    u32 pending;      // nonzero: the next safe point calls irq_service (a one-load check)
    u32 jump_target;  // hand-over for indirect tail calls (dispatch_jump): the target and the address of the branch
    u32 jump_site;
    u32 cpu;          // 9 or 7
    u32 thread;       // identifies the guest thread in stop reports (0 until threads exist)

    // The register sets of the modes that are not running. r8-r12 differ only for FIQ.
    u32 usr_r8_12[5];  // User/System/IRQ/SVC/ABT/UND r8-r12 while FIQ runs
    u32 fiq_r8_12[5];  // FIQ r8-r12 while another mode runs
    u32 bank_sp[kBankCount], bank_lr[kBankCount], bank_spsr[kBankCount];

    Cp15State cp15;   // ARM9 only

    // The native frames active on the running guest thread (see ReturnFrame), and the listed call sites that unwound to one (runtime.h unwind_return), counted per site.
    ReturnFrame* frames;
    struct OuterReturn {
        u32 site, expected, got;
        u64 count;
    };
    static constexpr u32 kOuterReturnSites = 8;
    OuterReturn outer_returns[kOuterReturnSites];
    u32 outer_return_sites;
};

static_assert(alignof(Context) == 64);

// A translated function, a binding stub or any other guest-callable entry: it returns the guest
// address control returns to (bit 0 set: Thumb).
using GuestFn = u32 (*)(Context&);

}  // namespace ndogs
