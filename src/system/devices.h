#pragma once
// What the devices of the machine share (DESIGN.txt section 3): the entry points the scheduler, the display timing and the other devices call.

#include <filesystem>
#include <chrono>
#include <memory>

#include "system/audio_sink.h"
#include "system/machine.h"
#include "audio/spu.h"
#include "video/gx.h"

namespace ndogs {

// A timer overflow event (system/timers.cpp). `seq` identifies the event: a timer rewritten since leaves it stale.
void timer_event(Machine& m, u32 arg, u64 seq, u64 time);
// The master clock ticks one timer of `cpu` has made by cycle `now` (the counter the register reads).
u32 timer_counter(const Machine& m, int cpu, int n);

// DMA channels that wait for a start event: 1 VBlank, 2 HBlank, 3 the start of a display line, 4 main memory display, 5 the DS card, 7 the geometry FIFO.
void dma_trigger(Machine& m, int mode);
void dma_display_start(Machine& m, u32 line);
// The card's data-ready: the channels in the DS card start mode (timing 5 on the ARM9, 2 on the ARM7) move one word each.
void dma_trigger_card(Machine& m);

void math_reset();
void math_counts(u64& divisions, u64& roots);  // the divider and square-root unit's state (one machine at a time)

// Both SPI controllers divide the system clock by 8, 16, 32 or 64 for each of eight bits.
constexpr u32 spi_byte_cycles(u16 control) { return 64u << (control & 3); }

// SPI (ARM7) transfers, the sound mixer and the card bus finish their steps here.
void spi_event(Machine& m, u64 time);
void sound_event(Machine& m, u64 time);
void sound_power_changed(Machine& m);
void sound_set_log(Machine& m, std::vector<struct SoundLogRecord>* log);   // starts recording: every step is stepped
void sound_set_sink(Machine& m, AudioSink* sink);   // attaches (or detaches) the output; a real-time sink starts the mixer at once
void sound_log_access(Machine& m, u32 address, u32 width, u32 value);   // the ARM7's store as the program made it (the sequencer comparison)
void sound_flush(Machine& m);   // accounts the idle steps up to `now` to the sink
void card_event(Machine& m, u32 arg, u64 time);
// A wireless event (system/wifi.cpp): `seq` identifies it, as a timer's.
void wifi_event(Machine& m, u32 arg, u64 seq);
void wifi_power_changed(Machine& m);   // POWCNT2 was written
// The geometry engine (system/geometry.cpp): advances to `time`, then raises the FIFO interrupt and the DMA request its state calls for.
void geometry_event(Machine& m, u64 time);
// The frame, and with it the next VBlank, moved by `cycles` (Machine::vcount_write).
void geometry_frame_moved(Machine& m, s64 cycles);
// IF bit 21 stays set while the FIFO condition of GXSTAT bits 30-31 holds (an acknowledge does not clear it).
void geometry_irq_hold(Machine& m);
// The wireless window 0x04800000-0x0480FFFF: true when handled (value in/out), false when the address is not wireless.
bool wifi_access(Machine& m, int cpu, bool write, u32 address, u32 width, u32& value);
bool wifi_models(u32 address, bool write);   // whether the model implements reads (or writes) of it; every other access stops the run
bool wifi_touched(Machine& m, u32 address);
// The touch controller's 12-bit readings for a stylus at a screen position (pixels, fractional: 0 <= x < 256, 0 <= y < 192): 16 readings a pixel, the synthesised calibration's own scale (firmware.h).
void touch_adc_from_position(float x, float y, u16& adc_x, u16& adc_y);
// Puts the stylus on a position or lifts it, as the live input and the sweep do.
void touch_set_position(Machine& m, bool down, float x, float y);
// A touch controller conversion exactly as the ARM7's SPI would deliver it: the control byte for `channel`, then the two bytes that carry the 12-bit result. Used by `touch --sweep`.
u16 touch_convert_channel(Machine& m, u32 channel);

// The ARM7's serial devices and the RTC (system/arm7.cpp).
struct Arm7State {
    // SPI (GBATEK, DS Serial Peripheral Interface Bus)
    u16 spicnt = 0;
    u8 spi_in = 0;                  // the byte the last transfer received
    bool spi_busy = false;
    u64 spi_seq = 0;
    // firmware flash
    enum class Flash : u8 { idle, address, data, status } flash = Flash::idle;
    u8 flash_command = 0;
    u32 flash_address = 0;
    int flash_address_bytes = 0;
    bool flash_write_enable = false;
    // power management
    u8 power_regs[8] = {0x0D, 0, 0, 0, 0, 0, 0, 0};
    int power_phase = 0;            // 0 waiting for the index, 1 for the data
    u8 power_index = 0;
    bool power_read = false;
    // touch screen controller
    u32 tsc_stream = 0;
    bool touch_down = false;
    u16 touch_x = 0, touch_y = 0;   // 12-bit readings when down
    // RTC (GBATEK, DS Real-Time Clock)
    u16 rtc_io = 0;                 // the register as last written
    bool rtc_cs = false, rtc_sck = true;
    int rtc_bits = 0, rtc_phase = 0;   // bits shifted in the current byte, 0 command / 1 data
    u8 rtc_shift = 0, rtc_command = 0, rtc_out = 0, rtc_byte = 0, rtc_bytes_left = 0;
    u8 rtc_buffer[7] = {};
    int rtc_buffer_at = 0;
    u8 rtc_status1 = 0, rtc_status2 = 0, rtc_free = 0, rtc_adjust = 0, rtc_alarm1[3] = {}, rtc_alarm2[3] = {}, rtc_int1_freq = 0;
    u8 rtc_weekday_offset = 0;  // the weekday is a separately writable modulo-seven counter
    s64 rtc_offset_seconds = 0;     // set by a write of the date and time
    u16 rcnt = 0x8000;
};

// The sound hardware (system/sound.cpp and audio/spu.cpp, GBATEK "DS Sound"): 16 channels, the mixer and two capture units, stepped on the virtual clock at 32,728.5 Hz
// (33,513,982 / 1024). The mixer's output goes to the audio sink when there is one; either way every state the ARM7's driver can read (busy bits, capture RAM) is exact.
struct SoundState {
    Spu spu;
    AudioSink* sink = nullptr;
    bool mixer_scheduled = false;
    u64 mixer_time = 0;      // the cycle the next scheduled mixer step falls at
    u64 steps = 0;           // mixer steps taken (the idle ones are not stepped)
    u64 next_index = 1;      // step 1 fires at cycle 1024
    u64 reads = 0, writes = 0;   // sample memory words the mixer read and the capture units wrote
    std::vector<struct SoundLogRecord>* log = nullptr;   // run --sound-log: what reaches the SPU and what it makes (system/sound_log.h)
    u32 step_index = 0;          // the step being run (for the log)
    bool last_power = true;
    u16 last_left = 0x200, last_right = 0x200;
};
// Writes a SOUNDxCNT register (also for the selftests).
void sound_channel_control_write(Machine& m, int channel, u32 value);

// The geometry engine's command side (system/geometry.cpp, GBATEK "DS 3D Geometry Commands", "DS 3D Status", "DS 3D Matrix Stack"): the command FIFO with its
// pipe, the packed-command parser, the matrix-stack pointers GXSTAT shows, and the timing of each command. Vertices, matrices and polygons are not
// processed here (the CPU geometry engine of DESIGN.txt section 4 does that for the renderer); nothing the boot path reads depends on them.
struct GeometryState {
    struct Entry {
        u8 cmd = 0;
        u32 param = 0;
        u64 arrival = 0;
    };
    static constexpr u32 kRing = 2048;  // fixed: the FIFO's 256 entries and the pipe, with room for the DMA's overfill (GBATEK warns of it)
    Entry ring[kRing];
    u32 head = 0, size = 0;
    // the GXFIFO word parser
    u32 packed = 0;
    int packed_left = 0, params_left = 0;
    u8 current_cmd = 0;
    // the engine
    u64 engine_time = 0;        // when it finishes what it has started
    u32 stack_queued = 0, test_queued = 0;
    u64 stack_busy_until = 0;
    u64 event_time = 0;         // the next Geometry event already scheduled (0: none)
    // the geometry engine proper (video/geometry.cpp): matrices, vertices, lighting, polygons, the test results; GXSTAT's stack bits come from it
    gx::GeometryEngine engine;
    // the host time the engine's arithmetic takes (time-stamp counter ticks around each command; calibrated against the host clock when reported)
    u64 engine_ticks = 0, engine_commands_timed = 0, tick_origin = 0;
    std::chrono::steady_clock::time_point clock_origin = std::chrono::steady_clock::now();
    u64 test_busy_until = 0;    // BOX_TEST, POS_TEST and VEC_TEST show busy in GXSTAT bit 0 until then
    // what the last SWAP_BUFFERS handed to the rendering engine, with the registers latched at that VBlank (system/geometry.cpp geometry_vblank)
    std::shared_ptr<const std::vector<gx::Polygon>> polygons;
    gx::RenderRegisters regs;
    u32 swap_attributes = 0;
    u32 last_swap_depth_bit = 0;   // SWAP_BUFFERS bit 1 of the previous swap command
    u8 irq_mode = 0;            // GXSTAT bits 30-31
    u64 executed = 0, swaps = 0;
    // 3D control registers the renderer reads in step 4 (all write-only on the hardware)
    u8 control[0x400] = {};
};
// At the VBlank that ends the visible lines: the renderer's registers are latched and, when a SWAP_BUFFERS has executed, the polygon list swaps (the frame the 2D engine shows next).
void geometry_vblank(Machine& m);
// Pushes one GXFIFO word, or one write to a command port (command `cmd`, 0 for the GXFIFO itself).
void geometry_write(Machine& m, int cpu, u8 cmd, u32 value);
// GXSTAT as the hardware reads it now.
u32 geometry_status(Machine& m);
// Runs the commands that have started by now (they run lazily; see advance in system/geometry.cpp): for what reads the engine's state directly.
void geometry_catch_up(Machine& m);

// The card bus (system/card.cpp, GBATEK "DS Cartridge I/O Ports", "DS Cartridge Protocol", "DS Cartridge Backup", "DS Firmware Serial Flash Memory").
struct CardState {
    // The ROM side: a block transfer started by ROMCTRL bit 31 sends the eight command bytes, waits the gap, then delivers the block one word at a time.
    u16 auxcnt = 0;
    u32 romctrl = 0;
    u8 command[8] = {};
    bool busy = false;          // ROMCTRL bit 31
    bool word_ready = false;    // ROMCTRL bit 23
    u32 word = 0;
    u32 block_bytes = 0, delivered = 0;
    u8 kind = 0;                // the command's class (see card.cpp)
    u32 address = 0;
    const std::vector<u8>* rom = nullptr;
    u32 rom_bytes = 0;          // the chip's size: a ROM file cut after its used part (install.cpp accepts one) lacks FFh padding, and a read past its end gives that padding
    u32 chip_id = 0;
    // The backup flash on the card's SPI bus (AUXSPICNT bit 13): ST M45PE20-style, 256 KiB, pages of 256 bytes, sectors of 64 KiB.
    std::vector<u8> save;
    bool save_dirty = false;
    u8 spi_in = 0;
    bool spi_busy = false;
    enum class Flash : u8 { idle, address, data, status, ignore } flash = Flash::idle;
    u8 flash_command = 0;
    u32 flash_address = 0;
    int flash_address_bytes = 0;
    bool write_enable = false, write_in_progress = false;
    u64 write_seq = 0;
    u8 page[256] = {};  // the flash's circular page buffer
    u32 page_bytes = 0;
    u32 page_start = 0;
    bool deep_power_down = false;
};

}  // namespace ndogs
