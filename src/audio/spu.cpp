// The DS sound hardware (spu.h). Rules from GBATEK "DS Sound" (the registers, the volume, panning and master arithmetic, ADPCM, the PSG duty table, the noise counter, the start delays,
// the capture units); the data path details GBATEK does not give (the channel and capture FIFOs, where a channel's timer and position start, the one-shot end) follow what melonDS 1.1 does,
// which was written against hardware tests and which the replay check (`nintendogs-tool sound --check`) proves equal sample for sample.

#include "audio/spu.h"

#include <algorithm>
#include <cstring>

namespace ndogs {

const u16 kAdpcmStepTable[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,
    118,   130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,
    1878,  2066,  2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086,
    29794, 32767};
const s8 kAdpcmIndexTable[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
// Wave duty N: HIGH for (N + 1) of 8 samples, LOW for the rest, the cycle starting LOW; duty 7 is 0% (always low).
const s16 kPsgDutyTable[8][8] = {
    {-0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, 0x7FFF}, {-0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, 0x7FFF, 0x7FFF},
    {-0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF},       {-0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF},
    {-0x7FFF, -0x7FFF, -0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF},         {-0x7FFF, -0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF},
    {-0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF},           {-0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF, -0x7FFF}};

namespace {
constexpr u32 kStepTicks = 512;   // timer ticks (half the master clock) in a mixer step of 1024 master cycles
constexpr u32 kBusy = 0x80000000u;

// A 16.8 fixed-point value as an integer of `bits` fraction bits dropped: the floor, except (GBATEK, "DS Sound Capture") a negative value whose fraction's MSB is set rounds up.
s32 drop_fraction(s32 v, int bits, bool floor_only) {
    s32 r = v >> bits;
    if (!floor_only && v < 0 && (v & (1 << (bits - 1)))) ++r;
    return r;
}
}  // namespace

void Spu::reset() {
    for (Channel& c : ch_) c = Channel{};
    for (Capture& c : cap_) c = Capture{};
    for (int i = 0; i < 16; ++i) set_channel_cnt(i, 0);
    cnt_ = 0;
    bias_ = 0x200;
    master_ = 0;
    steps_ = 0;
}

void Spu::set_channel_cnt(int index, u32 value) {
    Channel& c = ch_[static_cast<size_t>(index)];
    const u32 old = c.cnt;
    c.cnt = value & 0xFF7F837F;
    c.volume = static_cast<u8>(c.cnt & 0x7F);
    if (c.volume == 127) c.volume = 128;
    static const u8 shift[4] = {4, 3, 2, 0};
    c.volume_shift = shift[(c.cnt >> 8) & 3];
    c.pan = static_cast<u8>((c.cnt >> 16) & 0x7F);
    if (c.pan == 127) c.pan = 128;
    if ((c.cnt & kBusy) && !(old & kBusy)) {
        c.key_on = true;
    } else if (!(c.cnt & kBusy)) {
        c.key_on = false;
        c.running = false;
        c.ended_hold = false;
    }
}

bool Spu::idle() const {
    for (const Channel& c : ch_)
        if (c.running || c.key_on || (c.ended_hold && c.held != 0)) return false;
    return !((cap_[0].cnt | cap_[1].cnt) & 0x80);
}

SpuOutput Spu::idle_output() const {
    SpuOutput o;
    if (power_) {
        const s32 v = std::clamp<s32>(0 + bias_, 0, 0x3FF);
        o.left = o.right = static_cast<u16>(v);
    }
    return o;
}

u32 Spu::read(u32 address, int width) const {
    auto narrow = [&](u32 value, u32 offset) -> u32 { return width == 4 ? value : width == 2 ? (value >> (offset * 8)) & 0xFFFF : (value >> (offset * 8)) & 0xFF; };
    if (address < 0x04000500) {
        const Channel& c = ch_[(address >> 4) & 15];
        const u32 offset = address & 15;
        if (offset < 4) return narrow(c.cnt, offset);
        return 0;   // source, timer, loop start and length are write-only
    }
    switch (address & ~3u) {
        case 0x04000500: return narrow(cnt_, address & 3);
        case 0x04000504: return narrow(bias_, address & 3);
        case 0x04000508: return narrow(cap_[0].cnt | (cap_[1].cnt << 8), address & 3);
        case 0x04000510: return narrow(cap_[0].dst, address & 3);
        case 0x04000518: return narrow(cap_[1].dst, address & 3);
        default: return 0;
    }
}

void Spu::write(u32 address, int width, u32 value) {
    auto merge = [&](u32 old, u32 offset) -> u32 {
        if (width == 4) return value;
        const u32 mask = (width == 2 ? 0xFFFFu : 0xFFu) << (offset * 8);
        return (old & ~mask) | ((value << (offset * 8)) & mask);
    };
    if (address < 0x04000500) {
        const int index = static_cast<int>((address >> 4) & 15);
        Channel& c = ch_[static_cast<size_t>(index)];
        const u32 offset = address & 15;
        if (offset < 4) {
            set_channel_cnt(index, merge(c.cnt, offset));
        } else if (offset == 4) {
            c.sad = value & 0x07FFFFFC;
        } else if (offset == 8 || offset == 10) {
            if (offset == 8) {
                c.timer_reload = static_cast<u16>(value);
                if (index == 1) cap_[0].timer_reload = static_cast<u16>(value);   // capture 0 and 1 use the timers of channels 1 and 3
                if (index == 3) cap_[1].timer_reload = static_cast<u16>(value);
                if (width == 4) c.loop_pos = ((value >> 16) & 0xFFFF) << 2;
            } else {
                c.loop_pos = (value & 0xFFFF) << 2;
            }
        } else if (offset == 12) {
            c.length = (width == 4 ? (value & 0x1FFFFF) : (((c.length >> 2) & 0xFFFF0000u) | (value & 0xFFFF))) << 2;
        } else if (offset == 14) {
            c.length = (((c.length >> 2) & 0x0000FFFFu) | ((value & 0x1F) << 16)) << 2;
        }
        return;
    }
    switch (address) {
        case 0x04000500:
        case 0x04000501: {
            u32 v = merge(cnt_, address & 3);
            cnt_ = static_cast<u16>(v & 0xBF7F);
            master_ = static_cast<u8>(cnt_ & 0x7F);
            if (master_ == 127) master_ = 128;
            return;
        }
        case 0x04000504:
        case 0x04000505: bias_ = static_cast<u16>(merge(bias_, address & 3) & 0x3FF); return;
        case 0x04000508:
        case 0x04000509: {
            const u32 old = cap_[0].cnt | (cap_[1].cnt << 8);
            const u32 v = merge(old, address & 3);
            for (int i = 0; i < 2; ++i) {
                if (width == 1 && static_cast<int>(address & 3) != i) continue;
                Capture& c = cap_[static_cast<size_t>(i)];
                u8 val = static_cast<u8>((v >> (8 * i)) & 0xFF);
                if ((val & 0x80) && !(c.cnt & 0x80)) {
                    c.timer = c.timer_reload;
                    c.pos = 0;
                    c.fifo_read = c.fifo_write = c.fifo_off = c.fifo_level = 0;
                }
                val &= 0x8F;
                if (!(val & 0x80)) val &= static_cast<u8>(~0x01);
                c.cnt = val;
            }
            return;
        }
        case 0x04000510: cap_[0].dst = value & 0x07FFFFFC; return;
        case 0x04000514: cap_[0].length = (value & 0xFFFF) ? (value & 0xFFFF) << 2 : 4; return;
        case 0x04000518: cap_[1].dst = value & 0x07FFFFFC; return;
        case 0x0400051C: cap_[1].length = (value & 0xFFFF) ? (value & 0xFFFF) << 2 : 4; return;
        default: return;
    }
}

void Spu::end_channel(Channel& c) {
    // The sound has ended (one-shot): the last sample is over. With Hold (GBATEK) it is kept, else the output is zero.
    c.running = false;
    c.cnt &= ~kBusy;
    ++hits_.one_shot_ends;
    if (c.cnt & 0x8000) ++hits_.hold_ends;
    if ((c.cnt & 0x8000) && !quirks_.ignore_hold) {
        c.ended_hold = true;
        c.held = c.sample;
    } else {
        c.sample = 0;
    }
}

void Spu::buffer(Channel& c, SpuMemory& memory) {
    const u32 total = c.loop_pos + c.length;
    if (c.fifo_off >= total) {
        const u32 repeat = (c.cnt >> 27) & 3;
        if (repeat & 1) c.fifo_off = c.loop_pos;
        else if (repeat & 2) return;   // a one-shot sound: everything has been read
    }
    u32 burst = 16;
    if (c.fifo_off + 16 > total) burst = total - c.fifo_off;
    // The sound DMA cannot read the ARM7 BIOS.
    if (c.sad + c.fifo_off >= 0x4000) {
        for (u32 i = 0; i < burst; i += 4) {
            c.fifo[c.fifo_write] = memory.read32(c.sad + c.fifo_off);
            c.fifo_off += 4;
            c.fifo_write = (c.fifo_write + 1) & 7;
        }
    } else {
        for (u32 i = 0; i < burst; i += 4) {
            c.fifo[c.fifo_write] = 0;
            c.fifo_off += 4;
            c.fifo_write = (c.fifo_write + 1) & 7;
        }
    }
    c.fifo_level += burst;
}

template <class T>
T Spu::fifo_read(Channel& c, SpuMemory& memory) {
    T ret;
    std::memcpy(&ret, reinterpret_cast<const u8*>(c.fifo) + c.fifo_read, sizeof(T));
    c.fifo_read = (c.fifo_read + sizeof(T)) & 0x1F;
    c.fifo_level -= sizeof(T);
    if (c.fifo_level <= 16) buffer(c, memory);
    return ret;
}

void Spu::start_channel(Channel& c, int, SpuMemory& memory) {
    const u32 format = (c.cnt >> 29) & 3;
    const bool was_held = c.ended_hold;
    c.timer = c.timer_reload;
    c.pos = format == 3 ? -1 : -3;
    c.noise = 0x7FFF;
    c.sample = was_held && format != 3 ? c.held : 0;   // Hold: the old level lasts through the first sample, then zero (the hold flag's known quirk)
    c.running = true;
    c.hold_start = was_held && format != 3;
    c.ended_hold = false;
    c.fifo_read = c.fifo_write = c.fifo_off = c.fifo_level = 0;
    if (format != 3) {
        buffer(c, memory);
        buffer(c, memory);
    }
}

void Spu::next_sample(Channel& c, int index, int type, SpuMemory& memory) {
    const u32 repeat = (c.cnt >> 27) & 3;
    const bool one_shot = (repeat & 2) && !(repeat & 1);
    switch (type) {
        case 0: {   // PCM8
            ++c.pos;
            if (c.hold_start && c.pos == -2) c.sample = 0, c.hold_start = false;
            if (c.pos < 0) break;
            const s32 total = static_cast<s32>(c.loop_pos + c.length);
            if (c.pos >= total) {
                if (repeat & 1) c.pos = static_cast<s32>(c.loop_pos);
                else if (repeat & 2) {
                    end_channel(c);
                    return;
                }
            }
            const s8 v = fifo_read<s8>(c, memory);
            c.sample = static_cast<s16>(v * 256);
            if (one_shot && !quirks_.late_busy_clear && c.pos == total - 1) c.cnt &= ~kBusy;
            break;
        }
        case 1: {   // PCM16
            ++c.pos;
            if (c.hold_start && c.pos == -2) c.sample = 0, c.hold_start = false;
            if (c.pos < 0) break;
            const s32 total = static_cast<s32>(c.loop_pos + c.length);
            if ((c.pos << 1) >= total) {
                if (repeat & 1) c.pos = static_cast<s32>(c.loop_pos >> 1);
                else if (repeat & 2) {
                    end_channel(c);
                    return;
                }
            }
            c.sample = fifo_read<s16>(c, memory);
            if (one_shot && !quirks_.late_busy_clear && (c.pos << 1) == total - 2) c.cnt &= ~kBusy;
            break;
        }
        case 2: {   // IMA-ADPCM
            ++c.pos;
            if (c.hold_start && c.pos == -2) c.sample = 0, c.hold_start = false;
            if (c.pos < 8) {
                if (c.pos == 0) {
                    const u32 header = fifo_read<u32>(c, memory);
                    c.adpcm_val = static_cast<s16>(header & 0xFFFF);
                    c.adpcm_index = std::min<s32>(static_cast<s32>((header >> 16) & 0x7F), 88);
                    c.adpcm_val_loop = c.adpcm_val;
                    c.adpcm_index_loop = c.adpcm_index;
                }
                break;
            }
            const s32 total = static_cast<s32>(c.loop_pos + c.length);
            if ((c.pos >> 1) >= total) {
                if (repeat & 1) {
                    c.pos = static_cast<s32>(c.loop_pos << 1);
                    c.adpcm_val = c.adpcm_val_loop;
                    c.adpcm_index = c.adpcm_index_loop;
                    c.adpcm_byte = fifo_read<u8>(c, memory);
                } else if (repeat & 2) {
                    end_channel(c);
                    return;
                }
            } else {
                if (!(c.pos & 1)) c.adpcm_byte = fifo_read<u8>(c, memory);
                else c.adpcm_byte >>= 4;
                const u32 step = kAdpcmStepTable[c.adpcm_index];
                u32 diff = step >> 3;
                if (c.adpcm_byte & 1) diff += step >> 2;
                if (c.adpcm_byte & 2) diff += step >> 1;
                if (c.adpcm_byte & 4) diff += step;
                if (c.adpcm_byte & 8) c.adpcm_val = std::max<s32>(c.adpcm_val - static_cast<s32>(diff), -0x7FFF);
                else c.adpcm_val = std::min<s32>(c.adpcm_val + static_cast<s32>(diff), 0x7FFF);
                c.adpcm_index = std::clamp<s32>(c.adpcm_index + kAdpcmIndexTable[c.adpcm_byte & 7], 0, 88);
                if (c.pos == static_cast<s32>(c.loop_pos << 1)) {
                    c.adpcm_val_loop = c.adpcm_val;
                    c.adpcm_index_loop = c.adpcm_index;
                }
            }
            c.sample = static_cast<s16>(c.adpcm_val);
            if (one_shot && !quirks_.late_busy_clear && c.pos == 2 * total - 1) c.cnt &= ~kBusy;
            break;
        }
        case 3:   // PSG: eight samples a cycle, always LOW first
            ++c.pos;
            c.sample = kPsgDutyTable[(c.cnt >> 24) & 7][c.pos & 7];
            break;
        default:   // noise: a 15-bit counter, shifted right; a carry out gives LOW and the taps, else HIGH
            if (c.noise & 1) {
                c.noise = static_cast<u16>((c.noise >> 1) ^ 0x6000);
                c.sample = -0x7FFF;
            } else {
                c.noise >>= 1;
                c.sample = 0x7FFF;
            }
            break;
    }
    (void)index;
}

s32 Spu::run_channel(int index, SpuMemory& memory) {
    Channel& c = ch_[static_cast<size_t>(index)];
    const u32 format = (c.cnt >> 29) & 3;
    int type;
    if (format == 3) {
        if (index >= 14) type = 4;
        else if (index >= 8) type = 3;
        else return 0;   // PSG and noise exist on channels 8-15 only
    } else {
        type = static_cast<int>(format);
    }
    if (!(c.cnt & kBusy) && !c.running) return c.ended_hold ? (static_cast<s32>(c.held) << c.volume_shift) * c.volume : 0;
    if (type < 3 && (c.length + c.loop_pos) < 16) return 0;   // under four words: no output, the busy bit stays set
    if (c.key_on) {
        start_channel(c, index, memory);
        c.key_on = false;
    }
    if (!c.running) return 0;
    c.timer += kStepTicks;
    while (c.timer >> 16) {
        c.timer = c.timer_reload + (c.timer - 0x10000);
        next_sample(c, index, type, memory);
        if (!c.running) break;
    }
    s32 val = c.sample;
    val <<= c.volume_shift;
    val *= c.volume;
    return val;
}

void Spu::capture_flush(Capture& c, SpuMemory& memory) {
    for (int i = 0; i < 4; ++i) {
        memory.write32(c.dst + c.fifo_off, c.fifo[c.fifo_read]);
        c.fifo_read = (c.fifo_read + 1) & 3;
        c.fifo_level -= 4;
        c.fifo_off += 4;
        if (c.fifo_off >= c.length) {
            c.fifo_off = 0;
            break;
        }
    }
}

template <class T>
void Spu::capture_push(Capture& c, T value, SpuMemory& memory) {
    std::memcpy(reinterpret_cast<u8*>(c.fifo) + c.fifo_write, &value, sizeof(T));
    c.fifo_write = (c.fifo_write + sizeof(T)) & 0xF;
    c.fifo_level += sizeof(T);
    if (c.fifo_level >= 16) capture_flush(c, memory);
}

void Spu::capture_run(int unit, s32 v168, SpuMemory& memory, bool) {
    Capture& c = cap_[static_cast<size_t>(unit)];
    c.timer += kStepTicks;
    const bool eight = (c.cnt & 8) != 0;
    while (c.timer >> 16) {
        c.timer = c.timer_reload + (c.timer - 0x10000);
        if (v168 < 0 && (v168 & (eight ? 0x8000 : 0x80))) ++hits_.capture_rounding;
        if (eight) {
            capture_push<s8>(c, static_cast<s8>(drop_fraction(v168, 16, quirks_.floor_capture)), memory);
            ++c.pos;
        } else {
            capture_push<s16>(c, static_cast<s16>(drop_fraction(v168, 8, quirks_.floor_capture)), memory);
            c.pos += 2;
        }
        if (c.pos >= static_cast<s32>(c.length)) {
            if (c.fifo_level >= 4) capture_flush(c, memory);
            if (c.cnt & 4) {
                c.cnt &= 0x7F;
                return;
            }
            c.pos = 0;
        }
    }
}

SpuOutput Spu::step(SpuMemory& memory) {
    ++steps_;
    s32 left = 0, right = 0, left_out = 0, right_out = 0;
    if (cnt_ & 0x8000) {
        s32 c[4];
        for (int i = 0; i < 4; ++i) c[i] = run_channel(i, memory);
        auto pan_out = [&](const Channel& ch, s32 in) {
            left += static_cast<s32>((static_cast<s64>(in) * (128 - ch.pan)) >> 10);
            right += static_cast<s32>((static_cast<s64>(in) * ch.pan) >> 10);
        };
        pan_out(ch_[0], c[0]);
        pan_out(ch_[2], c[2]);
        if (!(cnt_ & 0x1000)) pan_out(ch_[1], c[1]);
        if (!(cnt_ & 0x2000)) pan_out(ch_[3], c[3]);
        for (int i = 4; i < 16; ++i) pan_out(ch_[static_cast<size_t>(i)], run_channel(i, memory));
        // The capture units: the mixer's left (unit 0) or right (unit 1) sum clipped to 16.8, or, with the source bit, channel 0 / 2 alone (GBATEK "DS Sound Capture").
        for (int u = 0; u < 2; ++u) {
            const Capture& cap = cap_[static_cast<size_t>(u)];
            if (!(cap.cnt & 0x80)) continue;
            s32 v;
            const s32 mixer = u == 0 ? left : right;
            if (cap.cnt & 3) ++hits_.capture_mode_steps;
            if (!quirks_.ignore_capture_modes && (cap.cnt & 2)) {
                const s32 a = c[u * 2] >> 3, b = c[u * 2 + 1] >> 3;   // channel outputs in the mixer's 16.8 units (before panning, which the sum applies at full scale)
                if (cap.cnt & 1) {
                    const s32 sum = a + b;   // addition: 16 bits plus fraction, with the overflow error (the integer part wraps: the low 24 bits, sign-extended)
                    v = static_cast<s32>(static_cast<u32>(sum) << 8) >> 8;
                } else {
                    v = (a < 0 && b < 0) ? -0x800000 : a;   // the both-negative bug
                }
            } else {
                v = std::clamp(mixer, -0x800000, 0x7FFFFF);
            }
            capture_run(u, v, memory, false);
        }
        // The final outputs: the mixers, or channel 1 and / or 3 alone.
        auto direct = [&](int ch_index, bool left_side) {
            const s32 pan = left_side ? 128 - ch_[static_cast<size_t>(ch_index)].pan : ch_[static_cast<size_t>(ch_index)].pan;
            return static_cast<s32>((static_cast<s64>(c[ch_index]) * pan) >> 10);
        };
        switch (cnt_ & 0x0300) {
            case 0x0000: left_out = left; break;
            case 0x0100: left_out = direct(1, true); break;
            case 0x0200: left_out = direct(3, true); break;
            default: left_out = direct(1, true) + direct(3, true); break;
        }
        switch (cnt_ & 0x0C00) {
            case 0x0000: right_out = right; break;
            case 0x0400: right_out = direct(1, false); break;
            case 0x0800: right_out = direct(3, false); break;
            default: right_out = direct(1, false) + direct(3, false); break;
        }
    }
    // Master volume, then to the 10-bit DAC around the bias; the speakers clip at 0 and 3FFh.
    left_out = static_cast<s32>((static_cast<s64>(left_out) * master_) >> 7) >> 8;
    right_out = static_cast<s32>((static_cast<s64>(right_out) * master_) >> 7) >> 8;
    SpuOutput o;
    if (power_) {
        o.left = static_cast<u16>(std::clamp<s32>((left_out >> 6) + bias_, 0, 0x3FF));
        o.right = static_cast<u16>(std::clamp<s32>((right_out >> 6) + bias_, 0, 0x3FF));
    }
    return o;
}

}  // namespace ndogs
