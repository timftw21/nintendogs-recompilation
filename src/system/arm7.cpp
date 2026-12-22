// The ARM7's own devices (DESIGN.txt section 3): the SPI bus with the firmware flash, the power management device and the touch screen controller,
// the RTC, the serial port's general-purpose mode, the keys, and the power control registers (GBATEK "DS Serial Peripheral Interface Bus", "DS Power
// Management Device", "DS Touch Screen Controller (TSC)", "DS Real-Time Clock (RTC)").

#include <algorithm>
#include <cmath>

#include "cpu/stop.h"
#include "system/devices.h"
#include "system/mic.h"
#include "system/firmware.h"
#include "common/local_time.h"

namespace ndogs {

namespace {

Arm7State& A(Machine& m) { return *m.a7; }

[[noreturn]] void stop_device(Machine& m, int cpu, u32 address, u32 width, u32 value, const char* text) {
    StopDetail d;
    d.address = address;
    d.width = width;
    d.value = value;
    d.text = text;
    guest_stop(*m.ctx[cpu], StopReason::UnimplementedRegisterBit, d);
}

// ---- SPI ---------------------------------------------------------------------------------------------------------------------------------

// The firmware flash (GBATEK, DS Firmware): READ 03h with a 24-bit address, RDSR 05h, WREN 06h, WRDI 04h; a write or erase stops (the synthesised
// firmware is never changed: the game's settings writes are not part of the boot).
u8 firmware_transfer(Machine& m, u8 in) {
    Arm7State& a = A(m);
    const std::vector<u8>& flash = *m.firmware;
    switch (a.flash) {
        case Arm7State::Flash::idle:
            a.flash_command = in;
            switch (in) {
                case 0x03: a.flash = Arm7State::Flash::address; a.flash_address = 0; a.flash_address_bytes = 0; return 0;
                case 0x05: a.flash = Arm7State::Flash::status; return 0;
                case 0x06: a.flash_write_enable = true; return 0;
                case 0x04: a.flash_write_enable = false; return 0;
                default: stop_device(m, 1, 0x040001C2, 1, in, "a firmware flash command other than READ, RDSR, WREN and WRDI (the synthesised firmware is never written)");
            }
        case Arm7State::Flash::address:
            a.flash_address = (a.flash_address << 8) | in;
            if (++a.flash_address_bytes == 3) a.flash = Arm7State::Flash::data;
            return 0;
        case Arm7State::Flash::data: {
            const u8 v = flash[a.flash_address % flash.size()];
            ++a.flash_address;
            return v;
        }
        case Arm7State::Flash::status: return a.flash_write_enable ? 0x02 : 0x00;  // WEL; never busy
    }
    return 0;
}

// The power management device: an index byte (bit 7 read), then one data byte (GBATEK: registers 0-3 on the original DS).
u8 power_transfer(Machine& m, u8 in) {
    Arm7State& a = A(m);
    if (a.power_phase == 0) {
        a.power_index = in & 0x7F;
        a.power_read = (in & 0x80) != 0;
        a.power_phase = 1;
        return 0;
    }
    const u8 index = a.power_index & 3;  // 4..7Fh mirror 0..3 on the original DS
    if (a.power_read) return a.power_regs[index];
    switch (index) {
        case 0:
            a.power_regs[0] = in & 0x7F;
            if (in & 0x40) m.power_off();   // bit 6 shuts the DS down (GBATEK): the game's answer to "Power off now?" after a save
            break;
        case 1: break;                      // battery status: read only; the battery is always good
        case 2: a.power_regs[2] = in & 1; break;
        case 3: a.power_regs[3] = in & 3; break;
    }
    return 0;
}

// The touch screen controller: a control byte with the start bit begins a conversion; its result (a dummy zero bit, then 12 or 8 bits, MSB first) streams out
// over the next bytes while the next control byte may already be sent.
u8 touch_transfer(Machine& m, u8 in) {
    Arm7State& a = A(m);
    const u8 reply = static_cast<u8>(a.tsc_stream >> 24);
    a.tsc_stream <<= 8;
    if (in & 0x80) {
        const u32 channel = (in >> 4) & 7;
        u32 value = 0;
        if (m.live && channel != 6 && channel != 0 && channel != 2 && channel != 7) {
            // Live input: this conversion reads the stylus at its own virtual time (ui/pen_track.h: interpolated between the host's events, with a short touch still seen once). The calibration is
            // exact: 16 ADC counts a pixel.
            const PenSample s = m.pen_track.sample(m.now);
            touch_set_position(m, s.down, s.x, s.y);
        }
        switch (channel) {
            case 0: value = 0x6AC; break;                                   // temperature 0 (needs calibration: a plausible constant)
            case 1: value = a.touch_down ? a.touch_y : 0xFFF; break;       // Y position: released reads FFFh
            case 2: value = 0; break;                                       // battery voltage: tied to GND on the NDS
            case 3: value = a.touch_down ? 0x200 : 0; break;                // Z1
            case 4: value = a.touch_down ? 0x400 : 0xFFF; break;            // Z2
            case 5: value = a.touch_down ? a.touch_x : 0; break;            // X position: released reads 000h
            case 6: value = m.mic->convert(m.now, (a.power_regs[2] & 1) != 0, a.power_regs[3] & 3); break;   // AUX: the microphone, through the power management chip's amplifier
            case 7: value = 0x6D0; break;                                   // temperature 1
        }
        if (m.touch_tracing) m.trace_touch(1, static_cast<u8>(channel), static_cast<u16>(value));
        if (in & 8) a.tsc_stream = (value & 0xFF0) << 19;                    // 8-bit mode: a dummy bit, then 8 bits
        else a.tsc_stream = (value & 0xFFF) << 19;                          // 12-bit mode: a dummy bit, then 12 bits
    }
    return reply;
}

}  // namespace

void touch_adc_from_position(float x, float y, u16& adc_x, u16& adc_y) {
    adc_x = static_cast<u16>(std::clamp(static_cast<int>(std::floor(x * 16.0f)), 0, 255 * 16 + 15));
    adc_y = static_cast<u16>(std::clamp(static_cast<int>(std::floor(y * 16.0f)), 0, 191 * 16 + 15));
}

void touch_set_position(Machine& m, bool down, float x, float y) {
    Arm7State& a = A(m);
    a.touch_down = down;
    if (down) touch_adc_from_position(x, y, a.touch_x, a.touch_y);
}

u16 touch_convert_channel(Machine& m, u32 channel) {
    Arm7State& a = A(m);
    a.tsc_stream = 0;
    touch_transfer(m, static_cast<u8>(0x80 | (channel << 4)));   // the control byte: start bit, channel, 12-bit mode, differential reference
    const u8 hi = touch_transfer(m, 0);
    const u8 lo = touch_transfer(m, 0);
    return static_cast<u16>(((hi & 0x7F) << 5) | (lo >> 3));
}

namespace {

void spi_complete(Machine& m, u64) {
    Arm7State& a = A(m);
    a.spi_busy = false;
    if ((a.spicnt >> 14) & 1) m.raise(1, irq::Spi);
    m.note_change();
}

u32 spicnt_read(Machine& m, int, u32) { return (A(m).spicnt & 0xCF03) | (A(m).spi_busy ? 0x80 : 0); }

void spicnt_write(Machine& m, int, u32, u32 v) {
    Arm7State& a = A(m);
    if (a.spi_busy) return;  // the register is locked while a transfer runs
    const u16 old = a.spicnt;
    a.spicnt = static_cast<u16>(v & 0xCF03);
    // A device deselected between transfers forgets its sequence.
    if (!((a.spicnt >> 15) & 1) || (((old >> 8) & 3) != ((a.spicnt >> 8) & 3))) {
        a.flash = Arm7State::Flash::idle;
        a.power_phase = 0;
        a.tsc_stream = 0;
    }
}

u32 spidata_read(Machine& m, int, u32) { return A(m).spi_in; }

void spidata_write(Machine& m, int, u32, u32 v) {
    Arm7State& a = A(m);
    if (!((a.spicnt >> 15) & 1)) return;  // the bus is disabled
    if (a.spi_busy) return;
    if ((a.spicnt >> 10) & 1) stop_device(m, 1, 0x040001C2, 2, v, "the SPI 16-bit transfer mode (GBATEK: bugged, only every second byte arrives)");
    const u8 in = static_cast<u8>(v);
    switch ((a.spicnt >> 8) & 3) {
        case 0: a.spi_in = power_transfer(m, in); break;
        case 1:
            if (!m.firmware || m.firmware->empty()) stop_device(m, 1, 0x040001C2, 1, in, "no firmware is loaded");
            a.spi_in = firmware_transfer(m, in);
            break;
        case 2: a.spi_in = touch_transfer(m, in); break;
        default: stop_device(m, 1, 0x040001C0, 2, a.spicnt, "SPI device 3 is reserved");
    }
    const bool hold = (a.spicnt >> 11) & 1;
    if (!hold) {  // the chip select is released after this byte
        a.flash = Arm7State::Flash::idle;
        a.power_phase = 0;
        a.tsc_stream = 0;
    }
    ++m.stats.spi_bytes;
    a.spi_busy = true;
    a.spi_seq = m.schedule(m.now + spi_byte_cycles(a.spicnt), EventKind::Spi, 0);
}

// ---- the RTC -------------------------------------------------------------------------------------------------------------------------------

u8 bcd(u32 v) { return static_cast<u8>(((v / 10) << 4) | (v % 10)); }
u32 unbcd(u8 v) { return (v >> 4) * 10 + (v & 15); }

// Seconds since 2000-01-01 00:00:00 to the calendar (days from civil, Howard Hinnant's algorithm).
void civil_from_seconds(u64 seconds, u32& year, u32& month, u32& day, u32& wday, u32& hour, u32& minute, u32& second) {
    const u64 days = seconds / 86400, rem = seconds % 86400;
    hour = static_cast<u32>(rem / 3600);
    minute = static_cast<u32>(rem % 3600 / 60);
    second = static_cast<u32>(rem % 60);
    wday = static_cast<u32>((days + 6) % 7);  // 2000-01-01 was a Saturday; 0 = Sunday
    const s64 z = static_cast<s64>(days) + 10957 + 719468;  // days since 0000-03-01 (the 10957 days from 1970 to 2000)
    const s64 era = z / 146097;
    const u32 doe = static_cast<u32>(z - era * 146097);
    const u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const u32 mp = (5 * doy + 2) / 153;
    day = doy - (153 * mp + 2) / 5 + 1;
    month = mp < 10 ? mp + 3 : mp - 9;
    year = static_cast<u32>(yoe + era * 400) + (month <= 2 ? 1 : 0);
}

u64 seconds_from_civil(u32 y, u32 mo, u32 d, u32 h, u32 mi, u32 s) {
    const s64 yy = mo <= 2 ? static_cast<s64>(y) - 1 : y;
    const s64 era = yy / 400;
    const u32 yoe = static_cast<u32>(yy - era * 400);
    const u32 doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const s64 days = era * 146097 + doe - 719468 - 10957;
    return static_cast<u64>(days * 86400) + h * 3600 + mi * 60 + s;
}

// The current RTC time in seconds since 2000-01-01: the time at power on plus the virtual time, and what the game set.
// In play the RTC is the host's local time (seconds since 2000-01-01, as a DS's clock is set where its owner is) plus the setting's offset, which is fixed while the game runs (the firmware's record of it, firmware.cpp, has to agree), and stays host time while the virtual clock is paused; a headless run counts from its
// --rtc time by the virtual clock, so that runs repeat.
u64 rtc_base(Machine& m) {
    if (m.options.rtc_host_clock) return static_cast<u64>(host_local_seconds_since_2000() + m.options.owner_profile.rtc_offset_seconds);
    return m.options.rtc_start_seconds + m.now / kMasterClockHz;
}
u64 rtc_now(Machine& m) { return static_cast<u64>(static_cast<s64>(rtc_base(m)) + A(m).rtc_offset_seconds); }

void rtc_load_parameters(Machine& m, Arm7State& a, u8 index) {
    // Prepare the bytes a read of register `index` returns (a.rtc_buffer) and their count.
    u32 y, mo, d, w, h, mi, s;
    civil_from_seconds(rtc_now(m), y, mo, d, w, h, mi, s);
    const bool mode24 = (a.rtc_status1 >> 1) & 1;
    auto hour_byte = [&](u32 hh) -> u8 {
        return static_cast<u8>(bcd(mode24 ? hh : hh % 12) | (hh >= 12 ? 0x40 : 0));
    };
    switch (index) {
        case 0: a.rtc_buffer[0] = a.rtc_status1; a.rtc_bytes_left = 1; a.rtc_status1 &= 0x0F; break;  // the flags clear on read
        case 4: a.rtc_buffer[0] = a.rtc_status2; a.rtc_bytes_left = 1; break;
        case 2:
            a.rtc_buffer[0] = bcd(y % 100), a.rtc_buffer[1] = bcd(mo), a.rtc_buffer[2] = bcd(d), a.rtc_buffer[3] = static_cast<u8>((w + a.rtc_weekday_offset) % 7), a.rtc_buffer[4] = hour_byte(h), a.rtc_buffer[5] = bcd(mi), a.rtc_buffer[6] = bcd(s);
            a.rtc_bytes_left = 7;
            break;
        case 6: a.rtc_buffer[0] = hour_byte(h), a.rtc_buffer[1] = bcd(mi), a.rtc_buffer[2] = bcd(s); a.rtc_bytes_left = 3; break;
        case 1: a.rtc_buffer[0] = a.rtc_int1_freq; a.rtc_bytes_left = (a.rtc_status2 & 0xF) == 4 ? 3 : 1; if (a.rtc_bytes_left == 3) std::memcpy(a.rtc_buffer, a.rtc_alarm1, 3); break;
        case 5: std::memcpy(a.rtc_buffer, a.rtc_alarm2, 3); a.rtc_bytes_left = 3; break;
        case 3: a.rtc_buffer[0] = a.rtc_adjust; a.rtc_bytes_left = 1; break;
        case 7: a.rtc_buffer[0] = a.rtc_free; a.rtc_bytes_left = 1; break;
    }
    a.rtc_buffer_at = 0;
}

void rtc_store_parameter(Machine& m, Arm7State& a, u8 index, int at, u8 value) {
    switch (index) {
        case 0: a.rtc_status1 = static_cast<u8>((a.rtc_status1 & 0xF0) | (value & 0x0E)); if (value & 1) a.rtc_status1 = 0; break;  // bit 0 resets
        case 4: a.rtc_status2 = value; break;
        case 2:
            a.rtc_buffer[at] = value;
            if (at == 6) {  // the whole date and time arrived: the clock continues from it
                const u32 y = 2000 + unbcd(a.rtc_buffer[0]), mo = unbcd(a.rtc_buffer[1] & 0x1F), d = unbcd(a.rtc_buffer[2] & 0x3F);
                u32 h = unbcd(a.rtc_buffer[4] & 0x3F);
                if (!((a.rtc_status1 >> 1) & 1) && (a.rtc_buffer[4] & 0x40)) h = h % 12 + 12;
                const u32 mi = unbcd(a.rtc_buffer[5] & 0x7F), s = unbcd(a.rtc_buffer[6] & 0x7F);
                const u64 date = seconds_from_civil(y, mo, d, h, mi, s);
                a.rtc_weekday_offset = static_cast<u8>(((a.rtc_buffer[3] & 7) + 7 - (date / 86400 + 6) % 7) % 7);
                a.rtc_offset_seconds = static_cast<s64>(date) - static_cast<s64>(rtc_base(m));
            }
            break;
        case 6:
            a.rtc_buffer[at] = value;
            if (at == 2) {
                u32 y, mo, d, w, h, mi, s;
                civil_from_seconds(rtc_now(m), y, mo, d, w, h, mi, s);
                u32 hh = unbcd(a.rtc_buffer[0] & 0x3F);
                if (!((a.rtc_status1 >> 1) & 1) && (a.rtc_buffer[0] & 0x40)) hh = hh % 12 + 12;
                const u64 base = seconds_from_civil(y, mo, d, 0, 0, 0);
                a.rtc_offset_seconds = static_cast<s64>(base + hh * 3600 + unbcd(a.rtc_buffer[1] & 0x7F) * 60 + unbcd(a.rtc_buffer[2] & 0x7F)) - static_cast<s64>(rtc_base(m));
            }
            break;
        case 1: if ((a.rtc_status2 & 0xF) == 4) a.rtc_alarm1[at] = value; else a.rtc_int1_freq = value; break;
        case 5: a.rtc_alarm2[at] = value; break;
        case 3: a.rtc_adjust = value; break;
        case 7: a.rtc_free = value; break;
    }
}

u32 rtc_read(Machine& m, int, u32) {
    Arm7State& a = A(m);
    // The data line (bit 0) carries the RTC's output while the data direction is "read"; the other bits read back what was written.
    u32 v = a.rtc_io & ~1u;
    if (((a.rtc_io >> 4) & 1) == 0) v |= a.rtc_out & 1;
    else v |= a.rtc_io & 1;
    return v;
}

void rtc_write(Machine& m, int, u32, u32 v) {
    Arm7State& a = A(m);
    const bool cs = (v >> 2) & 1, sck = (v >> 1) & 1, write_direction = (v >> 4) & 1, data = v & 1;
    const bool was_cs = a.rtc_cs, was_sck = a.rtc_sck;
    a.rtc_io = static_cast<u16>(v);
    if (cs && !was_cs) {  // a new transaction
        a.rtc_phase = 0;
        a.rtc_bits = 0;
        a.rtc_shift = 0;
    } else if (!cs && was_cs) {
        a.rtc_phase = 0;
    }
    a.rtc_cs = cs;
    a.rtc_sck = sck;
    if (!cs) return;
    if (sck && !was_sck) {
        // The clock rose: the RTC latches the data line when the host writes; the host samples when it reads.
        if (write_direction) {
            a.rtc_shift = static_cast<u8>(a.rtc_shift | (data << a.rtc_bits));  // LSB first
            if (++a.rtc_bits == 8) {
                const u8 byte = a.rtc_shift;
                a.rtc_bits = 0;
                a.rtc_shift = 0;
                if (a.rtc_phase == 0) {
                    // The command byte (forward bit numbering): bits 0-3 are 0110b, bits 4-6 the index, bit 7 read.
                    if ((byte & 0x0F) != 0x06) stop_device(m, 1, 0x04000138, 1, byte, "an RTC command whose fixed bits are not 0110b (the DSi's extended set)");
                    a.rtc_command = byte;
                    ++m.stats.rtc_commands;
                    a.rtc_phase = 1;
                    a.rtc_buffer_at = 0;
                    const u8 index = (byte >> 4) & 7;
                    if (byte & 0x80) rtc_load_parameters(m, a, index);
                    else {
                        const bool three = index == 6 || index == 5 || (index == 1 && (a.rtc_status2 & 0xF) == 4);
                        a.rtc_bytes_left = index == 2 ? 7 : three ? 3 : 1;
                    }
                } else if (!(a.rtc_command & 0x80) && a.rtc_bytes_left) {
                    rtc_store_parameter(m, a, (a.rtc_command >> 4) & 7, a.rtc_buffer_at++, byte);
                    --a.rtc_bytes_left;
                }
            }
        }
    } else if (!sck && was_sck) {
        // The clock fell: a read presents the next bit.
        if (!write_direction && a.rtc_phase == 1 && (a.rtc_command & 0x80) && a.rtc_bytes_left) {
            if (a.rtc_bits == 0) a.rtc_byte = a.rtc_buffer[a.rtc_buffer_at];
            a.rtc_out = (a.rtc_byte >> a.rtc_bits) & 1;
            if (++a.rtc_bits == 8) {
                a.rtc_bits = 0;
                ++a.rtc_buffer_at;
                --a.rtc_bytes_left;
            }
        }
    }
}

// ---- the small registers -------------------------------------------------------------------------------------------------------------------

}  // namespace

void spi_event(Machine& m, u64 time) { spi_complete(m, time); }

void Machine::set_buttons(u16 keys, u8 ext, bool lid_closed) {
    for (int i = 0; i < 2; ++i) {
        const u16 cnt = keycnt[i], mask = cnt & 0x3FF;
        if (!(cnt & 0x4000)) continue;
        const auto match = [&](u16 state) { return (cnt & 0x8000) ? (state & mask) == 0 : (state & mask) != mask; };
        if (!match(keyinput) && match(keys)) raise(i, irq::Keypad);
    }
    if ((extkeyin & 0x80) && !lid_closed) raise(1, irq::Lid);
    keyinput = keys & 0x3FF;
    extkeyin = static_cast<u16>((extkeyin & 0x40) | (ext & 3) | 0x3C | (lid_closed ? 0x80 : 0));
    note_change();
}

void register_sound(std::vector<IoReg>& regs);

void register_arm7_devices(std::vector<IoReg>& regs) {
    register_sound(regs);
    auto add = [&](u32 address, u8 width, u8 cpus, const char* name, const char* device, IoReadFn r, IoWriteFn w, bool subword = false, bool ignored = false) {
        IoReg x;
        x.address = address;
        x.width = width;
        x.cpus = cpus;
        x.name = name;
        x.device = device;
        x.read = r;
        x.write = w;
        x.subword = subword;
        x.ignored = ignored;
        regs.push_back(x);
    };
    add(0x040001C0, 2, 2, "SPICNT", "spi", spicnt_read, spicnt_write);
    add(0x040001C2, 2, 2, "SPIDATA", "spi", spidata_read, spidata_write, true);
    add(0x04000138, 2, 2, "RTC", "rtc", rtc_read, rtc_write, true);  // 16 bits: the unused I/O lines are bits 3 and 8-11 (GBATEK)
    // RCNT: the serial port's mode and the general-purpose lines (the RTC's interrupt line is among them). Stored; the SIO itself is not modelled.
    add(0x04000134, 2, 2, "RCNT", "input", [](Machine& m, int, u32) -> u32 { return A(m).rcnt; }, [](Machine& m, int, u32, u32 v) { A(m).rcnt = static_cast<u16>(v); }, false, true);
    add(0x04000130, 2, 3, "KEYINPUT", "input", [](Machine& m, int, u32) -> u32 { return m.keyinput; }, nullptr, true);
    add(0x04000132, 2, 3, "KEYCNT", "input", [](Machine& m, int c, u32) -> u32 { return m.keycnt[c]; }, [](Machine& m, int c, u32, u32 v) { m.keycnt[c] = static_cast<u16>(v & 0xC3FF); }, true);
    add(0x04000136, 2, 2, "EXTKEYIN", "input", [](Machine& m, int, u32) -> u32 {
        if (m.touch_tracing) m.trace_touch(2, 0, m.extkeyin);
        return m.extkeyin;
    }, nullptr, true);
    // Power: POWCNT2 gates the sound and the wireless hardware, WIFIWAITCNT is the wireless bus timing (not modelled).
    add(0x04000304, 2, 2, "POWCNT2", "system", [](Machine& m, int, u32) -> u32 { return m.powcnt2; }, [](Machine& m, int, u32, u32 v) {
        m.powcnt2 = static_cast<u16>(v & 3);
        sound_power_changed(m);
        wifi_power_changed(m);
    });
    // EXMEMSTAT (the ARM7's view of EXMEMCNT): bits 0-6 are the ARM7's to write (the GBA slot timing, not modelled), bits 7-15 read as the ARM9 set them.
    add(0x04000204, 2, 2, "EXMEMSTAT", "system", [](Machine& m, int, u32) -> u32 { return (m.exmemcnt & 0xFF80) | m.arm7_slot_timing; }, [](Machine& m, int, u32, u32 v) { m.arm7_slot_timing = static_cast<u8>(v & 0x7F); }, false, true);
    add(0x04000206, 2, 2, "WIFIWAITCNT", "system", [](Machine& m, int, u32) -> u32 { return m.wifiwaitcnt; }, [](Machine& m, int, u32, u32 v) { m.wifiwaitcnt = static_cast<u16>(v); }, false, true);
}

}  // namespace ndogs
