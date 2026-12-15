#include "system/bios.h"

#include <cmath>

#include "cpu/arena.h"
#include "cpu/dispatch.h"
#include "cpu/stop.h"
#include "system/hardware_names.h"
#include "system/machine.h"

namespace ndogs {

namespace {

constexpr u32 kBiosReturn = 0xFFFF0100;  // where a callback the BIOS makes returns to (inside the BIOS's address range, never executed)

// ---- the tables ----------------------------------------------------------------------------------------------------------------------
// knowledge/bios_tables.tsv: how each table was established. The BIOS is not dumped. Each table is a rule, and the rule's output matches the
// table of an independent open reimplementation entry for entry (selftests compare SHA-256 checksums; the reference was read only to compare):
//   sine:   entry(i) = round(sin(i * pi / 128) * 0x7FFF), i = 0..0x3F.
//   pitch:  entry(i) = round((2 ^ (i / 768) - 1) * 0x10000), i = 0..0x2FF.
//   volume: decibel steps of 0.1 dB (index 723 = 0 dB): x = 128 * 10 ^ ((i - 723) / 200) * m, m the hardware divider the SDK picks by index
//           (16 below 483, 4 from 483, 2 from 603, 1 from 663), entry(i) = round(x) with 128 and above saturating to 127 and 127 itself
//           stepping down to 126 (the rule has no independent basis for that step: the reference's table needs it at indices 602, 662 and 722).
struct Tables {
    u16 sine[64];
    u16 pitch[768];
    u8 volume[724];
    Tables() {
        const double pi = 3.14159265358979323846;
        for (int i = 0; i < 64; ++i) sine[i] = static_cast<u16>(std::llround(std::sin(i * pi / 128.0) * 32767.0));
        for (int i = 0; i < 768; ++i) pitch[i] = static_cast<u16>(std::llround((std::exp2(i / 768.0) - 1.0) * 65536.0));
        for (int i = 0; i < 724; ++i) {
            const double divider = i < 483 ? 16.0 : i < 603 ? 4.0 : i < 663 ? 2.0 : 1.0;
            const long long r = std::llround(128.0 * std::pow(10.0, (i - 723) / 200.0) * divider);
            volume[i] = static_cast<u8>(r >= 128 ? 127 : r == 127 ? 126 : r);
        }
    }
};
const Tables& tables() {
    static const Tables t;
    return t;
}

// ---- calling the guest from a BIOS routine -----------------------------------------------------------------------------------------------
// A BIOS routine that calls back into the game (the LZ77 reader's callbacks) runs the translated function with LR pointing into the BIOS.
// The BIOS runs in SVC mode with its own registers, so everything but R0 is restored afterwards.
u32 call_guest(Context& c, u32 target, u32 pc, u32 r0, u32 r1 = 0, u32 r2 = 0) {
    u32 saved[16];
    std::memcpy(saved, c.r, sizeof saved);
    const u32 flags = c.flags;
    c.r[0] = r0;
    c.r[1] = r1;
    c.r[2] = r2;
    c.r[14] = kBiosReturn;
    const u32 back = dispatch_call(c, target, pc);
    if ((back & ~1u) != kBiosReturn) stop_return_mismatch(c, back, kBiosReturn, pc);
    const u32 result = c.r[0];
    std::memcpy(c.r, saved, sizeof saved);
    c.flags = flags;
    return result;
}

[[noreturn]] void stop_swi(Context& c, u32 pc, u32 number, u32 comment, const char* text) {
    StopDetail d;
    d.pc = pc;
    d.value = number;
    d.extra = comment;
    d.text = text;
    guest_stop(c, StopReason::UnboundSwi, d);
}

}  // namespace

u16 bios_crc16(u16 initial, std::span<const u8> bytes) {
    u32 crc = initial;
    for (const u8 b : bytes) {
        crc ^= b;
        for (int i = 0; i < 8; ++i) crc = (crc & 1) ? (crc >> 1) ^ 0xA001u : crc >> 1;
    }
    return static_cast<u16>(crc);
}

s32 bios_lz77(u32 header, const std::function<u8()>& next, std::vector<u8>& out, bool sixteen_bit_writes) {
    if (((header >> 4) & 0xF) != 1) return -1;
    const u32 size = header >> 8;
    out.clear();
    out.reserve(size);
    while (out.size() < size) {
        const u8 flags = next();
        for (int bit = 7; bit >= 0 && out.size() < size; --bit) {
            if (!(flags & (1 << bit))) {
                out.push_back(next());
                continue;
            }
            const u8 b0 = next(), b1 = next();
            const u32 length = (b0 >> 4) + 3;
            const u32 field = ((b0 & 0xF) << 8) | b1;
            // The 16-bit writer has not stored the byte just produced when the output length is odd, so a copy from it misreads (GBATEK).
            if (sixteen_bit_writes && field == 0 && (out.size() & 1)) return -2;
            const u32 displacement = field + 1;
            if (displacement > out.size()) return -3;
            for (u32 k = 0; k < length && out.size() < size; ++k) out.push_back(out[out.size() - displacement]);
        }
    }
    return static_cast<s32>(size);
}

std::string bios_status(int cpu, u32 number) {
    switch (number) {
        case 0x03: case 0x0B: case 0x0E: return "implemented";
        case 0x06: case 0x07: case 0x08: case 0x1A: case 0x1B: case 0x1C: return cpu == 1 ? "implemented" : "missing";
        case 0x12: return cpu == 0 ? "implemented" : "missing";
        default: return "missing";
    }
}

u16 bios_sine_entry(u32 index) { return tables().sine[index & 63]; }
u8 bios_volume_entry(u32 index) { return tables().volume[index % 724]; }
std::string bios_table_bytes(int which) {
    const Tables& t = tables();
    if (which == 0) return std::string(reinterpret_cast<const char*>(t.sine), sizeof t.sine);
    if (which == 1) return std::string(reinterpret_cast<const char*>(t.pitch), sizeof t.pitch);
    return std::string(reinterpret_cast<const char*>(t.volume), sizeof t.volume);
}
u16 bios_pitch_entry(u32 index) { return tables().pitch[index % 768]; }

void bios_swi(Machine& m, Context& c, u32 number, u32 comment, u32 pc) {
    const int idx = Machine::index_of(c);
    const Cpu cpu = idx == 0 ? Cpu::arm9 : Cpu::arm7;
    const u32 flags = c.flags;  // a SWI returns with the caller's CPSR restored
    ++m.swi_hits[idx][number & 0xFF];

    auto unbound = [&](const char* text) {
        FrontierEntry f;
        f.cpu = idx;
        f.pc = pc;
        f.thread = c.thread;
        f.value = number;
        f.what = std::format("SWI 0x{:02x} {}", number, swi_name(cpu, number));
        f.device = "bios";
        m.note_frontier(f);
        if (!m.options.survey) stop_swi(c, pc, number, comment, text);
    };

    switch (number) {
        case 0x03: {  // WaitByLoop: a loop of SUB R0,1 / BGT in the BIOS ROM
            const s32 count = static_cast<s32>(c.r[0]);
            const u64 iterations = count > 0 ? static_cast<u64>(count) : 1;
            // GBATEK (BIOS Misc Functions, SWI 03h) gives no cycles per iteration, only the r0 that waits 1 ms: 20BAh (8,378) on the ARM7 at 33.51 MHz, 20BAh * 2 on the
            // ARM9 at 67.03 MHz with the BIOS cached and 20BAh / 2 with it not. 1 ms is 33,514 master cycles: 4.00 per iteration on the ARM7, 2.00 on the cached ARM9, 8.00 on
            // the uncached ARM9. The ARM9 is cached when the instruction cache is on (CP15 control bit 12) and the protection region that covers 0xFFFF0000 is instruction
            // cachable (the SDK's start-up code sets both: knowledge/cp15_operations.tsv, 0x02000a20-0x02000ac4).
            u64 per_iteration = 4;
            if (idx == 0) {
                bool cached = (c.cp15.control & 0x1000) != 0, covered = false;
                for (int region = 7; region >= 0 && cached && !covered; --region) {
                    const u32 r = c.cp15.region[region];
                    if (!(r & 1)) continue;
                    const u64 size = 2ull << ((r >> 1) & 0x1F);
                    const u64 base = r & 0xFFFFF000u;
                    if (0xFFFF0000ull >= base && 0xFFFF0000ull < base + size) covered = true, cached = (c.cp15.inst_cachable >> region) & 1;
                }
                per_iteration = cached && covered ? 2 : 8;
            }
            m.cpu_wait_cycles(idx, iterations * per_iteration);
            break;
        }
        case 0x06:  // Halt (ARM7; the ARM9 halts through CP15): until IE & IF is nonzero, whatever IME and the CPSR say
            if (idx == 1) {
                m.cpu_halt(1);
                break;
            }
            unbound("Halt on the ARM9 is a CP15 wait: the game does not use the SWI");
            break;
        case 0x07:  // Sleep (ARM7): GBATEK documents no details; treated as a halt that ends when IE & IF is nonzero (the lid and keys wake it)
            if (idx == 1) {
                m.cpu_halt(1);
                break;
            }
            unbound("Sleep exists on the ARM7 only");
            break;
        case 0x08: {  // SoundBias (ARM7): step SOUNDBIAS (0x04000504, bits 0-9) to the target, waiting r1 loop iterations between steps
            if (idx != 1) {
                unbound("SoundBias exists on the ARM7 only");
                break;
            }
            const u32 target = c.r[0] ? 0x200 : 0, delay = c.r[1];
            u32 level = m.io_read(c, 0x04000504, 2, pc);
            while ((level & 0x3FF) != target) {
                level = (level & ~0x3FFu) | (((level & 0x3FF) < target) ? (level & 0x3FF) + 1 : (level & 0x3FF) - 1);
                m.io_write(c, 0x04000504, 2, level, pc);
                m.cpu_wait_cycles(idx, static_cast<u64>(delay ? delay : 1) * 4);
            }
            break;
        }
        case 0x0B: {  // CpuSet (GBATEK, BIOS Memory Copy)
            const u32 src = c.r[0], dst = c.r[1], control = c.r[2];
            const u32 count = control & 0x1FFFFF;
            const bool fill = (control >> 24) & 1, word = (control >> 26) & 1;
            if (count == 0) {
                unbound("CpuSet with a count of 0: GBATEK documents no behaviour for it");
                break;
            }
            const u32 unit = word ? 4 : 2;
            const u32 bytes = count * unit;
            const u32 s = src & ~(unit - 1), d = dst & ~(unit - 1);
            // The ARM7's BIOS rejects a source that starts in the BIOS area (0..0x3FFF): it does nothing (GBATEK, BIOS Memory Copy).
            if (idx == 1 && s < 0x4000) break;
            u8* from = arena_ptr(cpu, s);
            u8* to = arena_ptr(cpu, d);
            if (fill) {
                if (word) {
                    u32 v;
                    std::memcpy(&v, from, 4);
                    for (u32 i = 0; i < count; ++i) std::memcpy(to + i * 4, &v, 4);
                } else {
                    u16 v;
                    std::memcpy(&v, from, 2);
                    for (u32 i = 0; i < count; ++i) std::memcpy(to + i * 2, &v, 2);
                }
            } else {
                std::memmove(to, from, bytes);
            }
            break;
        }
        case 0x0E: {  // GetCRC16 (r0 initial value, r1 start, r2 length in bytes): r0 the CRC, r3 the last halfword read
            const u32 start = c.r[1], length = c.r[2];
            const std::span<const u8> bytes(arena_ptr(cpu, start), length);
            c.r[0] = bios_crc16(static_cast<u16>(c.r[0]), bytes);
            if (length >= 2) {
                u16 last;
                std::memcpy(&last, arena_ptr(cpu, start + length - 2), 2);
                c.r[3] = last;
            }
            break;
        }
        case 0x12: {  // LZ77UnCompReadByCallbackWrite16bit (ARM9): r0 source, r1 destination, r2 callback parameter, r3 callback structure
            if (idx != 0) {
                unbound("LZ77UnCompReadByCallbackWrite16bit exists on the ARM9 only");
                break;
            }
            u32 src = c.r[0];
            const u32 dst = c.r[1], parameter = c.r[2], callbacks = c.r[3];
            u32 open, close, get8;
            std::memcpy(&open, arena_ptr(cpu, callbacks), 4);
            std::memcpy(&close, arena_ptr(cpu, callbacks + 4), 4);
            std::memcpy(&get8, arena_ptr(cpu, callbacks + 8), 4);
            const u32 header = call_guest(c, open, pc, src, dst, parameter);
            if (static_cast<s32>(header) < 0) {
                c.r[0] = header;  // the open callback's error code
                break;
            }
            src += 4;
            std::vector<u8> out;
            const s32 size = bios_lz77(header, [&]() -> u8 { return static_cast<u8>(call_guest(c, get8, pc, src++)); }, out, true);
            if (size < 0) {
                unbound(size == -1 ? "LZ77 data with a header that is not type 1" : size == -2 ? "an LZ77 copy from the byte just written to a 16-bit destination (GBATEK: the BIOS misreads it)" : "an LZ77 displacement before the start of the output");
                break;
            }
            if (size & 1) {
                unbound("LZ77 output of an odd size to a 16-bit destination: GBATEK documents no behaviour for the last byte");
                break;
            }
            std::memcpy(arena_ptr(cpu, dst & ~1u), out.data(), out.size());
            s32 result = size;
            if (close) {
                const s32 r = static_cast<s32>(call_guest(c, close, pc, src));
                if (r < 0) result = r;
            }
            c.r[0] = static_cast<u32>(result);
            break;
        }
        case 0x1A:  // GetSineTable (ARM7)
        case 0x1B:  // GetPitchTable (ARM7)
            if (idx != 1) {
                unbound("the sound tables exist on the ARM7 only");
                break;
            }
            if (number == 0x1A) {
                if (c.r[0] > 0x3F) {
                    unbound("GetSineTable with an index above 0x3F: GBATEK says it returns garbage");
                    break;
                }
                c.r[0] = bios_sine_entry(c.r[0]);
            } else {
                if (c.r[0] > 0x2FF) {
                    unbound("GetPitchTable with an index above 0x2FF: GBATEK says it returns garbage");
                    break;
                }
                c.r[0] = bios_pitch_entry(c.r[0]);
            }
            break;
        case 0x1C:  // GetVolumeTable (ARM7)
            if (idx != 1) {
                unbound("the sound tables exist on the ARM7 only");
                break;
            }
            if (c.r[0] > 0x2D3) {
                unbound("GetVolumeTable with an index above 0x2D3: GBATEK says it returns garbage");
                break;
            }
            c.r[0] = bios_volume_entry(c.r[0]);
            break;
        default:
            unbound(nullptr);
            break;
    }
    c.flags = flags;
}

}  // namespace ndogs
