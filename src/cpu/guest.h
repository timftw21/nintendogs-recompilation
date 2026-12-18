#pragma once
// The header every generated shard includes (as a precompiled header): inline semantic helpers for the
// ARM and Thumb instructions the emitter translates (DESIGN.txt section 2).
//
//  - memory: loads and stores are plain host accesses at base + guest address (cpu/layout.h). The
//    ARM rules live here: unaligned LDR and SWP rotate, stores force alignment, LDRH and LDRSH follow
//    each core (ARM9: the aligned halfword; ARM7: LDRH rotates by 8, LDRSH of an odd address is an LDRSB).
//    Generated code builds with -fwrapv and -fno-strict-aliasing.
//  - shifts by register (amounts of 32 and above) with the shifter's carry-out, the saturating and
//    halfword-multiply arithmetic of ARMv5TE with the sticky Q flag, CLZ
//  - everything else (mode changes, SWI, CP15, I/O, stops) is declared in cpu/runtime.h
//
// Keep it lean: it is parsed into every shard. Large or rarely used operations live in the runtime
// library (src/cpu/runtime.cpp) and are only declared here.

#include <immintrin.h>

#include <cstdint>
#include <cstring>

#include "cpu/context.h"
#include "cpu/dispatch.h"
#include "cpu/layout.h"
#include "cpu/runtime.h"
#include "cpu/stop.h"

namespace ndogs {

#define G_INLINE inline __attribute__((always_inline))
#define G_LIKELY(x) __builtin_expect(!!(x), 1)
#define G_UNLIKELY(x) __builtin_expect(!!(x), 0)

// ---------------------------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------------------------

// Plain accesses at base + address. The address is a u32, so it zero-extends; nothing is checked.
template <u64 Base>
struct Mem {
    static G_INLINE u8* at(u32 a) { return reinterpret_cast<u8*>(Base + a); }
    static G_INLINE u32 ld8(u32 a) { return *at(a); }
    static G_INLINE u32 ld16(u32 a) {
        u16 v;
        __builtin_memcpy(&v, at(a), 2);
        return v;
    }
    static G_INLINE u32 ld32(u32 a) {
        u32 v;
        __builtin_memcpy(&v, at(a), 4);
        return v;
    }
    static G_INLINE void st8(u32 a, u32 v) { *at(a) = static_cast<u8>(v); }
    static G_INLINE void st16(u32 a, u32 v) {
        const u16 x = static_cast<u16>(v);
        __builtin_memcpy(at(a), &x, 2);
    }
    static G_INLINE void st32(u32 a, u32 v) { __builtin_memcpy(at(a), &v, 4); }
};

G_INLINE u32 ror32(u32 x, u32 n) { return __builtin_rotateright32(x, n & 31); }

// Guest targets encode Thumb state in bit zero. ARM destinations are word-aligned.
G_INLINE u32 exchange_target(u32 value) { return value & 1u ? value : value & ~3u; }

// The ARM9 (ARM946E-S, ARMv5TE).
struct M9 : Mem<layout::kArm9Base> {
    static G_INLINE u32 ldr(u32 a) { return ror32(ld32(a & ~3u), (a & 3) << 3); }
    static G_INLINE u32 ldrh(u32 a) { return ld16(a & ~1u); }
    static G_INLINE u32 ldrsh(u32 a) { return static_cast<u32>(static_cast<s32>(static_cast<s16>(ld16(a & ~1u)))); }
    static G_INLINE u32 ldrsb(u32 a) { return static_cast<u32>(static_cast<s32>(static_cast<s8>(ld8(a)))); }
    static G_INLINE u32 ldrb(u32 a) { return ld8(a); }
    static G_INLINE void str(u32 a, u32 v) { st32(a & ~3u, v); }
    static G_INLINE void strh(u32 a, u32 v) { st16(a & ~1u, v); }
    // GBATEK, DS Memory Maps: palette, VRAM and OAM ignore ARM9 byte writes.
    // VRAM mapped as ARM7 work RAM still accepts byte writes through M7.
    static G_INLINE void strb(u32 a, u32 v) {
        if (a < 0x05000000u || a >= 0x08000000u) st8(a, v);
    }
    // SWP loads with the rotation and stores the register unrotated at the aligned address.
    static G_INLINE u32 swp(u32 a, u32 v) {
        const u32 old = ldr(a);
        st32(a & ~3u, v);
        return old;
    }
    static G_INLINE u32 swpb(u32 a, u32 v) {
        const u32 old = ld8(a);
        strb(a, v);
        return old;
    }
};

// The ARM7 (ARM7TDMI, ARMv4T).
struct M7 : Mem<layout::kArm7Base> {
    static G_INLINE u32 ldr(u32 a) { return ror32(ld32(a & ~3u), (a & 3) << 3); }
    static G_INLINE u32 ldrh(u32 a) { return ror32(ld16(a & ~1u), (a & 1) << 3); }
    static G_INLINE u32 ldrsh(u32 a) {
        return (a & 1) ? static_cast<u32>(static_cast<s32>(static_cast<s8>(ld8(a)))) : static_cast<u32>(static_cast<s32>(static_cast<s16>(ld16(a))));
    }
    static G_INLINE u32 ldrsb(u32 a) { return static_cast<u32>(static_cast<s32>(static_cast<s8>(ld8(a)))); }
    static G_INLINE u32 ldrb(u32 a) { return ld8(a); }
    static G_INLINE void str(u32 a, u32 v) { st32(a & ~3u, v); }
    static G_INLINE void strh(u32 a, u32 v) { st16(a & ~1u, v); }
    static G_INLINE void strb(u32 a, u32 v) { st8(a, v); }
    static G_INLINE u32 swp(u32 a, u32 v) {
        const u32 old = ldr(a);
        st32(a & ~3u, v);
        return old;
    }
    static G_INLINE u32 swpb(u32 a, u32 v) {
        const u32 old = ld8(a);
        st8(a, v);
        return old;
    }
};

// Whether an access at `a` belongs to the I/O handlers (the top byte is 0x04). Sites whose base
// generation cannot prove ordinary memory test this before the plain access.
G_INLINE bool io_range(u32 a) { return (a >> 24) == 4; }

// Whether a block transfer of `span` + 4 bytes starting at `a` touches the I/O range (one compare).
G_INLINE bool io_span(u32 a, u32 span) { return static_cast<u32>(a + span - layout::kIoBegin) < (layout::kIoEnd - layout::kIoBegin) + span; }

// A loop back-edge keeps loads of memory the other CPU or an interrupt writes inside the loop.
G_INLINE void back_edge_barrier() { __asm__ volatile("" ::: "memory"); }

// ---------------------------------------------------------------------------------------------
// Shifts by register (the amount is Rs & 255). Each returns the shifted value; the *_c form the
// carry-out, given the carry-in (an amount of 0 leaves it unchanged). Immediate shifts are
// written out by the emitter, where the amount is known.
// ---------------------------------------------------------------------------------------------

G_INLINE u32 lsl_reg(u32 v, u32 s) { return s < 32 ? v << s : 0; }
G_INLINE u32 lsr_reg(u32 v, u32 s) { return s < 32 ? v >> s : 0; }
G_INLINE u32 asr_reg(u32 v, u32 s) { return static_cast<u32>(static_cast<s32>(v) >> (s < 32 ? s : 31)); }
G_INLINE u32 ror_reg(u32 v, u32 s) { return ror32(v, s & 31); }  // 32, 64... leave the value, as the hardware's rotate does
G_INLINE bool lsl_reg_c(u32 v, u32 s, bool cin) { return s == 0 ? cin : s <= 32 ? ((v >> (32 - s)) & 1) != 0 : false; }
G_INLINE bool lsr_reg_c(u32 v, u32 s, bool cin) { return s == 0 ? cin : s <= 32 ? ((v >> (s - 1)) & 1) != 0 : false; }
G_INLINE bool asr_reg_c(u32 v, u32 s, bool cin) { return s == 0 ? cin : ((v >> (s < 32 ? s - 1 : 31)) & 1) != 0; }
G_INLINE bool ror_reg_c(u32 v, u32 s, bool cin) { return s == 0 ? cin : ((v >> (((s & 31) ? (s & 31) : 32) - 1)) & 1) != 0; }

// ---------------------------------------------------------------------------------------------
// ARMv5TE DSP arithmetic. Q is sticky: these only ever set it.
// ---------------------------------------------------------------------------------------------

G_INLINE u32 sat32(s64 v, bool& q) {
    if (v > INT32_MAX) {
        q = true;
        return 0x7FFFFFFFu;
    }
    if (v < INT32_MIN) {
        q = true;
        return 0x80000000u;
    }
    return static_cast<u32>(static_cast<s32>(v));
}
G_INLINE u32 qadd(u32 a, u32 b, bool& q) { return sat32(static_cast<s64>(static_cast<s32>(a)) + static_cast<s32>(b), q); }
G_INLINE u32 qsub(u32 a, u32 b, bool& q) { return sat32(static_cast<s64>(static_cast<s32>(a)) - static_cast<s32>(b), q); }
// QDADD Rd, Rm, Rn = QADD(Rm, SAT(2 * Rn)); QDSUB likewise. Pass Rm as `a` and Rn as `b`.
G_INLINE u32 qdadd(u32 a, u32 b, bool& q) { return qadd(a, sat32(static_cast<s64>(static_cast<s32>(b)) * 2, q), q); }
G_INLINE u32 qdsub(u32 a, u32 b, bool& q) { return qsub(a, sat32(static_cast<s64>(static_cast<s32>(b)) * 2, q), q); }

// A signed 16-bit half of a register: x = 0 the bottom, 1 the top.
G_INLINE s32 half(u32 v, int top) { return static_cast<s16>(top ? v >> 16 : v); }
// SMLAxy and SMLAWy accumulate: Q is set when the 32-bit sum overflows, and the wrapped result is kept.
G_INLINE u32 acc_q(s64 product, u32 acc, bool& q) {
    const s64 sum = product + static_cast<s32>(acc);
    if (sum != static_cast<s32>(sum)) q = true;
    return static_cast<u32>(sum);
}
// The 48-bit product of SMULWy and SMLAWy: (Rm * half(Rs)) >> 16.
G_INLINE s64 mul_w(u32 rm, u32 rs, int top) { return (static_cast<s64>(static_cast<s32>(rm)) * half(rs, top)) >> 16; }

G_INLINE u32 clz(u32 x) { return _lzcnt_u32(x); }

}  // namespace ndogs

using namespace ndogs;
