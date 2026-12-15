// The ARM9's divider and square-root unit (DESIGN.txt section 3, GBATEK "DS Maths"): exact for every mode and for division by zero, and always ready.
// A result is computed when a register that starts the operation is written; the busy flag is never set (the unit finishes before the next instruction).

#include "system/machine.h"

namespace ndogs {

namespace {

struct Math {
    u16 divcnt = 0, sqrtcnt = 0;
    s64 numer = 0, denom = 0, result = 0, remainder = 0;
    u64 sqrt_param = 0;
    u32 sqrt_result = 0;
};
Math g_math;
u64 g_divisions = 0, g_roots = 0;  // one machine at a time: the ARM9's unit (the state is reset by the machine's construction through math_reset)

u32 isqrt64(u64 v) {
    u64 root = 0, bit = 1ull << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= root + bit) {
            v -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return static_cast<u32>(root);
}

void divide() {
    Math& d = g_math;
    ++g_divisions;
    const u32 mode = d.divcnt & 3;
    d.divcnt &= ~0x4000;
    if (d.denom == 0) d.divcnt |= 0x4000;  // set when the full 64-bit denominator is zero, even in the 32-bit mode
    if (mode == 0) {
        const s32 n = static_cast<s32>(d.numer), q = static_cast<s32>(d.denom);
        if (q == 0) {
            // Division by zero: the remainder is the numerator, the quotient +1 or -1 (the sign opposite the numerator's) with the upper 32 bits inverted.
            d.remainder = n;
            d.result = n < 0 ? 0xFFFFFFFF00000001ll : 0x00000000FFFFFFFFll;
        } else if (n == INT32_MIN && q == -1) {
            d.result = 0x0000000080000000ll;  // -MAX instead of +MAX, the upper 32 bits inverted (GBATEK)
            d.remainder = 0;
        } else {
            d.result = n / q;
            d.remainder = n % q;
        }
        return;
    }
    const s64 n = d.numer;
    const s64 q = mode == 2 ? d.denom : static_cast<s64>(static_cast<s32>(d.denom));
    if (q == 0) {
        d.remainder = n;
        d.result = n < 0 ? 1 : -1;
    } else if (n == INT64_MIN && q == -1) {
        d.result = INT64_MIN;
        d.remainder = 0;
    } else {
        d.result = n / q;
        d.remainder = n % q;
    }
}

void square_root() {
    Math& s = g_math;
    ++g_roots;
    s.sqrt_result = isqrt64((s.sqrtcnt & 1) ? s.sqrt_param : (s.sqrt_param & 0xFFFFFFFFull));
}

u32 lo(u64 v) { return static_cast<u32>(v); }
u32 hi(u64 v) { return static_cast<u32>(v >> 32); }
void set_lo(s64& v, u32 x) { v = static_cast<s64>((static_cast<u64>(v) & 0xFFFFFFFF00000000ull) | x); }
void set_hi(s64& v, u32 x) { v = static_cast<s64>((static_cast<u64>(v) & 0xFFFFFFFFull) | (static_cast<u64>(x) << 32)); }

}  // namespace

void math_reset() { g_math = Math{}; g_divisions = g_roots = 0; }
void math_counts(u64& divisions, u64& roots) {
    divisions = g_divisions;
    roots = g_roots;
}
// Test access: the results the unit holds.
void math_state(s64& result, s64& remainder, u32& sqrt_result, u16& divcnt) {
    result = g_math.result;
    remainder = g_math.remainder;
    sqrt_result = g_math.sqrt_result;
    divcnt = g_math.divcnt;
}

void register_math(std::vector<IoReg>& regs) {
    auto add = [&](u32 address, u8 width, const char* name, IoReadFn r, IoWriteFn w) {
        IoReg x;
        x.address = address;
        x.width = width;
        x.cpus = 1;  // the ARM9
        x.name = name;
        x.device = "math";
        x.read = r;
        x.write = w;
        regs.push_back(x);
    };
    add(0x04000280, 2, "DIVCNT", [](Machine&, int, u32) -> u32 { return g_math.divcnt; }, [](Machine&, int, u32, u32 v) { g_math.divcnt = static_cast<u16>((g_math.divcnt & 0xC000) | (v & 3)); divide(); });
    add(0x04000290, 4, "DIV_NUMER", [](Machine&, int, u32) -> u32 { return lo(g_math.numer); }, [](Machine&, int, u32, u32 v) { set_lo(g_math.numer, v); divide(); });
    add(0x04000294, 4, "DIV_NUMER+4", [](Machine&, int, u32) -> u32 { return hi(g_math.numer); }, [](Machine&, int, u32, u32 v) { set_hi(g_math.numer, v); divide(); });
    add(0x04000298, 4, "DIV_DENOM", [](Machine&, int, u32) -> u32 { return lo(g_math.denom); }, [](Machine&, int, u32, u32 v) { set_lo(g_math.denom, v); divide(); });
    add(0x0400029C, 4, "DIV_DENOM+4", [](Machine&, int, u32) -> u32 { return hi(g_math.denom); }, [](Machine&, int, u32, u32 v) { set_hi(g_math.denom, v); divide(); });
    add(0x040002A0, 4, "DIV_RESULT", [](Machine&, int, u32) -> u32 { return lo(g_math.result); }, nullptr);
    add(0x040002A4, 4, "DIV_RESULT+4", [](Machine&, int, u32) -> u32 { return hi(g_math.result); }, nullptr);
    add(0x040002A8, 4, "DIVREM_RESULT", [](Machine&, int, u32) -> u32 { return lo(g_math.remainder); }, nullptr);
    add(0x040002AC, 4, "DIVREM_RESULT+4", [](Machine&, int, u32) -> u32 { return hi(g_math.remainder); }, nullptr);
    add(0x040002B0, 2, "SQRTCNT", [](Machine&, int, u32) -> u32 { return g_math.sqrtcnt; }, [](Machine&, int, u32, u32 v) { g_math.sqrtcnt = static_cast<u16>(v & 1); square_root(); });
    add(0x040002B4, 4, "SQRT_RESULT", [](Machine&, int, u32) -> u32 { return g_math.sqrt_result; }, nullptr);
    add(0x040002B8, 4, "SQRT_PARAM", [](Machine&, int, u32) -> u32 { return lo(g_math.sqrt_param); }, [](Machine&, int, u32, u32 v) { g_math.sqrt_param = (g_math.sqrt_param & 0xFFFFFFFF00000000ull) | v; square_root(); });
    add(0x040002BC, 4, "SQRT_PARAM+4", [](Machine&, int, u32) -> u32 { return hi(g_math.sqrt_param); }, [](Machine&, int, u32, u32 v) { g_math.sqrt_param = (g_math.sqrt_param & 0xFFFFFFFFull) | (static_cast<u64>(v) << 32); square_root(); });
}

}  // namespace ndogs
