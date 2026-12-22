// The display registers (DESIGN.txt sections 3 and 4, GBATEK "DS 2D Video I/O Map", "DS Power Control"): engine A at 0x04000000 and engine B at 0x04001000.
// The 2D engines render in step 4; here the registers hold what the game writes, readable where the hardware lets a register be read, for the renderer
// and the video-state snapshot. A register whose write does more than store (display capture) stops until it is implemented.

#include "cpu/stop.h"
#include "system/devices.h"
#include "system/observe.h"
#include "system/video_system.h"

namespace ndogs {

namespace {

struct Reg {
    u32 offset;
    u8 width;
    u32 mask;        // the bits a write keeps
    bool readable;
    const char* name;
    bool engine_a_only;
};

// GBATEK, DS 2D Engine I/O Map: (W) registers read as open bus and are not readable here.
constexpr Reg kRegs[] = {
    {0x000, 4, 0xFFFFFFFF, true, "DISPCNT", false},
    {0x008, 2, 0xFFFF, true, "BG0CNT", false},   {0x00A, 2, 0xFFFF, true, "BG1CNT", false},   {0x00C, 2, 0xFFFF, true, "BG2CNT", false},   {0x00E, 2, 0xFFFF, true, "BG3CNT", false},
    {0x010, 2, 0x01FF, false, "BG0HOFS", false}, {0x012, 2, 0x01FF, false, "BG0VOFS", false}, {0x014, 2, 0x01FF, false, "BG1HOFS", false}, {0x016, 2, 0x01FF, false, "BG1VOFS", false},
    {0x018, 2, 0x01FF, false, "BG2HOFS", false}, {0x01A, 2, 0x01FF, false, "BG2VOFS", false}, {0x01C, 2, 0x01FF, false, "BG3HOFS", false}, {0x01E, 2, 0x01FF, false, "BG3VOFS", false},
    {0x020, 2, 0xFFFF, false, "BG2PA", false},   {0x022, 2, 0xFFFF, false, "BG2PB", false},   {0x024, 2, 0xFFFF, false, "BG2PC", false},   {0x026, 2, 0xFFFF, false, "BG2PD", false},
    {0x028, 4, 0x0FFFFFFF, false, "BG2X", false}, {0x02C, 4, 0x0FFFFFFF, false, "BG2Y", false},
    {0x030, 2, 0xFFFF, false, "BG3PA", false},   {0x032, 2, 0xFFFF, false, "BG3PB", false},   {0x034, 2, 0xFFFF, false, "BG3PC", false},   {0x036, 2, 0xFFFF, false, "BG3PD", false},
    {0x038, 4, 0x0FFFFFFF, false, "BG3X", false}, {0x03C, 4, 0x0FFFFFFF, false, "BG3Y", false},
    {0x040, 2, 0xFFFF, false, "WIN0H", false},   {0x042, 2, 0xFFFF, false, "WIN1H", false},   {0x044, 2, 0xFFFF, false, "WIN0V", false},   {0x046, 2, 0xFFFF, false, "WIN1V", false},
    {0x048, 2, 0x3F3F, true, "WININ", false},    {0x04A, 2, 0x3F3F, true, "WINOUT", false},   {0x04C, 2, 0xFFFF, false, "MOSAIC", false},
    {0x050, 2, 0x3FFF, true, "BLDCNT", false},   {0x052, 2, 0x1F1F, true, "BLDALPHA", false}, {0x054, 1, 0x1F, false, "BLDY", false},
    {0x060, 2, 0x7FFF, true, "DISP3DCNT", true}, {0x068, 4, 0xFFFFFFFF, false, "DISP_MMEM_FIFO", true},
    {0x06C, 2, 0xC01F, true, "MASTER_BRIGHT", false},
};

void store(Machine& m, u32 offset, u8 width, u32 v) { std::memcpy(&m.display_io[offset], &v, width); }
u32 load(const Machine& m, u32 offset, u8 width) {
    u32 v = 0;
    std::memcpy(&v, &m.display_io[offset], width);
    return v;
}

}  // namespace

void register_video(std::vector<IoReg>& regs) {
    for (const Reg& r : kRegs) {
        for (int engine = 0; engine < 2; ++engine) {
            if (engine == 1 && r.engine_a_only) continue;
            IoReg x;
            x.address = 0x04000000 + (engine ? 0x1000 : 0) + r.offset;
            x.width = r.width;
            x.cpus = 1;
            x.name = r.name;
            x.device = "display";
            // The readable display registers are plain bits: a byte of one reads as that byte of the halfword (the game reads WININ of engine B a byte at a time from 0x02007848; melonDS's
            // GPU2D Read8 serves DISPCNT, BGxCNT and WININ/WINOUT bytes the same way). DISP3DCNT has write-1-to-clear flags, so it stays whole-register.
            x.subword = r.readable && r.offset != 0x060;
            if (r.readable) x.read = [](Machine& m, int, u32 a) -> u32 {
                const u32 off = a - 0x04000000;
                if (off == 0x060) geometry_catch_up(m);   // bit 13 (RAM overflow) is set by commands, which run lazily
                for (const Reg& q : kRegs)
                    if (q.offset == (off & 0xFFF) && (off < 0x1000 || !q.engine_a_only)) return load(m, off, q.width);
                return 0;
            };
            x.write = [](Machine& m, int cpu, u32 a, u32 v) {
                const u32 off = a - 0x04000000;
                for (const Reg& q : kRegs)
                    if (q.offset == (off & 0xFFF) && (off < 0x1000 || !q.engine_a_only)) {
                        u32 val = v & q.mask;
                        // Engine B has no 3D BG0, VRAM display, large bitmap boundary or base offsets.
                        if (off == 0x1000) val &= 0xC0B1FFF7;
                        if (off == 0x060) {
                            geometry_catch_up(m);   // an overflow before this write is acknowledged by it, not raised after it
                            // DISP3DCNT: bits 12 and 13 are status flags the game clears by writing 1 (GBATEK, DS 3D Display Control; melonDS GPU3D.cpp Write16)
                            val = (val & 0x4FFF) | (load(m, 0x060, 2) & 0x3000);
                            val &= ~(v & 0x3000);
                        }
                        store(m, off, q.width, val);
                        observe_display_write(m, cpu, off, q.width, val);
                    }
            };
            regs.push_back(x);
        }
    }
    // The addresses between the registers (GBATEK, DS 2D Video I/O Map: no register is listed there): writes are dropped, as the hardware drops them. The game
    // clears the whole block with 32-bit stores (the ARM9's graphics initialisation, 0x01ffdb38), which spans them. Reads are not provided: a read stops.
    struct Gap {
        u32 begin, end;
        bool engine_b;
    };
    static constexpr Gap kGaps[] = {
        {0x04E, 0x050, true}, {0x055, 0x060, true}, {0x062, 0x064, false}, {0x06E, 0x070, true}, {0x1004, 0x1008, false}};
    for (const Gap& g : kGaps) {
        for (int engine = 0; engine < (g.engine_b ? 2 : 1); ++engine) {
            const u32 base = g.begin >= 0x1000 ? 0 : (engine ? 0x1000 : 0);
            for (u32 a = g.begin; a < g.end; ++a) {
                IoReg x;
                x.address = 0x04000000 + base + a;
                x.width = 1;
                x.cpus = 1;
                x.name = "unused";
                x.device = "display";
                x.write = [](Machine&, int, u32, u32) {};
                x.ignored = true;
                regs.push_back(x);
            }
        }
    }
    // Engine B has no 3D control, capture or main-memory FIFO: 0x04001060-0x0400106B.
    for (u32 a = 0x04001060; a < 0x0400106C; ++a) {
        IoReg x;
        x.address = a;
        x.width = 1;
        x.cpus = 1;
        x.name = "unused";
        x.device = "display";
        x.write = [](Machine&, int, u32, u32) {};
        x.ignored = true;
        regs.push_back(x);
    }
    // DISPCAPCNT (engine A): display capture (GBATEK, DS Video Capture and Main Memory Display Mode). Bit 31 starts a capture at the next scanline 0 and reads as set (busy) until the
    // capture ends at scanline 192; system/video_system.cpp runs the capture and clears the bit. Without a renderer the start stops the run.
    IoReg cap;
    cap.address = 0x04000064;
    cap.width = 4;
    cap.cpus = 1;
    cap.name = "DISPCAPCNT";
    cap.device = "display";
    cap.read = [](Machine& m, int, u32) -> u32 { return load(m, 0x064, 4); };
    cap.write = [](Machine& m, int, u32, u32 v) {
        if ((v & 0x80000000u) && !(m.video->reference || m.video->gpu)) {
            if (m.options.survey) {  // a diagnostic run records it and goes on
                FrontierEntry f;
                f.cpu = 0;
                f.address = 0x04000064;
                f.width = 4;
                f.write = true;
                f.value = v;
                f.what = "DISPCAPCNT (display capture started)";
                f.device = "display";
                m.note_frontier(f);
                store(m, 0x064, 4, v & 0x6F3F1F1F);   // no capture unit runs in a diagnostic run: the busy bit is never set
                return;
            }
            StopDetail d;
            d.address = 0x04000064;
            d.width = 4;
            d.value = v;
            d.text = "display capture is started and no renderer is running: the capture unit needs one (run with --render or --reference)";
            guest_stop(*m.ctx[0], StopReason::UnimplementedRegisterBit, d);
        }
        store(m, 0x064, 4, v & 0xEF3F1F1F);
        observe_display_write(m, 0, 0x064, 4, v & 0xEF3F1F1F);
    };
    regs.push_back(cap);
    // POWCNT1 (ARM9): bit 0 LCDs, 1 engine A, 2 3D rendering, 3 3D geometry, 9 engine B, 15 which engine drives which screen (GBATEK, DS Power Control).
    IoReg pw;
    pw.address = 0x04000304;
    pw.width = 2;
    pw.cpus = 1;
    pw.name = "POWCNT1";
    pw.device = "display";
    pw.read = [](Machine& m, int, u32) -> u32 { return m.powcnt1; };
    pw.write = [](Machine& m, int cpu, u32, u32 v) {
        m.powcnt1 = static_cast<u16>(v & 0x820F);
        video_log_write(m, cpu, video::kLogPowcnt1, 2, m.powcnt1);
    };
    regs.push_back(pw);
}

}  // namespace ndogs
