// DMA (DESIGN.txt section 3, GBATEK "DS DMA Transfers"): four channels per CPU. A transfer runs natively at its trigger, instantly (translated code counts
// no cycles); the start modes the game uses are immediate, VBlank and HBlank (and, as their devices arrive, the DS card, the display and the geometry FIFO):
// a mode whose device is not implemented yet stops when a channel is enabled with it, naming the register and the mode.

#include "cpu/arena.h"
#include "cpu/stop.h"
#include "system/devices.h"
#include "system/observe.h"

namespace ndogs {

namespace {

constexpr u32 kBase = 0x040000B0;

u32 count_mask(int cpu, int n) { return cpu == 0 ? 0x1FFFFF : n == 3 ? 0xFFFF : 0x3FFF; }
u32 count_max(int cpu, int n) { return count_mask(cpu, n) + 1; }

// The start timing the control register selects: 0 immediate, 1 VBlank, 2 HBlank, 3 display start, 4 main memory display, 5 DS card, 6 GBA slot, 7 geometry FIFO
// on the ARM9; 0 immediate, 1 VBlank, 2 DS card, 3 GBA slot or wireless on the ARM7.
u32 timing_of(int cpu, u32 control) { return cpu == 0 ? (control >> 11) & 7 : (control >> 12) & 3; }  // DMACNT bits 27-29 on ARM9, 28-29 on ARM7

// The bus sees the underlying main RAM even when the CPU has mapped its private DTCM over it.
u8* bus_pointer(Machine& m, int cpu, u32 address) {
    if (address >= 0x02000000 && address < 0x03000000) return m.mem.physical(phys::kMainRam + (address & (phys::kMainRamSize - 1)));
    if (address < 0x02000000) return nullptr;
    return arena_ptr(cpu == 0 ? Cpu::arm9 : Cpu::arm7, address);
}

u32 read_unit(Machine& m, int cpu, u32 address, u32 unit) {
    if (layout::is_io(address)) return m.io_read(*m.ctx[cpu], address, unit, 0);
    u32 v = 0;
    if (const u8* p = bus_pointer(m, cpu, address)) std::memcpy(&v, p, unit);
    return v;
}

void write_unit(Machine& m, int cpu, u32 address, u32 unit, u32 value) {
    if (layout::is_io(address)) {
        m.io_write(*m.ctx[cpu], address, unit, value, 0);
        return;
    }
    if (u8* p = bus_pointer(m, cpu, address)) std::memcpy(p, &value, unit);
}

bool is_card_timing(int cpu, u32 timing) { return cpu == 0 ? timing == 5 : timing == 2; }

// Runs the channel: all of its remaining count, or a single unit for a start event that delivers one word at a time (the card's data-ready).
void transfer(Machine& m, int cpu, int n) {
    Machine::DmaChannel& d = m.dma[cpu][n];
    const u32 unit = ((d.control >> 10) & 1) ? 4 : 2;
    const u32 source_control = (d.control >> 7) & 3, destination_control = (d.control >> 5) & 3;
    u32 s = d.current_source & ~(unit - 1), t = d.current_destination & ~(unit - 1);
    const s32 source_step = source_control == 0 || source_control == 3 ? static_cast<s32>(unit) : source_control == 1 ? -static_cast<s32>(unit) : 0;
    const s32 destination_step = destination_control == 1 ? -static_cast<s32>(unit) : destination_control == 2 ? 0 : static_cast<s32>(unit);
    // The card moves one word per data-ready; the geometry FIFO's request moves a burst of up to 112 words (GBATEK, DS 3D Geometry Commands).
    const u32 timing = timing_of(cpu, d.control);
    const u32 units = is_card_timing(cpu, timing) ? 1 : (cpu == 0 && timing == 7) ? std::min<u32>(d.current_count, 112) : d.current_count;
    observe_dma(m, cpu, n, d, units);
    const bool nested = m.in_dma;
    m.in_dma = true;
    for (u32 i = 0; i < units; ++i) {
        write_unit(m, cpu, t, unit, read_unit(m, cpu, s, unit));
        s += source_step;
        t += destination_step;
    }
    m.in_dma = nested;
    d.current_source = s;
    d.current_destination = t;
    d.current_count -= units;
    ++m.stats.dma_transfers;
    m.stats.dma_units += units;
    if (d.current_count != 0) {
        // A burst of NOPs may leave the FIFO empty without scheduling any engine work.
        if (timing == 7 && !m.gx->size && m.gx->engine_time <= m.now) m.schedule(m.now + 1, EventKind::Geometry, 0);
        return;
    }
    if ((d.control >> 14) & 1) m.raise(cpu, irq::Dma0 << n);
    const bool repeat = ((d.control >> 9) & 1) && timing_of(cpu, d.control) != 0;
    if (repeat) {
        d.current_count = d.count ? d.count : count_max(cpu, n);
        if (source_control == 3) d.current_source = d.source;
        if (destination_control == 3) d.current_destination = d.destination;
        d.waiting = true;
    } else {
        d.control &= ~0x8000u;
        d.waiting = false;
    }
    m.note_change();
}

void enable(Machine& m, int cpu, int n) {
    Machine::DmaChannel& d = m.dma[cpu][n];
    d.current_source = d.source;
    d.current_destination = d.destination;
    d.current_count = d.count ? d.count : count_max(cpu, n);
    const u32 timing = timing_of(cpu, d.control);
    const bool supported = timing <= 2 || is_card_timing(cpu, timing) || (cpu == 0 && (timing == 3 || timing == 7));
    if (!supported) {
        StopDetail detail;
        detail.address = kBase + 12 * n + 8;
        detail.width = 4;
        detail.value = (d.control << 16) | d.count;
        detail.text = cpu == 0 ? "DMA start timing 4 or 6 (main memory display or GBA slot) is not implemented yet"
                               : "ARM7 DMA start timing 3 (GBA slot or wireless) is not implemented yet";
        guest_stop(*m.ctx[cpu], StopReason::UnimplementedRegisterBit, detail);
    }
    if (timing == 0) transfer(m, cpu, n);
    else {
        d.waiting = true;
        if (timing == 7 && (geometry_status(m) & (1u << 25))) m.schedule(m.now, EventKind::Geometry, 0);
    }
}

u32 sad_read(Machine& m, int cpu, u32 a) { return m.dma[cpu][(a - kBase) / 12].source; }
void sad_write(Machine& m, int cpu, u32 a, u32 v) { m.dma[cpu][(a - kBase) / 12].source = v & (cpu == 1 && (a - kBase) / 12 == 0 ? 0x07FFFFFF : 0x0FFFFFFF); }
u32 dad_read(Machine& m, int cpu, u32 a) { return m.dma[cpu][(a - kBase - 4) / 12].destination; }
void dad_write(Machine& m, int cpu, u32 a, u32 v) {
    const int n = static_cast<int>((a - kBase - 4) / 12);
    m.dma[cpu][n].destination = v & (cpu == 1 && n < 3 ? 0x07FFFFFF : 0x0FFFFFFF);
}
void cnt_l_write(Machine& m, int cpu, u32 a, u32 v) {
    const int n = static_cast<int>((a - kBase - 8) / 12);
    Machine::DmaChannel& d = m.dma[cpu][n];
    d.count = (d.count & 0x1F0000) | (v & 0xFFFF);
    d.count &= count_mask(cpu, n);
}
// The DS exposes the programmed count, separate from the working counter.
u32 cnt_l_read(Machine& m, int cpu, u32 a) { return m.dma[cpu][(a - kBase - 8) / 12].count & 0xFFFF; }
u32 cnt_h_read(Machine& m, int cpu, u32 a) {
    const auto& d = m.dma[cpu][(a - kBase - 10) / 12];
    return d.control | (d.count >> 16);
}
void cnt_h_write(Machine& m, int cpu, u32 a, u32 v) {
    const int n = static_cast<int>((a - kBase - 10) / 12);
    Machine::DmaChannel& d = m.dma[cpu][n];
    if (cpu == 0) d.count = ((d.count & 0xFFFF) | ((v & 0x1F) << 16)) & count_mask(0, n);  // the ARM9's count is 21 bits: its top five are the control's low bits
    const bool was_enabled = (d.control >> 15) & 1;
    d.control = cpu == 0 ? (v & 0xFFE0) : (v & 0xF7E0);
    if (!((d.control >> 15) & 1)) {
        d.waiting = false;
        return;
    }
    if (!was_enabled) enable(m, cpu, n);
}

}  // namespace

void dma_display_start(Machine& m, u32 line) {
    // As on melonDS, display sync runs for 192 lines starting at VCOUNT 2.
    if (line >= 2 && line < kVisibleLines + 2) dma_trigger(m, 3);
    if (line == kVisibleLines + 2)
        for (auto& d : m.dma[0])
            if (d.waiting && timing_of(0, d.control) == 3) {
                d.waiting = false;
                d.control &= ~0x8000u;
            }
}

void dma_trigger(Machine& m, int mode) {
    // VBlank is shared. ARM7 timing 2 is the card, never HBlank.
    for (int cpu = 0; cpu < (mode == 1 ? 2 : 1); ++cpu)
        for (int n = 0; n < 4; ++n) {
            Machine::DmaChannel& d = m.dma[cpu][n];
            if (d.waiting && static_cast<int>(timing_of(cpu, d.control)) == mode) transfer(m, cpu, n);
        }
}

void dma_trigger_card(Machine& m) {
    const int cpu = (m.exmemcnt >> 11) & 1;
    for (int n = 0; n < 4; ++n) {
        Machine::DmaChannel& d = m.dma[cpu][n];
        if (d.waiting && is_card_timing(cpu, timing_of(cpu, d.control))) {
            transfer(m, cpu, n);
            if (!m.card->word_ready) break;
        }
    }
}

void register_dma(std::vector<IoReg>& regs) {
    // DMA0-3 FILL (ARM9): 32-bit data words that a DMA can read as its source to fill memory.
    for (int n = 0; n < 4; ++n) {
        IoReg x;
        x.address = 0x040000E0 + 4 * n;
        x.width = 4;
        x.cpus = 1;
        x.name = "DMAxFILL";
        x.subword = true;
        x.device = "dma";
        x.read = [](Machine& m, int, u32 a) -> u32 { return m.dma_fill[(a - 0x040000E0) / 4]; };
        x.write = [](Machine& m, int, u32 a, u32 v) { m.dma_fill[(a - 0x040000E0) / 4] = v; };
        regs.push_back(x);
    }
    for (int n = 0; n < 4; ++n) {
        const u32 b = kBase + 12 * n;
        auto add = [&](u32 address, u8 width, const char* name, IoReadFn r, IoWriteFn w) {
            IoReg x;
            x.address = address;
            x.width = width;
            x.cpus = 3;
            x.name = name;
            x.device = "dma";
            x.read = r;
            x.write = w;
            regs.push_back(x);
        };
        add(b, 4, "DMAxSAD", sad_read, sad_write);
        add(b + 4, 4, "DMAxDAD", dad_read, dad_write);
        add(b + 8, 2, "DMAxCNT_L", cnt_l_read, cnt_l_write);
        add(b + 10, 2, "DMAxCNT_H", cnt_h_read, cnt_h_write);
    }
}

}  // namespace ndogs
