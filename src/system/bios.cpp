#include "system/bios.h"

#include <cmath>

#include "cpu/arena.h"
#include "cpu/stop.h"
#include "system/hardware_names.h"
#include "system/machine.h"

namespace ndogs {

namespace {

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

[[noreturn]] void stop_swi(Context& c, u32 pc, u32 number, u32 comment, const char* text) {
    StopDetail d;
    d.pc = pc;
    d.value = number;
    d.extra = comment;
    d.text = text;
    guest_stop(c, StopReason::UnboundSwi, d);
}

// What the ARM7 spends in the BIOS around SWI 03h's loop. The BIOS is not dumped; GBATEK (BIOS Functions) says that its SWI handler saves SPSR, R11, R12 and R14 on the Supervisor stack and goes on in
// System mode. An open replacement that does the same (melonDS freebios/bios_common.S, swi_handler to swi_complete) gives the count, with GBATEK's instruction times (S, N and I are all 1 cycle in the
// BIOS and in the ARM7's WRAM, 32 bits wide without wait states):
//   entry  28: the exception 3, B 3, STM of 3 words 4, MRS 1, STM of SPSR 2, AND 1, ORR 1, LDRB of the comment 3, MSR 1, STM of LR 2, CMP and MOV 2, LDR PC through the table 5
//   loop   4n + 1: SUBS 1 and BGT 3 a turn, the last BGT, not taken, 1; then B to the exit 3
//   exit   17: LDM of LR 3, MOV and MSR 2, LDM of SPSR 3, MSR 1, LDM of 3 words 5, MOVS PC,LR 3
// Together 4n + 46; the real handler may differ by a few cycles. It matters where the game waits in a loop of the shortest waits: the backup library's (0x038033e4) calls this with r0 = 0 until enough
// scanlines have passed. At 4 cycles a turn the 32 page writes of one save took 5.7 million turns, and play could not keep up with the console while it saved.
constexpr u64 kArm7WaitCall = 46;

}  // namespace

u16 bios_crc16(u16 initial, std::span<const u8> bytes) {
    u32 crc = initial;
    for (const u8 b : bytes) {
        crc ^= b;
        for (int i = 0; i < 8; ++i) crc = (crc & 1) ? (crc >> 1) ^ 0xA001u : crc >> 1;
    }
    return static_cast<u16>(crc);
}

std::string bios_status(int cpu, u32 number) {
    switch (number) {
        case 0x03: case 0x0B: case 0x0E: return "implemented";
        case 0x06: case 0x07: case 0x08: case 0x1A: case 0x1B: case 0x1C: return cpu == 1 ? "implemented" : "missing";
        case kSemihosting: return "stops";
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
    const u32 called = swi_called(number, comment);

    auto unbound = [&](const char* text) {
        FrontierEntry f;
        f.cpu = idx;
        f.pc = pc;
        f.thread = c.thread;
        f.value = called;
        f.what = std::format("SWI 0x{:02x} {}", called, swi_name(cpu, called));
        f.device = "bios";
        m.note_frontier(f);
        if (!m.options.survey) stop_swi(c, pc, called, comment, text);
    };

    if (called == kSemihosting) {  // the C library printing, reading a key or exiting: no debugger is there to answer, and a console's BIOS would run function 12h on these registers
        static std::string keep;
        const std::string_view operation = semihosting_operation(c.r[0]);
        keep = std::format("an ARM semihosting call, which only a debugger answers: operation 0x{:02x}{}{}", c.r[0], operation.empty() ? "" : " ", operation);
        unbound(keep.c_str());
        return;
    }
    ++m.swi_hits[idx][number & 0xFF];

    switch (number) {
        case 0x03: {  // WaitByLoop: a loop of SUB R0,1 / BGT in the BIOS ROM
            const s32 count = static_cast<s32>(c.r[0]);
            const u64 iterations = count > 0 ? static_cast<u64>(count) : 1;
            // GBATEK (BIOS Misc Functions, SWI 03h) gives no cycles per iteration, only the r0 that waits 1 ms: 20BAh (8,378) on the ARM7 at 33.51 MHz, 20BAh * 2 on the
            // ARM9 at 67.03 MHz with the BIOS cached and 20BAh / 2 with it not. 1 ms is 33,514 master cycles: 4.00 per iteration on the ARM7, 2.00 on the cached ARM9, 8.00 on
            // the uncached ARM9. The ARM9 is cached when the instruction cache is on (CP15 control bit 12) and the protection region that covers 0xFFFF0000 is instruction
            // cachable (the SDK's start-up code sets both: knowledge/cp15_operations.tsv, 0x02000a20-0x02000ac4).
            u64 per_iteration = 4, call = kArm7WaitCall;
            if (idx == 0) {
                call = 0;  // not counted: the ARM9 makes about a thousand of these calls, all while it starts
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
            m.cpu_wait_cycles(idx, call + iterations * per_iteration);
            break;
        }
        case 0x06:  // Halt (ARM7; the ARM9 halts through CP15): until IE & IF is nonzero, whatever IME and the CPSR say
            if (idx == 1) {
                m.cpu_halt(1);
                break;
            }
            unbound("Halt on the ARM9 is a CP15 wait: the game does not use the SWI");
            break;
        // Sleep (ARM7): a halt that ends when IE & IF is nonzero (the lid and keys wake it). On the console most of the hardware, sound and video included, is paused meanwhile (GBATEK, DS
        // Power Control, HALTCNT); here virtual time goes on, with its VBlanks and timers. The SDK leaves only the wake-up sources enabled in IE and the game stops its sounds first, so what
        // the game sees of it is that OS_GetTick has moved on by the length of the sleep.
        case 0x07:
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
            const u32 s = src & ~(unit - 1), d = dst & ~(unit - 1);
            // The ARM7's BIOS rejects a source that starts in the BIOS area (0..0x3FFF): it does nothing (GBATEK, BIOS Memory Copy).
            if (idx == 1 && s < 0x4000) break;
            // The BIOS transfers forward, one unit at a time. A later read can see an earlier store.
            u32 value = 0;
            for (u32 i = 0; i < count; ++i) {
                const u32 from = s + i * unit, to = d + i * unit;
                if (!fill || i == 0) {
                    if (layout::is_io(from)) value = m.io_read(c, from, unit, pc);
                    else std::memcpy(&value, arena_ptr(cpu, from), unit);
                }
                if (layout::is_io(to)) m.io_write(c, to, unit, value, pc);
                else std::memcpy(arena_ptr(cpu, to), &value, unit);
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
