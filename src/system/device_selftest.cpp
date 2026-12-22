// Known-answer self tests of the devices (DESIGN.txt section 8). Every expected value comes from GBATEK's description of the hardware (the page named at
// each group) or from a computation done here by hand, never from the code under test.

#include <csetjmp>
#include <cstdio>
#include <filesystem>
#include <format>

#include "common/selftest.h"
#include "cpu/arena.h"
#include "system/devices.h"
#include "system/firmware.h"
#include "system/compare_command.h"
#include "graphics/png.h"
#include "system/audio_wav.h"
#include "system/input_script.h"
#include "system/mic.h"
#include "system/machine.h"
#include "system/observe.h"
#include "cpu/stop.h"
#include "common/file.h"

// The generated code's binding of cpu_copy32 (system/threads.cpp).
ndogs::u32 bind_a9_0206cc0c(ndogs::Context& c, ndogs::GuestFn translated);

namespace ndogs {

namespace {

u32 never_translated(Context&) { return 0xDEAD; }

struct Rig {
    Machine m;
    Rig() : m(MachineOptions{}) { m.current_cpu = -1; }
    explicit Rig(const MachineOptions& o) : m(o) { m.current_cpu = -1; }  // no CPU fiber is running: a device that would wait for the scheduler must not
    void w(int cpu, u32 a, u32 width, u32 v) { m.io_write(*m.ctx[cpu], a, width, v, 0); }
    u32 r(int cpu, u32 a, u32 width) { return m.io_read(*m.ctx[cpu], a, width, 0); }
    u8* mem(Cpu cpu, u32 a) { return arena_ptr(cpu, a); }
    u32 rd(Cpu cpu, u32 a) {
        u32 v;
        std::memcpy(&v, mem(cpu, a), 4);
        return v;
    }
    void wr(Cpu cpu, u32 a, u32 v) { std::memcpy(mem(cpu, a), &v, 4); }
    // Virtual time passes, with its events, up to the first scanline at or after `cycle` (no CPU runs).
    void until(u64 cycle) {
        m.options.max_cycles = cycle;
        m.stop_requested = false;
        m.run();
    }
    // Whether an access stops the run.
    template <class F>
    bool stops(F access) {
        std::jmp_buf escape;
        stop_set_escape(&escape);
        bool stopped = true;
        if (setjmp(escape) == 0) {
            access();
            stopped = false;
        }
        stop_set_escape(nullptr);
        return stopped;
    }
};

}  // namespace

void device_selftests(const CheckFn& check) {
    // ---- the divider and the square-root unit (GBATEK, DS Maths)
    {
        Rig t;
        auto divide = [&](u32 mode, s64 n, s64 d, s64& q, s64& rem) {
            t.w(0, 0x04000280, 2, mode);
            t.w(0, 0x04000290, 4, static_cast<u32>(n));
            t.w(0, 0x04000294, 4, static_cast<u32>(static_cast<u64>(n) >> 32));
            t.w(0, 0x04000298, 4, static_cast<u32>(d));
            t.w(0, 0x0400029C, 4, static_cast<u32>(static_cast<u64>(d) >> 32));
            q = static_cast<s64>(static_cast<u64>(t.r(0, 0x040002A0, 4)) | (static_cast<u64>(t.r(0, 0x040002A4, 4)) << 32));
            rem = static_cast<s64>(static_cast<u64>(t.r(0, 0x040002A8, 4)) | (static_cast<u64>(t.r(0, 0x040002AC, 4)) << 32));
        };
        s64 q, rem;
        divide(0, 100, 7, q, rem);
        check("DIV mode 0: 100 / 7 = 14 remainder 2, never busy", q == 14 && rem == 2 && !(t.r(0, 0x04000280, 2) & 0x8000));
        divide(0, -100, 7, q, rem);
        check("DIV mode 0: -100 / 7 = -14 remainder -2 (the quotient truncates toward zero), both sign-extended to 64 bits", q == -14 && rem == -2);
        divide(0, 5, 0, q, rem);
        check("DIV mode 0 by zero: the remainder is the numerator, the quotient -1 with the upper 32 bits inverted (0x00000000FFFFFFFF), DIVCNT bit 14 set", rem == 5 && static_cast<u64>(q) == 0x00000000FFFFFFFFull && (t.r(0, 0x04000280, 2) & 0x4000));
        divide(0, -5, 0, q, rem);
        check("DIV mode 0 by zero with a negative numerator: the quotient is +1 with the upper 32 bits inverted (0xFFFFFFFF00000001)", rem == -5 && static_cast<u64>(q) == 0xFFFFFFFF00000001ull);
        divide(0, static_cast<s32>(0x80000000), -1, q, rem);
        check("DIV mode 0: -2^31 / -1 gives 0x0000000080000000 (-MAX, upper half inverted), remainder 0", static_cast<u64>(q) == 0x0000000080000000ull && rem == 0);
        divide(1, 0x100000000ll, 3, q, rem);
        check("DIV mode 1 (64 / 32): 2^32 / 3 = 0x55555555 remainder 1", q == 0x55555555 && rem == 1);
        divide(2, -0x100000000ll * 5, 0x100000000ll, q, rem);
        check("DIV mode 2 (64 / 64): -5 * 2^32 / 2^32 = -5 remainder 0, the zero flag clear", q == -5 && rem == 0 && !(t.r(0, 0x04000280, 2) & 0x4000));
        divide(2, 7, 0, q, rem);
        check("DIV mode 2 by zero: the quotient is -1 (all 64 bits), the remainder the numerator", q == -1 && rem == 7);
        divide(2, INT64_MIN, -1, q, rem);
        check("DIV mode 2: -2^63 / -1 stays -2^63 (the overflow), remainder 0", q == INT64_MIN && rem == 0);
        auto root = [&](u32 mode, u64 param) {
            t.w(0, 0x040002B0, 2, mode);
            t.w(0, 0x040002B8, 4, static_cast<u32>(param));
            t.w(0, 0x040002BC, 4, static_cast<u32>(param >> 32));
            return t.r(0, 0x040002B4, 4);
        };
        check("SQRT: 32-bit mode 0x10000 -> 0x100, 99 -> 9, 2 -> 1 (the integer part)", root(0, 0x10000) == 0x100 && root(0, 99) == 9 && root(0, 2) == 1);
        check("SQRT: 64-bit mode 2^32 -> 2^16, 2^64-1 -> 2^32-1, and the 32-bit mode ignores the upper word", root(1, 1ull << 32) == 0x10000 && root(1, ~0ull) == 0xFFFFFFFFu && root(0, 0x100000000ull + 16) == 4);
    }
    // ---- timers (GBATEK, DS Timers): the counter is the reload plus the elapsed cycles over the prescaler
    {
        Rig t;
        t.w(0, 0x04000100, 2, 0xFFF0);
        t.w(0, 0x04000102, 2, 0x00C0);  // enable, IRQ, prescaler 1
        t.m.now = 10;
        check("TM0 counts one per master cycle at prescaler 1: reload FFF0h, after 10 cycles FFFAh", t.r(0, 0x04000100, 2) == 0xFFFA);
        t.w(0, 0x04000104, 2, 0x0000);
        t.w(0, 0x04000106, 2, 0x0081);  // enable, prescaler 64
        t.m.now = 10 + 128;
        check("TM1 at prescaler 64 counts 128 cycles as 2", t.r(0, 0x04000104, 2) == 2);
        timer_event(t.m, 0, t.m.timer[0][0].seq, 16);
        check("an overflow reloads the counter and raises the timer's interrupt", t.m.ifl[0] & irq::Timer0);
        t.w(0, 0x04000108, 2, 0xFFFF);
        t.w(0, 0x0400010A, 2, 0x00C4);  // timer 2: cascade, IRQ... (counts timer 1's overflows)
        timer_event(t.m, 1, t.m.timer[0][1].seq, 20000);
        check("a cascaded timer counts the previous timer's overflows (here the first count: FFFFh + 1 overflows it)", (t.m.ifl[0] & (irq::Timer0 << 2)) != 0);
    }
    // ---- DMA (GBATEK, DS DMA Transfers)
    {
        Rig t;
        for (u32 i = 0; i < 4; ++i) t.wr(Cpu::arm9, 0x02000000 + 4 * i, 0x11111111u * (i + 1));
        t.w(0, 0x040000D4, 4, 0x02000000);
        t.w(0, 0x040000D8, 4, 0x02000100);
        t.w(0, 0x040000DC, 4, 0x84000004);  // 4 words, 32-bit, enable, immediate
        bool same = true;
        for (u32 i = 0; i < 4; ++i) same = same && t.rd(Cpu::arm9, 0x02000100 + 4 * i) == 0x11111111u * (i + 1);
        check("DMA3 immediate: four words copied, the enable bit cleared afterwards", same && !(t.r(0, 0x040000DC, 4) & 0x80000000u));
        t.wr(Cpu::arm9, 0x02000200, 0xCAFEBABE);
        t.w(0, 0x040000D4, 4, 0x02000200);
        t.w(0, 0x040000D8, 4, 0x02000300);
        t.w(0, 0x040000DC, 4, 0x85000008);  // control 8500h: enable, 32-bit units, source fixed (bits 7-8 = 2); 8 words
        bool fill = true;
        for (u32 i = 0; i < 8; ++i) fill = fill && t.rd(Cpu::arm9, 0x02000300 + 4 * i) == 0xCAFEBABE;
        check("DMA with a fixed source fills: eight words of CAFEBABEh", fill);
        t.wr(Cpu::arm9, 0x02000400, 0x01020304);
        t.w(0, 0x040000B0, 4, 0x02000400);
        t.w(0, 0x040000B4, 4, 0x02000500);
        t.w(0, 0x040000B8, 4, 0x88000001);  // ARM9 VBlank start (bits 27-29 = 1), one halfword
        const bool waiting = t.rd(Cpu::arm9, 0x02000500) == 0;
        dma_trigger(t.m, 1);
        check("DMA0 in VBlank mode waits for the VBlank, then moves its (16-bit) unit", waiting && (t.rd(Cpu::arm9, 0x02000500) & 0xFFFF) == 0x0304);
    }
    // ---- SPI: the firmware, the power management device and the touch screen controller (GBATEK, DS SPI Bus, Firmware, Power Management Device, TSC)
    {
        Rig t;
        const Firmware fw = synthesise_firmware(OwnerProfile{});
        t.m.firmware = &fw.image;
        auto spi = [&](u32 control, u32 data) {
            t.w(1, 0x040001C0, 2, control);
            t.w(1, 0x040001C2, 2, data);
            spi_event(t.m, t.m.now);
            return t.r(1, 0x040001C2, 2);
        };
        spi(0x8900, 0x03);  // firmware, hold: READ
        spi(0x8900, 0x00);
        spi(0x8900, 0x00);
        spi(0x8900, 0x36);  // address 000036h: the MAC address of the calibration block
        bool same = true;
        for (int i = 0; i < 6; ++i) same = same && spi(i == 5 ? 0x8100 : 0x8900, 0) == fw.image[0x36 + i];
        check("SPI firmware READ 03h streams the synthesised flash: the six MAC address bytes at 036h", same);
        spi(0x8100, 0x06);  // WREN, released
        spi(0x8900, 0x05);
        check("SPI firmware WREN then RDSR: the write enable latch (bit 1) is set, the chip not busy", spi(0x8100, 0) == 0x02);
        spi(0x8800, 0x80);  // power management (device 0): read register 0
        const u32 power = spi(0x8000, 0);
        check("SPI power management register 0 reads back (backlights and the amplifier on at the hand-off)", power == 0x0D);
        spi(0x8A00, 0x91);  // touch: control byte start | channel 1 (Y) | 12-bit
        const u32 hi = spi(0x8A00, 0x00), lo = spi(0x8200, 0x00);
        check("SPI touch screen: with no pen the Y channel reads FFFh (GBATEK), in the reply's 12-bit packing", (((hi << 8) | lo) >> 3) == 0xFFF);
        spi(0x8A00, 0xD1);  // channel 5 (X)
        const u32 xhi = spi(0x8A00, 0x00), xlo = spi(0x8200, 0x00);
        check("SPI touch screen: with no pen the X channel reads 000h", (((xhi << 8) | xlo) >> 3) == 0);
        t.m.a7->touch_down = true;
        t.m.a7->touch_x = 0x800;
        t.m.a7->touch_y = 0x234;
        spi(0x8A00, 0xD1);
        const u32 phi = spi(0x8A00, 0x00), plo = spi(0x8200, 0x00);
        check("SPI touch screen: a pen at X = 800h reads 800h", (((phi << 8) | plo) >> 3) == 0x800);
    }
    // ---- the microphone's path to the touch controller's AUX channel (GBATEK, DS Touch Screen Controller, channel 6; DS Power Management Device, registers 2 and 3): the samples of a synthetic clip
    // reach the conversions at their virtual times, scaled by the amplifier's gain and clipped to 0..FFFh; an amplifier that is off reads silence (800h)
    {
        Rig t;
        Mic& mic = *t.m.mic;
        auto aux = [&](u64 cycle) {
            t.m.now = cycle;
            return static_cast<u32>(touch_convert_channel(t.m, 6));
        };
        auto at_ms = [](u64 start, double ms) { return start + static_cast<u64>(ms * (static_cast<double>(Mic::kCyclesPerSecond) / 1000.0) + 0.5); };
        // A ramp of 16 samples at 1,000 a second: sample k is k/16 of full scale, which at the highest gain (160) is 128 counts a sample.
        auto ramp = std::make_shared<MicClip>();
        ramp->rate = 1000;
        for (int k = 0; k < 16; ++k) ramp->samples.push_back(static_cast<float>(k) / 16.0f);
        const u64 start = 2000000;
        t.m.a7->power_regs[2] = 1;   // the amplifier on
        t.m.a7->power_regs[3] = 3;   // gain 160
        check("microphone: silence is mid-scale 800h", aux(1000) == 0x800 && mic.conversions() == 1);
        mic.play_clip(start, ramp, 1.0f);
        check("microphone: a clip scheduled for a virtual time is silent before it", aux(start - 1) == 0x800);
        check("microphone: the clip's samples reach the conversions at their virtual times (sample 0 at the start, then 800h + 128 a millisecond)", aux(start) == 0x800 && aux(at_ms(start, 1)) == 0x880 && aux(at_ms(start, 5)) == 0x800 + 640 && aux(at_ms(start, 15)) == 0x800 + 1920);
        check("microphone: between two samples the input is interpolated to the conversion's own time (1.5 ms: 192 counts)", aux(at_ms(start, 1.5)) == 0x800 + 192);
        check("microphone: after the clip it is silent again", aux(at_ms(start, 16.5)) == 0x800);
        t.m.a7->power_regs[3] = 1;   // gain 40: a quarter of 160
        mic.play_clip(start + 100000000, ramp, 1.0f);
        check("microphone: the amplifier's gain scales it (40 against 160 is a quarter: 32 counts a millisecond)", aux(at_ms(start + 100000000, 8)) == 0x800 + 8 * 32);
        t.m.a7->power_regs[3] = 0;   // gain 20: an eighth
        mic.play_clip(start + 200000000, ramp, 1.0f);
        check("microphone: gain 20 is an eighth: 16 counts a millisecond", aux(at_ms(start + 200000000, 8)) == 0x800 + 8 * 16);
        t.m.a7->power_regs[3] = 3;
        auto loud = std::make_shared<MicClip>(), quiet = std::make_shared<MicClip>();
        loud->rate = quiet->rate = 1000;
        loud->samples = {1.5f, 1.5f, 1.5f, 1.5f};
        quiet->samples = {-1.5f, -1.5f, -1.5f, -1.5f};
        const u64 clipped_before = mic.clipped_conversions();
        mic.play_clip(start + 300000000, loud, 1.0f);
        const u32 high = aux(at_ms(start + 300000000, 1));
        mic.play_clip(start + 310000000, quiet, 1.0f);
        const u32 low = aux(at_ms(start + 310000000, 1));
        check("microphone: the converter clips at FFFh and 000h as the hardware does, and the clipping is counted", high == 0xFFF && low == 0x000 && mic.clipped_conversions() == clipped_before + 2);
        mic.play_clip(start + 320000000, ramp, 0.5f);
        check("microphone: a clip's own gain scales its samples (0.5: 64 counts a millisecond at gain 160)", aux(at_ms(start + 320000000, 8)) == 0x800 + 8 * 64);
        t.m.a7->power_regs[2] = 0;   // the amplifier off
        mic.play_clip(start + 330000000, ramp, 1.0f);
        const u64 off_before = mic.amplifier_off_conversions();
        check("microphone: with the amplifier off the conversion reads silence and it is counted", aux(at_ms(start + 330000000, 8)) == 0x800 && mic.amplifier_off_conversions() == off_before + 1);
        t.m.a7->power_regs[2] = 1;
        // The game samples while the conversions go on: the window watches this to open the device.
        const u64 last = mic.last_conversion_cycle();
        check("microphone: the game is sampling within a quarter of a second of its last conversion and not after", mic.sampling(last + 1000) && !mic.sampling(last + Mic::kCyclesPerSecond));
        // The player's keys: a bound clip plays from the next conversion, a held blow is noise while held and over soon after.
        auto step = std::make_shared<MicClip>();
        step->rate = 1000;
        step->samples = {0.25f, 0.25f, 0.25f, 0.25f, 0.25f, 0.25f};
        mic.set_clip_bank({step});
        mic.request_clip(0);
        const u64 key_at = start + 400000000;
        check("microphone: a clip key plays the clip from the next conversion (0.25 of full scale at gain 160 is 512 counts)", aux(key_at) == 0x800 + 512 && aux(at_ms(key_at, 3)) == 0x800 + 512 && aux(at_ms(key_at, 7)) == 0x800);
        mic.set_blow_held(true);
        u32 lo = 4095, hi = 0;
        const u64 blow_at = start + 500000000;
        for (int i = 0; i < 400; ++i) {
            const u32 v = aux(blow_at + static_cast<u64>(i) * 4189);
            lo = std::min(lo, v), hi = std::max(hi, v);
        }
        // ARM9 0x02097004 needs peaks above 24000 in signed 16-bit samples (1500 AUX counts above centre).
        check(std::format("microphone: the default blow clears the Bubble Blower peak threshold without clipping ({} to {})", lo, hi), lo > 0 && lo < 0x800 - 1500 && hi > 0x800 + 1500 && hi < 0xFFF);
        mic.set_blow_held(false);
        const u64 after = blow_at + 400 * 4189;
        aux(after);
        check("microphone: a released blow is gone after its decay (40 ms)", aux(at_ms(after, 60)) == 0x800 && aux(at_ms(after, 61)) == 0x800);
    }
    // ---- a script's clip and blow events reach the AUX channel at their virtual times
    {
        const std::filesystem::path wav = std::filesystem::temp_directory_path() / "ndogs_selftest_clip.wav";
        std::vector<s16> pcm;
        for (int k = 0; k < 16; ++k) pcm.push_back(static_cast<s16>(k * 2048));   // 1/16 of full scale a sample
        write_wav(wav, pcm, 1, 1000);
        const std::string text = "ndogs-input-script 1\nat 3\nline 100\nclip " + wav.generic_string() + " 0.5\nat 8\nblow 4 0.25\n";
        const input_script::Script sc = input_script::parse(text, "t");
        check("input script: clip and blow are events at their frame and scanline (a clip with its gain, a blow with its length and level)",
              sc.mic_events.size() == 2 && !sc.mic_events[0].blow && sc.mic_events[0].frame == 3 && sc.mic_events[0].line == 100 && sc.mic_events[0].gain == 0.5f && sc.mic_events[1].blow && sc.mic_events[1].frames == 4 && sc.mic_events[1].gain == 0.25f && sc.last_frame == 8);
        Rig t;
        install_input_script(t.m, sc);
        t.m.a7->power_regs[2] = 1, t.m.a7->power_regs[3] = 3;
        t.m.frames = 2;   // the frame being run is 3
        t.m.now = 5 * kCyclesPerFrame + 99 * kCyclesPerLine;
        input_script_line(t.m, 99);
        check("input script: an event at scanline 100 is not applied at scanline 99", t.m.script_mic_next == 0);
        t.m.now += kCyclesPerLine;
        const u64 clip_start = t.m.now;
        input_script_line(t.m, 100);
        t.m.now = clip_start + static_cast<u64>(8.0 * Mic::kCyclesPerSecond / 1000.0 + 0.5);
        const u32 v = static_cast<u32>(touch_convert_channel(t.m, 6));
        check("input script: the clip event starts the clip at the virtual time of its scanline: sample 8 (half of full scale, times the event's 0.5, a quarter of it at gain 160) arrives 8 ms later", v == 0x800 + 512 && t.m.script_mic_next == 1);
        std::filesystem::remove(wav);
    }
    // ---- scripted input (tests/README-input-script.txt): the format's reading, and its application at the start of the frame
    {
        const input_script::Script sc = input_script::parse(
            "ndogs-input-script 1\n# comment\nat 10\npress a 3\nat 20\ntouch down 255 191\nat 22\ntouch up\nat 30\nkey down x\nlid close\nat 40\nlid open\nmark end\n", "t");
        check("input script: a press is an event at its frame and a release N frames later (A is KEYINPUT bit 0, active low)", sc.events.size() == 6 && sc.events[0].frame == 10 && sc.events[0].keys == 0x3FE && sc.events[1].frame == 13 && sc.events[1].keys == 0x3FF);
        check("input script: the stylus keeps its position across the lift and holds in the event that put it down", sc.events[2].pen && sc.events[2].pen_x == 255 && sc.events[2].pen_y == 191 && !sc.events[3].pen && sc.events[3].pen_x == 255);
        check("input script: events at one time merge into one holding the whole state (X down and the lid closed at frame 30)", sc.events[4].frame == 30 && sc.events[4].ext == 0x02 && sc.events[4].lid_closed && sc.events[5].frame == 40 && !sc.events[5].lid_closed);
        check("input script: a mark records the frame the cursor is at", sc.marks.size() == 1 && sc.marks[0].first == 40 && sc.marks[0].second == "end");
        auto rejects = [](const char* text) {
            try {
                input_script::parse(text, "t");
            } catch (const std::runtime_error&) {
                return true;
            }
            return false;
        };
        check("input script: the microphone is refused naming step 5, a missing header, a stylus off the screen and a button that does not exist are errors",
              rejects("ndogs-input-script 1\nmic\n") && rejects("wait 5\n") && rejects("ndogs-input-script 1\ntap 256 0\n") && rejects("ndogs-input-script 1\nkey down z\n"));
        const input_script::Script out_of_order = input_script::parse("ndogs-input-script 1\nat 50\npress b 2\nat 51\nkey down a\n", "t");
        check("input script: edits apply in time order whatever order they are written: B released at 52 while A (down since 51) stays down", out_of_order.events.size() == 3 && out_of_order.events[2].frame == 52 && out_of_order.events[2].keys == 0x3FE);
        Rig t;
        install_input_script(t.m, sc);
        t.m.frames = 9;
        input_script_line(t.m, 0);
        check("input script: at the start of frame 10 (after 9 VBlanks) A reads pressed on KEYINPUT", t.m.keyinput == 0x3FE);
        t.m.frames = 12;
        input_script_line(t.m, 0);
        check("input script: and released at frame 13", t.m.keyinput == 0x3FF);
        t.m.frames = 19;
        input_script_line(t.m, 0);
        check("input script: the stylus at (255, 191) reads 16 ADC counts a pixel with the pen bit low", t.m.a7->touch_down && t.m.a7->touch_x == 255 * 16 && t.m.a7->touch_y == 191 * 16 && !(t.m.extkeyin & 0x40));
        t.m.frames = 21;
        input_script_line(t.m, 0);
        check("input script: lifted at frame 22: the pen bit is high again", !t.m.a7->touch_down && (t.m.extkeyin & 0x40));
        t.m.frames = 29;
        input_script_line(t.m, 0);
        check("input script: X pressed (EXTKEYIN bit 0 low) and the hinge closed (bit 7 high) at frame 30", !(t.m.extkeyin & 1) && (t.m.extkeyin & 0x80));
        t.m.ifl[1] = 0;
        t.m.frames = 39;
        input_script_line(t.m, 0);
        check("input script: opening the lid raises the ARM7's lid interrupt", !(t.m.extkeyin & 0x80) && (t.m.ifl[1] & irq::Lid));
    }
    // ---- image comparison (nintendogs-tool compare): pixels that differ, beyond a tolerance, per screen
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "ndogs_compare_selftest";
        std::filesystem::create_directories(dir);
        std::vector<u32> a(256 * 192, 0xFF000080u), b = a;   // red 128 (R in the low byte)
        for (int i = 0; i < 10; ++i) b[i] = 0xFF000080u + 3;   // ten pixels three levels off in red
        for (int i = 10; i < 15; ++i) b[i] = 0xFF000080u - 1;  // five one level off
        write_png(dir / "a.png", 256, 192, a.data());
        write_png(dir / "b.png", 256, 192, b.data());
        auto differing = [&](int tolerance) {
            CompareOptions o;
            o.images = {display(dir / "a.png"), display(dir / "b.png")};
            o.tolerance = tolerance;
            o.out = display(dir / "out");
            JsonWriter j;
            j.begin_object();
            const int code = command_compare(InstallPaths{}, o, j);
            j.end_object();
            const size_t at = j.text().find("\"differing\": ");
            return std::pair<int, int>{code, at == std::string::npos ? -1 : std::atoi(j.text().c_str() + at + 13)};
        };
        const auto d0 = differing(0), d1 = differing(1), d3 = differing(3);
        check("compare: every pixel off by any amount differs at tolerance 0 (15 of them) and the exit code says so", d0.first == 1 && d0.second == 15);
        check("compare: at tolerance 1 only the ten pixels three levels off differ", d1.first == 1 && d1.second == 10);
        check("compare: at tolerance 3 the images match and the exit code is 0", d3.first == 0 && d3.second == 0);
        std::filesystem::remove_all(dir);
    }
    // ---- the RTC (GBATEK, DS Real-Time Clock): bit-banged through 0x04000138, LSB first
    {
        Rig t;
        t.m.options.rtc_start_seconds = 1234567890ull - 946684800ull;  // 2009-02-13 23:31:30, a Friday
        auto select = [&](bool on) { t.w(1, 0x04000138, 2, on ? 0x74 : 0x70); };
        auto send = [&](u8 byte) {
            for (int i = 0; i < 8; ++i) {
                const u32 bit = (byte >> i) & 1;
                t.w(1, 0x04000138, 2, 0x74 | bit);
                t.w(1, 0x04000138, 2, 0x76 | bit);
            }
        };
        auto receive = [&]() {
            u8 v = 0;
            for (int i = 0; i < 8; ++i) {
                t.w(1, 0x04000138, 2, 0x64);
                t.w(1, 0x04000138, 2, 0x66);
                v = static_cast<u8>(v | ((t.r(1, 0x04000138, 2) & 1) << i));
            }
            return v;
        };
        select(false), select(true);
        send(0x06);  // status register 1 write
        send(0x02);  // 24-hour mode
        select(false), select(true);
        send(0xA6);  // date and time read (command index 2, read)
        u8 b[7];
        for (u8& x : b) x = receive();
        select(false);
        check("RTC date and time read: 09-02-13, Friday (5), 23:31:30 in 24-hour BCD with the PM bit set", b[0] == 0x09 && b[1] == 0x02 && b[2] == 0x13 && b[3] == 0x05 && b[4] == 0x63 && b[5] == 0x31 && b[6] == 0x30);
        select(true);
        send(0x86);  // status register 1 read
        check("RTC status register 1 reads back the 24-hour bit", receive() == 0x02);
        select(false);
    }
    // ---- the card: ROM blocks and the backup flash (GBATEK, DS Cartridge I/O Ports, Protocol, Backup, Firmware Serial Flash Memory)
    {
        Rig t;
        std::vector<u8> rom(0x20000);
        for (size_t i = 0; i < rom.size(); ++i) rom[i] = static_cast<u8>((i * 7 + (i >> 8)) & 0xFF);
        t.m.card->rom = &rom;
        t.m.card->rom_bytes = 0x40000;
        t.m.card->chip_id = 0x1FC2;
        t.m.card->save.assign(256 * 1024, 0xFF);
        t.m.exmemcnt = 0;  // the ARM9 owns the slot
        t.w(0, 0x040001A0, 2, 0x8000);
        auto command = [&](u8 cmd, u32 address, u32 romctrl) {
            t.w(0, 0x040001A8, 1, cmd);
            t.w(0, 0x040001A9, 1, address >> 24);
            t.w(0, 0x040001AA, 1, (address >> 16) & 0xFF);
            t.w(0, 0x040001AB, 1, (address >> 8) & 0xFF);
            t.w(0, 0x040001AC, 1, address & 0xFF);
            for (u32 a = 0x040001AD; a <= 0x040001AF; ++a) t.w(0, a, 1, 0);
            t.w(0, 0x040001A4, 4, romctrl);
        };
        auto word = [&]() {
            card_event(t.m, 0, t.m.now);
            return t.r(0, 0x04100010, 4);
        };
        command(0xB7, 0x9000, 0xA1000000 | 0x00400000u);  // block size 1 (200h bytes), RESB released, start
        check("card B7h read at 9000h: the busy bit is set, the first word is not ready until the card's gap has passed", (t.r(0, 0x040001A4, 4) & 0x80000000u) && !(t.r(0, 0x040001A4, 4) & 0x00800000u));
        const u32 first = word();
        u32 expect;
        std::memcpy(&expect, &rom[0x9000], 4);
        check("card B7h read at 9000h: the first word is the ROM's bytes 9000h-9003h (little endian) and DRQ drops after the read", first == expect && !(t.r(0, 0x040001A4, 4) & 0x00800000u));
        u32 last = 0;
        for (u32 i = 1; i < 128; ++i) {
            card_event(t.m, 1, t.m.now);
            last = t.r(0, 0x04100010, 4);
        }
        std::memcpy(&expect, &rom[0x91FC], 4);
        check("card block of 200h bytes ends after 128 words: the last word is bytes 91FCh-91FFh, busy cleared", last == expect && !(t.r(0, 0x040001A4, 4) & 0x80000000u));
        command(0xB7, 0x9FFC, 0xA1000000 | 0x00400000u);
        word();
        card_event(t.m, 1, t.m.now);
        std::memcpy(&expect, &rom[0x9000], 4);
        check("card read across a 4 KiB boundary wraps to the start of the same 4 KiB block (GBATEK)", t.r(0, 0x04100010, 4) == expect);
        t.w(0, 0x040001A4, 4, 0);
        // finish that block so the next command can start
        for (int i = 2; i < 128; ++i) {
            card_event(t.m, 1, t.m.now);
            t.r(0, 0x04100010, 4);
        }
        command(0xB7, 0x0100, 0xA1000000 | 0x00400000u);
        std::memcpy(&expect, &rom[0x8000 + 0x100], 4);
        check("card read at 0100h is redirected to 8000h + (addr AND 1FFh) (GBATEK)", word() == expect);
        for (int i = 1; i < 128; ++i) {
            card_event(t.m, 1, t.m.now);
            t.r(0, 0x04100010, 4);
        }
        // A ROM file cut after its used part, inside a 4 KiB page: the game's last file lies there (TrainingBook/Sub/training_txt_bg.NSCR).
        rom.resize(0x1FC80);
        command(0xB7, 0x1FC00, 0xA1000000 | 0x00400000u);
        std::memcpy(&expect, &rom[0x1FC00], 4);
        bool cut = word() == expect;
        for (u32 i = 1; i < 128; ++i) {
            card_event(t.m, 1, t.m.now);
            const u32 got = t.r(0, 0x04100010, 4);
            if (i < 0x20) std::memcpy(&expect, &rom[0x1FC00 + 4 * i], 4);
            else expect = 0xFFFFFFFF;
            cut = cut && got == expect;
        }
        check("card reads in the last page of a trimmed ROM file: its bytes to the end of the file, then FFh, as the full dump's padding", cut);
        check("card reads past the cartridge's own size stop the run", t.stops([&] { command(0xB7, 0x40000, 0xA1000000 | 0x00400000u); }));
        command(0x90, 0, 0xA7000000);  // block size 7: 4 bytes
        check("card chip ID command 90h returns the 4-byte ID", word() == 0x1FC2);
        // the backup flash
        auto flash = [&](u32 control, u32 data) {
            t.w(0, 0x040001A0, 2, control);
            t.w(0, 0x040001A2, 2, data);
            card_event(t.m, 2, t.m.now);
            return t.r(0, 0x040001A2, 2);
        };
        t.m.card->save[0x102] = 0x37;  // outside the following partial write
        flash(0xA000, 0x06);  // WREN (hold clear: released after the byte)
        flash(0xA040, 0x0A);  // PW: page write
        flash(0xA040, 0x00);
        flash(0xA040, 0x01);
        flash(0xA040, 0x00);  // address 000100h
        flash(0xA040, 0x5A);
        flash(0xA000, 0xA5);  // the last byte releases the chip select
        flash(0xA040, 0x05);
        const u32 busy = flash(0xA000, 0);
        card_event(t.m, 3, t.m.now);
        flash(0xA040, 0x05);
        const u32 ready = flash(0xA000, 0);
        check("backup flash page write: busy (WIP set) until its 11 ms have passed, then ready, write enable cleared", (busy & 3) == 1 && ready == 0);
        flash(0xA040, 0x03);
        flash(0xA040, 0x00);
        flash(0xA040, 0x01);
        flash(0xA040, 0x00);
        const u32 b0 = flash(0xA040, 0), b1 = flash(0xA000, 0);
        check("backup flash READ: the programmed bytes come back, the rest of the page is preserved", b0 == 0x5A && b1 == 0xA5 && t.m.card->save[0x102] == 0x37);
        flash(0xA000, 0x06);
        flash(0xA040, 0x02);  // PP: page program ANDs
        flash(0xA040, 0x00);
        flash(0xA040, 0x01);
        flash(0xA040, 0x00);
        flash(0xA000, 0x0F);
        card_event(t.m, 3, t.m.now);
        flash(0xA040, 0x03);
        flash(0xA040, 0x00);
        flash(0xA040, 0x01);
        flash(0xA040, 0x00);
        check("backup flash page program only clears bits: 5Ah AND 0Fh = 0Ah", flash(0xA000, 0) == 0x0A);
        flash(0xA000, 0x06);
        flash(0xA040, 0xD8);  // SE: sector erase
        flash(0xA040, 0x00);
        flash(0xA040, 0x01);
        flash(0xA000, 0x00);
        card_event(t.m, 3, t.m.now);
        flash(0xA040, 0x03);
        flash(0xA040, 0x00);
        flash(0xA040, 0x01);
        flash(0xA040, 0x00);
        check("backup flash sector erase sets the 64 KiB sector to FFh", flash(0xA000, 0) == 0xFF);
        check("the save image changed (it is flushed after the run)", t.m.card->save_dirty);
    }
    // ---- the sound hardware (GBATEK, DS Sound): a one-shot channel ends at its length; the mixer runs at 1024 master cycles a step
    {
        Rig t;
        t.m.powcnt2 = 1;
        t.w(1, 0x04000500, 2, 0x8000);  // master enable
        t.w(1, 0x04000404, 4, 0x02000000);
        t.w(1, 0x04000408, 2, 0x10000 - 512);  // 512 timer ticks: 1024 master cycles a sample
        t.w(1, 0x0400040A, 2, 0);
        t.w(1, 0x0400040C, 4, 4);  // four words: sixteen 8-bit samples (under four words a channel never plays)
        t.w(1, 0x04000400, 4, 0x80000000u | (2u << 27) | (0u << 29) | 127u);  // start, one-shot, PCM8
        for (int i = 0; i < 17; ++i) sound_event(t.m, t.m.now);
        const bool playing = t.r(1, 0x04000400, 4) & 0x80000000u;
        sound_event(t.m, t.m.now);
        check("a one-shot PCM8 channel of 16 samples at one sample a mixer step starts after 3 samples (GBATEK), is busy for 17 steps and its busy bit clears at the beginning of the last sample (the 18th)", playing && !(t.r(1, 0x04000400, 4) & 0x80000000u));
        check("SOUNDBIAS keeps its 10 bits and powers up at 200h", t.r(1, 0x04000504, 2) == 0x200);
    }
    // ---- the geometry command FIFO and GXSTAT (GBATEK, DS 3D Geometry Commands, DS 3D Status, DS 3D Matrix Stack)
    {
        Rig t;
        auto cmd = [&](u32 port, u32 value) { t.w(0, port, 4, value); };
        cmd(0x04000440, 1);  // MTX_MODE: position
        cmd(0x04000444, 0);  // MTX_PUSH
        cmd(0x04000444, 0);
        t.m.now = 100;
        u32 status = t.r(0, 0x04000600, 4);
        check("GXSTAT shows the position stack level after two pushes (bits 8-12 = 2) and an empty, idle engine", ((status >> 8) & 0x1F) == 2 && (status & (1u << 26)) && !(status & (1u << 27)));
        cmd(0x04000448, 1);  // MTX_POP 1
        t.m.now = 200;
        status = t.r(0, 0x04000600, 4);
        check("MTX_POP by 1 brings the level back to 1", ((status >> 8) & 0x1F) == 1 && !(status & 0x8000));
        for (int i = 0; i < 31; ++i) {
            cmd(0x04000444, 0);
            t.m.now += 20;
        }
        status = t.r(0, 0x04000600, 4);
        check("pushing past the 31st entry sets the stack error flag (bit 15), and writing 1 to it clears it", (status & 0x8000));
        t.w(0, 0x04000600, 4, 0x8000);
        check("GXSTAT bit 15 is cleared by writing 1", !(t.r(0, 0x04000600, 4) & 0x8000));
    }
    {
        // SWAP_BUFFERS holds the engine until the VBlank: entries pile up in the FIFO
        Rig u;
        u32 status = 0;
        u.w(0, 0x04000540, 4, 1);
        for (int i = 0; i < 10; ++i) u.w(0, 0x04000440, 4, 1);
        u.m.now = 1000;
        status = u.r(0, 0x04000600, 4);
        check("after SWAP_BUFFERS the engine waits for the VBlank: ten MTX_MODE entries queue (six beyond the 4-entry pipe), busy, less than half full", ((status >> 16) & 0x1FF) == 6 && (status & (1u << 25)) && (status & (1u << 27)) && !(status & (1u << 26)));
        u.m.now = static_cast<u64>(kVisibleLines) * kCyclesPerLine;
        geometry_vblank(u.m);   // the VBlank's part in it (machine.cpp, the Line event)
        u.m.now += 1000;
        status = u.r(0, 0x04000600, 4);
        check("after the VBlank the queue drains: FIFO empty", (status & (1u << 26)) != 0 && ((status >> 16) & 0x1FF) == 0);
    }
    {
        // GXFIFO packed words: MTX_MODE (10h) and MTX_PUSH (11h) in one word, then MTX_MODE's parameter
        Rig p;
        u32 status = 0;
        p.w(0, 0x04000400, 4, 0x00001110);
        p.w(0, 0x04000400, 4, 1);
        p.m.now = 500;
        status = p.r(0, 0x04000600, 4);
        check("a packed GXFIFO word of MTX_MODE and MTX_PUSH followed by MTX_MODE's parameter: the push lands on the position stack (level 1)", ((status >> 8) & 0x1F) == 1 && !(status & (1u << 13)));
    }
    {
        // DMA in geometry-FIFO mode feeds the same parser in bursts
        Rig d;
        u32 status = 0;
        d.wr(Cpu::arm9, 0x02000000, 0x00001110);
        d.wr(Cpu::arm9, 0x02000004, 1);
        d.w(0, 0x040000B0, 4, 0x02000000);
        d.w(0, 0x040000B4, 4, 0x04000400);
        d.w(0, 0x040000B8, 4, 0xFC400002);  // ARM9 geometry FIFO (bits 27-29 = 7), IRQ enabled, two words, destination fixed
        geometry_event(d.m, 0);
        d.m.now = 500;
        status = d.r(0, 0x04000600, 4);
        check("DMA in geometry-FIFO mode (timing 7) sends its words when the FIFO is less than half full", ((status >> 8) & 0x1F) == 1);
    }
    {
        // The swap and the VBlank (GBATEK, DS 3D Display Control: SWAP_BUFFERS executes at the next VBlank and the engine is halted until then), and what the lazily run commands leave to read
        constexpr u64 kVblank = static_cast<u64>(kVisibleLines) * kCyclesPerLine;
        auto vblank = [](Rig& g, u64 at) {   // the steps of the VBlank's Line event that concern the engine, in its order
            g.m.now = at;
            geometry_catch_up(g.m), geometry_vblank(g.m), geometry_event(g.m, at);
        };
        auto shown = [](const Rig& g) { return g.m.gx->polygons ? g.m.gx->polygons->size() : size_t{0}; };
        auto begin = [](Rig& g, u32 primitive) {
            g.w(0, 0x040004A4, 4, 0x001F00C0);   // POLYGON_ATTR: opaque, both faces
            g.w(0, 0x04000500, 4, primitive);
        };
        auto triangle = [&](Rig& g) {
            begin(g, 0);
            for (u32 xy : {0xF800F800u, 0xF8000800u, 0x08000000u}) g.w(0, 0x04000494, 4, xy);   // VTX_XY
        };
        for (u64 before : {u64{1}, u64{391}, u64{392}}) {
            Rig g;
            triangle(g);
            g.m.now = kVblank - before;
            g.w(0, 0x04000540, 4, 0);
            const bool held = g.r(0, 0x04000600, 4) & (1u << 27);
            vblank(g, kVblank);
            const bool swapped = shown(g) == 1;
            g.m.now = kVblank + 1;
            check(std::format("a SWAP_BUFFERS written {} cycles before the VBlank swaps at it and frees the engine there, not a frame later", before), held && swapped && !(g.r(0, 0x04000600, 4) & (1u << 27)));
        }
        {
            Rig g;
            triangle(g);
            g.w(0, 0x04000540, 4, 0), g.w(0, 0x04000540, 4, 0);
            vblank(g, kVblank);
            const size_t first = shown(g);
            vblank(g, kVblank + kCyclesPerFrame);
            check("two SWAP_BUFFERS in a row take two VBlanks: the list, then the empty one", first == 1 && shown(g) == 0 && g.m.gx->swaps == 2);
        }
        {
            Rig g;
            begin(g, 2);   // a triangle strip that goes on behind the swap
            for (u32 xy : {0xF800F800u, 0xF8000800u, 0x08000000u}) g.w(0, 0x04000494, 4, xy);
            g.w(0, 0x04000540, 4, 0);
            g.w(0, 0x04000494, 4, 0x08000C00);
            vblank(g, kVblank);
            check("a vertex queued behind SWAP_BUFFERS lands in the next list", shown(g) == 1 && (g.r(0, 0x04000604, 4) & 0xFFF) == 1);
        }
        for (bool blind : {false, true}) {
            Rig g;
            for (int i = 0; i < 2049; ++i) triangle(g), g.m.now += 60;   // one more than the polygon RAM holds; nothing reads the engine's state meanwhile
            if (!blind) check("the 2049th triangle shows in DISP3DCNT bit 13 without a GXSTAT read before it", g.r(0, 0x04000060, 2) & 0x2000);
            g.w(0, 0x04000060, 2, 0x2000);
            g.r(0, 0x04000600, 4);
            check(std::format("writing 1 to DISP3DCNT bit 13 {} clears it, and the commands that ran before the write do not raise it again", blind ? "without reading it first" : "after reading it"), !(g.r(0, 0x04000060, 2) & 0x2000));
        }
        {
            Rig g;
            bool full = true;
            for (u64 line : {u64{0}, u64{191}, u64{200}, u64{214}, u64{262}}) g.m.now = line * kCyclesPerLine, full = full && g.r(0, 0x04000320, 2) == 46;
            check("RDLINES_COUNT reports the previous frame's fewest buffered lines (46: the renderer never falls behind), the same on every scanline", full);
        }
        {
            // The command times that depend on earlier commands (GBATEK, DS 3D I/O Map).
            Rig g;
            auto cycles = [&](u32 port, u32 words) {
                g.m.now += 1000;
                for (u32 i = 0; i < words; ++i) g.w(0, port, 4, 0);
                return g.m.gx->engine_time - g.m.now;
            };
            bool plain = true, both = true, lights = true;
            for (u32 mode : {0u, 1u, 3u}) g.w(0, 0x04000440, 4, mode), plain = plain && cycles(0x04000460, 16) == 35 && cycles(0x04000464, 12) == 31 && cycles(0x04000468, 9) == 28 && cycles(0x04000470, 3) == 22;
            g.m.now += 1000;
            g.w(0, 0x04000440, 4, 2);
            both = cycles(0x04000460, 16) == 65 && cycles(0x04000464, 12) == 61 && cycles(0x04000468, 9) == 58 && cycles(0x04000470, 3) == 52 && cycles(0x0400046C, 3) == 22;
            check("MTX_MULT_4x4, 4x3, 3x3 and MTX_TRANS take 35, 31, 28 and 22 cycles, and 30 more in matrix mode 2; MTX_SCALE does not (it leaves the vector matrix alone)", plain && both);
            for (auto [mask, time] : {std::pair{0x0u, 9u}, {0x4u, 9u}, {0x5u, 10u}, {0xEu, 11u}, {0xFu, 12u}}) {
                g.m.now += 1000;
                g.w(0, 0x040004A4, 4, 0x001F00C0 | mask), g.w(0, 0x04000500, 4, 0);
                g.w(0, 0x040004A4, 4, 0x001F00C0 | (mask ^ 0xF));   // not in effect before the next BEGIN_VTXS
                lights = lights && cycles(0x04000484, 1) == time;
            }
            check("NORMAL takes 9 cycles with no light or one, 10, 11 and 12 with two, three and four, as enabled at BEGIN_VTXS", lights);
        }
        {
            Rig g;
            for (int i = 0; i < 2; ++i)
                for (int k = 0; k < 16; ++k) g.w(0, 0x04000458, 4, 0);   // two MTX_LOAD_4x4, from cycle 0 and 34
            g.w(0, 0x04000440, 4, 2);                                    // MTX_MODE 2 at 68
            for (int k = 0; k < 16; ++k) g.w(0, 0x04000460, 4, 0);       // MTX_MULT_4x4 from 69 to 134
            for (int k = 0; k < 5; ++k) g.w(0, 0x04000480, 4, 0);        // COLOR: the first, at 134, leaves four entries in the pipe and the FIFO empty
            g.m.now = 34;
            geometry_event(g.m, 34);
            check("the event for the emptied FIFO allows for a matrix mode still in the queue", g.m.gx->event_time == 134);
        }
    }
    // ---- the wireless hardware with no radio (GBATEK, DS Wifi I/O Map, Baseband Chip, RF Chip)
    {
        Rig t;
        t.m.powcnt2 = 3;
        auto reg = [&](u32 offset) { return t.r(1, 0x04808000 + offset, 2); };
        auto put = [&](u32 offset, u32 v) { t.w(1, 0x04808000 + offset, 2, v); };
        check("W_ID reads 1440h on the original DS", reg(0x000) == 0x1440);
        put(0x006, 0xFFFF);
        check("W_MODE_WEP keeps bits 0-6", reg(0x006) == 0x007F);
        put(0x168, 0);  // W_BB_POWER: BB accesses need it 0
        put(0x15A, 0x5A);
        put(0x158, 0x5020);  // write BB register 20h
        check("the baseband is busy right after a transfer starts", reg(0x15E) == 1);
        wifi_event(t.m, 0, 0);
        put(0x158, 0x6020);  // read BB register 20h
        wifi_event(t.m, 0, 0);
        check("baseband register 20h reads back what was written, the transfer is done", reg(0x15C) == 0x5A && reg(0x15E) == 0);
        put(0x158, 0x6000);
        wifi_event(t.m, 0, 0);
        check("baseband register 00h is the chip ID 6Dh", reg(0x15C) == 0x6D);
        put(0x17E, 0x1234);
        put(0x17C, (3 << 2) | 1);  // RF register 3 = (1 << 16) | 1234h
        wifi_event(t.m, 1, 0);
        put(0x17E, 0);
        put(0x17C, (3 << 2) | 0x80);
        wifi_event(t.m, 1, 0);
        check("RF register 3 reads back the 18-bit value written (Type 2 chip, 24-bit transfers)", reg(0x17E) == 0x1234 && (reg(0x17C) & 3) == 1);
        t.w(1, 0x04804010, 2, 0xBEEF);
        check("wifi RAM stores halfwords and mirrors every 8 KiB (4804010h = 4806010h)", t.r(1, 0x04806010, 2) == 0xBEEF);
    }
    // ---- the wireless hardware sends and sleeps with nobody in range (GBATEK, DS Wifi Interrupts, Power-Down Registers, Timers, Transmit Control, Hardware Headers, Multiplay Master)
    {
        // An access stops exactly when wifi_models, which the coverage report goes by, says it is not modelled.
        std::string wrong;
        for (u32 a = 0x04808000; a < 0x04809000; a += 2)
            for (bool write : {false, true}) {
                Rig t;
                t.m.powcnt2 = 3;
                const bool stopped = t.stops([&] { write ? t.w(1, a, 2, a == 0x04808158 ? 0x5020 : 0) : static_cast<void>(t.r(1, a, 2)); });
                if (stopped == wifi_models(a, write) && wrong.empty()) wrong = std::format(" ({} of {:08x})", write ? "write" : "read", a);
            }
        check("wireless: an access stops the run exactly when the coverage report does not count it as modelled, for all 2,048 registers" + wrong, wrong.empty());
    }
    {
        struct Radio : Rig {
            Radio() { m.powcnt2 = 3, put(0x036, 0), put(0x004, 1), put(0x012, 0xFFFF); }   // power, clock and W_MODE_RST on, every interrupt enabled
            u32 reg(u32 offset) { return r(1, 0x04808000 + offset, 2); }
            void put(u32 offset, u32 v) { w(1, 0x04808000 + offset, 2, v); }
            u32 ram(u32 a) { return r(1, 0x04804000 + a, 2); }
            void ram(u32 a, u32 v) { w(1, 0x04804000 + a, 2, v); }
            void after_us(u64 us) { until(m.now + us * kMasterClockHz / 1000000); }
            bool take(int irq) {   // whether the interrupt is flagged, and acknowledges it
                const bool set = (reg(0x010) >> irq) & 1;
                put(0x010, 1u << irq);
                return set;
            }
            // A frame of `length` bytes to `station` with its hardware header at `a` in wifi RAM.
            void frame(u32 a, u32 length, u32 station, u32 rate = 0x14) {
                for (u32 i = 0; i < 48; i += 2) ram(a + i, 0);
                ram(a, 0xFFFF), ram(a + 8, rate), ram(a + 10, length);
                for (u32 i = 0; i < 6; i += 2) ram(a + 16 + i, station);
            }
            void awake() { put(0x006, 3), put(0x03C, 2), after_us(2200), put(0x010, 0xFFFF), put(0x030, 0x8000); }
        };
        {
            Radio t;
            t.m.ifl[1] = 0;
            t.put(0x040, 0x8001);
            const bool asleep = (t.reg(0x03C) & 0x300) == 0x200 && t.reg(0x214) == 9;
            t.put(0x040, 0);
            t.put(0x006, 3);
            t.put(0x03C, 2);
            const bool waking = (t.reg(0x03C) & 0x300) == 0x300 && t.take(11) && (t.m.ifl[1] & irq::Wifi);
            t.after_us(1900);
            const bool still = (t.reg(0x03C) & 0x300) == 0x300;
            t.after_us(300);
            check("wireless: W_POWERFORCE 8001h puts the transceiver to sleep at once; a wake request in W_POWERSTATE raises interrupt 11, and about 2 ms later it listens (W_RF_STATUS 1, the receiver pin high)",
                  asleep && waking && still && t.reg(0x03C) == 0 && t.reg(0x214) == 1 && (t.reg(0x19C) & 0x80));
            t.put(0x004, 0);
            check("wireless: clearing W_MODE_RST bit 0 turns the transceiver off", (t.reg(0x03C) & 0x200) && t.reg(0x214) == 9 && !(t.reg(0x19C) & 0x80));
        }
        {
            Radio t;
            t.put(0x010, 0xFFFF), t.m.ifl[1] = 0;
            t.put(0x03C, 0), t.awake();
            t.put(0x0A8, 0), t.put(0x0AE, 0xF);
            check("wireless: a transmit request for slots that are not armed sends nothing (W_TXREQ_SET is a mask: bit 1 is the command slot)", t.reg(0x0B0) == 0xF && t.reg(0x0B6) == 0);
            t.frame(0x200, 100, 0xFFFF);
            t.put(0x0A8, 0x8100);   // LOC3, armed, at 200h
            const bool waits = t.reg(0x0B6) == 8 && !t.take(7);
            t.after_us(250);
            const bool sending = t.take(7) && t.reg(0x214) == 3 && !t.take(1) && t.reg(0x268) >= 0x100 && t.reg(0x268) < 0x100 + 50;
            t.after_us(500);
            check("wireless: a broadcast in slot LOC3 takes its preamble and 4 us a byte at 2 Mbit/s; then its header says sent, W_TXSTAT is 2001h, the slot is free and the receiver listens",
                  waits && sending && t.take(1) && t.ram(0x200) == 1 && t.reg(0x0B8) == 0x2001 && !(t.reg(0x0A8) & 0x8000) && t.reg(0x0B6) == 0 && t.reg(0x214) == 1 && t.reg(0x210) == 1);
            t.frame(0x300, 100, 0x1600);
            check("wireless: a frame to one station stops the run: nobody can acknowledge it", t.stops([&] { t.put(0x0A0, 0x8180); }));
        }
        {
            Radio t;
            t.awake();
            t.put(0x008, 0xE000), t.put(0x0EE, 1), t.put(0x0AE, 2);
            t.frame(0x000, 34, 0x0903);
            t.put(0x090, 0x8000);
            const bool unarmed = !(t.reg(0x090) & 0x8000);
            t.put(0x118, 118);   // 1,180 us
            t.put(0x090, 0x8000);
            t.after_us(340);   // 192 us of preamble and 34 bytes; 112 us of pause; 32 bytes
            const bool asked = t.take(1) && t.take(7) && t.reg(0x0B8) == 0x0800 && t.reg(0x214) == 5;
            t.after_us(300);
            check("wireless: a multiplay command to nobody runs its phases: sent, the pause for replies, the acknowledgement, interrupt 12, header 1 and no failed clients; it can be armed only while W_CMD_COUNT has time",
                  unarmed && asked && t.take(7) && t.take(1) && t.take(12) && t.reg(0x0B8) == 0x0B01 && t.ram(0) == 1 && t.ram(2) == 0 && !(t.reg(0x090) & 0x8000) && t.reg(0x118) < 60 && t.reg(0x118) > 0);
            t.frame(0x000, 34, 0x0903);
            t.put(0x118, 40), t.put(0x090, 0x8000);
            t.after_us(420);
            check("wireless: a command that does not fit into W_CMD_COUNT is not sent: interrupt 12 alone, header 5", t.take(12) && !t.take(7) && !t.take(1) && t.ram(0) == 5);
            t.frame(0x000, 34, 0x0903);
            t.ram(12 + 24 + 2, 2);
            t.put(0x118, 118);
            check("wireless: a command that asks a client for a reply stops the run", t.stops([&] { t.put(0x090, 0x8000); }));
        }
        {
            // A beacon every 10 of the counter's milliseconds (1,024 us), the pre-beacon time 2,048 us before it, the post-beacon time 3 ms after it.
            Radio t;
            t.awake();
            t.frame(0x400, 192, 0xFFFF);
            t.put(0x008, 0x8000), t.put(0x080, 0x8200);
            t.put(0x08C, 10), t.put(0x11C, 10), t.put(0x110, 2048), t.put(0x0EA, 1);
            t.put(0x0E8, 1);
            const u64 start = t.m.now;
            auto at_us = [&](u64 us) { t.until(start + us * kMasterClockHz / 1000000); };
            at_us(8 * 1024 - 100);
            const bool early = !t.take(15) && t.reg(0x11C) == 3;
            at_us(8 * 1024 + 100);
            const bool before = t.take(15) && !t.take(14);
            at_us(10 * 1024 + 100);
            const bool beacon = t.take(14) && t.reg(0x11C) == 10 && t.reg(0x134) == 0xFFFF && t.reg(0x0B6) == 0x10;
            t.put(0x134, 3);
            at_us(12 * 1024 + 500);
            const bool sent = t.take(1) && t.reg(0x0B8) == 0x0301 && (t.reg(0x080) & 0x8000) && !t.take(13);
            at_us(13 * 1024 + 100);
            check("wireless: the beacon counter raises interrupt 15 W_PRE_BEACON before the beacon, 14 at it (reloaded from W_BEACONINT), sends the beacon and keeps it armed, and raises 13 when W_POST_BEACON runs out",
                  early && before && beacon && sent && t.take(13));
            check("wireless: W_US_COUNT counts microseconds", t.reg(0x0F8) - static_cast<u32>(13 * 1024 + 100) < 70);
            t.w(1, 0x04000304, 2, 1);
            const u64 fired = t.m.events_by_kind[static_cast<u32>(EventKind::Wifi)];
            t.after_us(3000);
            check("wireless: without power (POWCNT2 bit 1) nothing runs", t.m.events_by_kind[static_cast<u32>(EventKind::Wifi)] <= fired + 1);
        }
    }
    // ---- VCOUNT is writable, for the consoles of a wireless game to keep in step (GBATEK, DS Video Stuff): between lines 202 and 212, for the next line
    {
        constexpr u64 kLine = kCyclesPerLine;
        {
            Rig t;
            t.until(209 * kLine);
            t.w(1, 0x04000006, 2, 209);
            const bool now = t.r(0, 0x04000006, 2) == 209;
            t.until(210 * kLine);
            const bool again = t.r(0, 0x04000006, 2) == 209;
            t.until(211 * kLine);
            const bool on = t.r(0, 0x04000006, 2) == 210;
            t.m.options.max_cycles = 0, t.m.options.max_frames = 2, t.m.stop_requested = false;
            t.m.run();
            check("VCOUNT: the line written comes next, so line 209 written on line 209 comes twice and the next VBlank one line later", now && again && on && t.m.now == (192 + 263 + 1) * kLine && t.r(0, 0x04000006, 2) == 192);
        }
        Rig u;
        u.until(209 * kLine);
        const bool high = u.stops([&] { u.w(1, 0x04000006, 2, 213); });
        u.until(213 * kLine);
        check("VCOUNT: a write from or to a line outside 202-212 stops the run", high && u.stops([&] { u.w(1, 0x04000006, 2, 209); }));
    }
    // ---- the power management chip's register 0, bit 6: the game turns the console off (GBATEK, DS Power Management Device)
    {
        Rig t;
        auto power = [&](u32 value) {
            t.w(1, 0x040001C0, 2, 0x8800), t.w(1, 0x040001C2, 2, 0), spi_event(t.m, 0);
            t.w(1, 0x040001C0, 2, 0x8000), t.w(1, 0x040001C2, 2, value), spi_event(t.m, 0);
        };
        power(0x0D);
        const bool on = !t.m.powered_off && !t.m.stop_requested;
        power(0x4C);
        check("power management register 0 bit 6 turns the console off: the run ends", on && t.m.powered_off && t.m.stop_requested);
    }
    // ---- the BIOS logo window: cpu_copy32 from 0xFFFF0020 is served from the header's logo, nothing else of the BIOS range is
    {
        Rig t;
        machine_install(&t.m);
        Machine::BindingRow window;
        window.cpu = 0, window.address = 0x0206cc0c, window.kind = "wrap", window.name = "bios_logo_window";
        t.m.bindings.push_back(window);
        t.m.bios_window_base = 0xFFFF0020;
        t.m.bios_window.resize(156);
        for (u32 i = 0; i < 156; ++i) t.m.bios_window[i] = static_cast<u8>(0x40 + i);
        Context& c = *t.m.ctx[0];
        c.r[0] = 0xFFFF0020, c.r[1] = 0x02000100, c.r[2] = 156, c.r[14] = 0x02000444;
        const u32 ret = bind_a9_0206cc0c(c, never_translated);
        bool same = true;
        for (u32 i = 0; i < 156; ++i) same = same && *t.mem(Cpu::arm9, 0x02000100 + i) == static_cast<u8>(0x40 + i);
        check("cpu_copy32 from the ARM9 BIOS logo window copies the header's 156 logo bytes and returns to its caller", same && ret == 0x02000444);
        c.r[0] = 0x02000200, c.r[1] = 0x02000300, c.r[2] = 4;
        check("cpu_copy32 from anywhere else runs the translated routine", bind_a9_0206cc0c(c, never_translated) == 0xDEAD);
        machine_install(nullptr);
    }
    // ---- stops a device handler raises carry the guest instruction of the I/O access, and the report prints the thread in hex
    {
        Rig t;
        machine_install(&t.m);
        std::jmp_buf escape;
        stop_set_escape(&escape);
        bool stopped = false;
        if (setjmp(escape) == 0) t.w(0, 0x04000064, 4, 0x80370010);  // display capture started: a device stop; the access was made with pc 0
        else stopped = true;
        stop_set_escape(nullptr);
        check("a device stop with no pc of its own gets none when the access had none", stopped && stop_info().detail.pc == 0);
        stop_set_escape(&escape);
        stopped = false;
        if (setjmp(escape) == 0) t.m.io_write(*t.m.ctx[0], 0x04000064, 4, 0x80370010, 0x020DB8F4);
        else stopped = true;
        stop_set_escape(nullptr);
        check("a device handler's stop carries the guest pc of the I/O instruction that made the access", stopped && stop_info().reason == StopReason::UnimplementedRegisterBit && stop_info().detail.pc == 0x020DB8F4);
        t.m.ctx[0]->thread = 0x02153F80;
        StopDetail d;
        d.pc = 0x020DB8F4;
        const std::string report = stop_report_json(*t.m.ctx[0], StopReason::UnimplementedRegisterBit, d);
        check("the stop report prints the thread in hex", report.find("\"thread\": \"0x02153f80\"") != std::string::npos);
        machine_install(nullptr);
    }
    // ---- what a run observes: the first frames, the watched variable, the state hashes and the snapshots
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "ndogs_selftest_snapshots";
        std::filesystem::remove_all(dir);
        MachineOptions options;
        options.state_hashes = true;
        options.snapshot_spec = "3,first-display,first-swap";
        options.snapshot_dir = dir;
        options.report_dir = dir;
        Rig t(options);
        Machine& m = t.m;
        Observer& o = *m.obs;
        Observer::Watch watch;
        watch.name = "n", watch.cpu = 0, watch.address = 0x02000100, watch.width = 2, watch.indirect = true;
        o.watches.push_back(watch);
        t.wr(Cpu::arm9, 0x02000100, 0x02000200);  // the pointer
        std::memcpy(t.mem(Cpu::arm9, 0x02000200), "\x01\x00", 2);
        m.frames = 1;
        observe_vblank(m);
        check("before the display is on neither screen is enabled and no swap happened", o.first_display_frame[0] < 0 && o.first_display_frame[1] < 0 && o.first_swap_effect_frame < 0);
        // Engine A on the upper screen (POWCNT1 bit 15), both engines powered, display mode 1.
        t.w(0, 0x04000304, 2, 0x820F);
        t.w(0, 0x04000000, 4, 0x00010800);       // engine A: graphics display, BG3
        m.frames = 2;
        observe_vblank(m);
        check("the upper screen's first display-enabled frame is the first VBlank with its engine powered and its display mode on; the lower screen's needs engine B", o.first_display_frame[0] == 2 && o.first_display_frame[1] < 0);
        t.w(0, 0x04001000, 4, 0x00010100);       // engine B: graphics display, BG0
        m.frames = 3;
        observe_vblank(m);
        check("engine B enables the lower screen", o.first_display_frame[1] == 3);
        check("the state at the first display-enabled frame names the engines, the layers and the VRAM mapping", o.state_first_display.find("\"layers\"") != std::string::npos && o.state_first_display.find("BG3") != std::string::npos && o.state_first_display.find("\"mapped_as\"") != std::string::npos);
        // A SWAP_BUFFERS executed (the geometry engine reports it to the observer) takes effect at the next VBlank.
        observe_gx(m, 0x50, 1);
        m.frames = 4;
        observe_vblank(m);
        check("the first SWAP_BUFFERS is reported with the frame it executed in and the VBlank it takes effect at", o.first_swap_executed_frame == 3 && o.first_swap_effect_frame == 4);
        check("a watched variable read through a pointer is kept as runs of equal values", o.watches[0].runs.size() == 1 && o.watches[0].runs[0].value == 1 && o.watches[0].runs[0].last == 4);
        std::memcpy(t.mem(Cpu::arm9, 0x02000200), "\x02\x00", 2);
        m.frames = 5;
        observe_vblank(m);
        check("a change of the watched value starts a new run", o.watches[0].runs.size() == 2 && o.watches[0].runs[1].value == 2 && o.watches[0].runs[1].first == 5);
        check("a snapshot was written for frame 3 (asked by number), for the first display-enabled frame and for the first swap", o.written.size() == 3 && o.written[0].frame == 2 && o.written[1].frame == 3 && o.written[2].frame == 4);
        const std::filesystem::path first = dir / "frame_000002_first-display";
        const std::string manifest = [&] {
            const std::vector<u8> bytes = read_file(first / "manifest.json");
            return std::string(bytes.begin(), bytes.end());
        }();
        check("the manifest names the format and its version and lists every raw file", manifest.find("ndogs-video-snapshot") != std::string::npos && manifest.find("\"version\": 3") != std::string::npos && manifest.find("vram_bank_i.bin") != std::string::npos && manifest.find("gx_commands_previous_frame.bin") != std::string::npos);
        check("the raw files have the documented sizes (112 bytes of registers per engine, 2 KiB of palette and of OAM per version, 80 bytes of state, bank sizes)", std::filesystem::file_size(first / "regs_engine_a.bin") == 0x70 && std::filesystem::file_size(first / "palette_v0.bin") == 0x800 && std::filesystem::file_size(first / "oam_v0.bin") == 0x800 && std::filesystem::file_size(first / "state.bin") == 80 && std::filesystem::file_size(first / "line_versions.bin") == 384 && std::filesystem::file_size(first / "vram_bank_e.bin") == 0x10000 && std::filesystem::file_size(first / "gx_control.bin") == 0x400);
        uint8_t regs[2];
        const std::vector<u8> regs_a = read_file(first / "regs_engine_a.bin");
        std::memcpy(regs, regs_a.data() + 2, 2);
        check("regs_engine_a.bin holds the registers as written (DISPCNT high half = display mode 1 | VRAM block bits)", regs[0] == 0x01 && regs[1] == 0x00);
        check("every VBlank adds a row to the state hash series", o.hashes.size() == 5 && o.hashes[0].all != o.hashes[1].all);
        const u64 before = o.hashes.back().main_ram;
        t.wr(Cpu::arm9, 0x02300000, 0xDEADBEEF);
        m.frames = 6;
        observe_vblank(m);
        check("a changed word of main RAM changes the main RAM hash and nothing else changes (the video memories stay)", o.hashes.back().main_ram != before && o.hashes.back().vram == o.hashes[4].vram && o.hashes.back().palette == o.hashes[4].palette);
        const u64 io_before = io_state_hash(m);
        check("the device state hash is a function of the state: the same twice", io_state_hash(m) == io_before);
        t.w(0, 0x04000100, 2, 0x1234);  // TM0CNT_L reload
        check("a device register write changes the device state hash", io_state_hash(m) != io_before);
        std::filesystem::remove_all(dir);
    }
    // ---- thread resumes: each wrong case is named by the check the thread switch makes
    {
        Machine::ThreadPair pair{0x02000020, 0x02000010, 1u << kModeSys};
        const u32 sys = 0x1F;
        check("a context OS_SaveContext made (return site, System mode, ARM state) is accepted", !thread_resume_fault(pair, ParkedThread::Kind::in_context_load, 0x02000010, sys, 0));
        check("a loaded context whose pc is not the save routine's return site is a fault (an edited context, a longjmp)", thread_resume_fault(pair, ParkedThread::Kind::in_context_load, 0x02000014, sys, 0) != nullptr);
        check("a loaded context in Thumb state or in IRQ mode is a fault", thread_resume_fault(pair, ParkedThread::Kind::in_context_load, 0x02000011, sys, 0) != nullptr && thread_resume_fault(pair, ParkedThread::Kind::in_context_load, 0x02000010, 0x12, 0) != nullptr);
        check("a thread interrupted at an address resumes at exactly it, with its Thumb bit", !thread_resume_fault(pair, ParkedThread::Kind::in_irq_return, 0x02000123, 0x3F, 0x02000123) && thread_resume_fault(pair, ParkedThread::Kind::in_irq_return, 0x02000122, 0x3F, 0x02000123) != nullptr);
        check("OS_LoadContext must be called from the paired call site", !thread_park_fault(pair, 0x02000020) && thread_park_fault(pair, 0x02000024) != nullptr);
    }
}

}  // namespace ndogs
