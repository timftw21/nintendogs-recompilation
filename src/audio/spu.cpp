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
constexpr u32 kAddressMask = 0x07FFFFFC;

bool valid_access(u32 address, int width) {
    return address >= 0x04000400 && address < 0x04000520 && (width == 1 || width == 2 || width == 4) && !(address & (static_cast<u32>(width) - 1));
}

u32 width_mask(int width) { return width == 4 ? 0xFFFFFFFFu : width == 2 ? 0xFFFFu : 0xFFu; }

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
    power_ = true;
    steps_ = 0;
    hits_ = {};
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
        // A restart can arrive during the final sample, before end_channel has latched Hold.
        if (c.running && (old & 0x8000) && !quirks_.ignore_hold) {
            c.held = c.sample;
            c.ended_hold = true;
        }
        c.key_on = true;
    } else if (!(c.cnt & kBusy) && (old & kBusy)) {
        c.key_on = c.running = c.hold_start = c.ended_hold = false;
        c.sample = 0;
    }
    // Volume and pan writes after the automatic busy clear must leave the last period and Hold intact.
    if (!(c.cnt & 0x8000)) {
        if (c.ended_hold || c.hold_start) c.sample = 0;
        c.ended_hold = c.hold_start = false;
    }
}

bool Spu::idle() const {
    if (!(cnt_ & 0x8000)) return true;
    for (const Channel& c : ch_)
        if (c.running || c.key_on || (c.ended_hold && c.held != 0)) return false;
    return !((cap_[0].cnt | cap_[1].cnt) & 0x80);
}

SpuOutput Spu::idle_output() const {
    return power_ ? SpuOutput{bias_, bias_} : SpuOutput{};
}

u32 Spu::read(u32 address, int width) const {
    if (!valid_access(address, width)) return 0;
    const auto narrow = [&](u32 word) { return (word >> ((address & 3) * 8)) & width_mask(width); };
    if (address < 0x04000500) {
        if ((address & 15) < 4) return narrow(ch_[(address >> 4) & 15].cnt);
        return 0;   // source, timer, loop start and length are write-only
    }
    switch (address & ~3u) {
        case 0x04000500: return narrow(cnt_);
        case 0x04000504: return narrow(bias_);
        case 0x04000508: return narrow(cap_[0].cnt | (cap_[1].cnt << 8));
        case 0x04000510: return narrow(cap_[0].dst);
        case 0x04000518: return narrow(cap_[1].dst);
        default: return 0;
    }
}

void Spu::write(u32 address, int width, u32 value) {
    if (!valid_access(address, width)) return;
    const u32 shift = (address & 3) * 8;
    const u32 mask = width_mask(width) << shift;
    const auto merge = [&](u32 old) { return (old & ~mask) | ((value << shift) & mask); };
    if (address < 0x04000500) {
        const int index = static_cast<int>((address >> 4) & 15);
        Channel& c = ch_[static_cast<size_t>(index)];
        switch (address & 12) {
            case 0: set_channel_cnt(index, merge(c.cnt)); break;
            case 4: c.sad = merge(c.sad) & kAddressMask; break;
            case 8: {
                const u32 both = merge(c.timer_reload | ((c.loop_pos >> 2) << 16));
                c.timer_reload = static_cast<u16>(both);
                c.loop_pos = (both >> 16) << 2;
                if (index == 1 || index == 3) cap_[static_cast<size_t>(index / 2)].timer_reload = c.timer_reload;
                break;
            }
            case 12: {
                const u32 words = merge(c.length >> 2);
                if (words & 0x200000) ++hits_.long_lengths;
                c.length = (words & (quirks_.short_length ? 0x1FFFFF : 0x3FFFFF)) << 2;
                break;
            }
        }
        return;
    }
    switch (address & ~3u) {
        case 0x04000500:
            cnt_ = static_cast<u16>(merge(cnt_) & 0xBF7F);
            master_ = static_cast<u8>(cnt_ & 0x7F);
            if (master_ == 127) master_ = 128;
            break;
        case 0x04000504: bias_ = static_cast<u16>(merge(bias_) & 0x3FF); break;
        case 0x04000508: {
            const u32 v = merge(cap_[0].cnt | (cap_[1].cnt << 8));
            for (size_t i = 0; i < 2; ++i) {
                if (!(mask & (0xFFu << (8 * i)))) continue;
                Capture& c = cap_[i];
                u8 val = static_cast<u8>((v >> (8 * i)) & 0x8F);
                if ((val & 0x80) && !(c.cnt & 0x80)) {
                    c.timer = c.timer_reload;
                    c.pos = 0;
                    c.fifo_read = c.fifo_write = c.fifo_off = c.fifo_level = 0;
                }
                if (!(val & 0x80)) val &= 0xFE;
                c.cnt = val;
            }
            break;
        }
        case 0x04000510:
        case 0x04000518: {
            Capture& c = cap_[(address >> 3) & 1];
            c.dst = merge(c.dst) & kAddressMask;
            break;
        }
        case 0x04000514:
        case 0x0400051C: {
            Capture& c = cap_[(address >> 3) & 1];
            c.length_words = static_cast<u16>(merge(c.length_words));
            break;
        }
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
    // In manual mode the DMA runs through the 27-bit address space until software stops it.
    const u32 repeat = (c.cnt >> 27) & 3;
    u32 burst = 16;
    if (repeat) {
        const u32 total = c.loop_pos + c.length;
        if (c.fifo_off >= total) {
            if (!(repeat & 1) || !c.length) return;
            c.fifo_off = c.loop_pos;
        }
        burst = std::min(burst, total - c.fifo_off);
    }
    for (u32 i = 0; i < burst; i += 4) {
        const u32 address = (c.sad + c.fifo_off) & kAddressMask;
        c.fifo[c.fifo_write] = address < 0x4000 ? 0 : memory.read32(address);   // no ARM7 BIOS access
        c.fifo_off += 4;
        c.fifo_write = (c.fifo_write + 1) & 7;
    }
    c.fifo_level += burst;
}

template <class T>
T Spu::fifo_read(Channel& c, SpuMemory& memory) {
    if (c.fifo_level < sizeof(T)) {
        buffer(c, memory);
        if (c.fifo_level < sizeof(T)) return 0;
    }
    // Changing sample width while running can leave a read straddling the end of the ring.
    const auto* bytes = reinterpret_cast<const u8*>(c.fifo);
    T ret;
    if (c.fifo_read + sizeof(T) <= sizeof(c.fifo)) {
        std::memcpy(&ret, bytes + c.fifo_read, sizeof(T));
    } else {
        for (size_t i = 0; i < sizeof(T); ++i) reinterpret_cast<u8*>(&ret)[i] = bytes[(c.fifo_read + i) & 0x1F];
    }
    c.fifo_read = (c.fifo_read + sizeof(T)) & 0x1F;
    c.fifo_level -= sizeof(T);
    if (c.fifo_level <= 16) buffer(c, memory);
    return ret;
}

void Spu::start_channel(Channel& c, SpuMemory& memory) {
    const u32 format = (c.cnt >> 29) & 3;
    const bool was_held = c.ended_hold;
    c.timer = c.timer_reload;
    c.pos = format == 3 ? -1 : -3;
    c.noise = 0x7FFF;
    c.adpcm_val = c.adpcm_index = c.adpcm_val_loop = c.adpcm_index_loop = c.adpcm_byte = 0;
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

void Spu::next_sample(Channel& c, int type, SpuMemory& memory) {
    const u32 repeat = (c.cnt >> 27) & 3;
    const bool one_shot = repeat == 2;
    if (type < 3) {
        ++c.pos;
        if (c.hold_start) {
            c.sample = 0;
            c.hold_start = false;
        }
        if (c.pos < 0) return;
    }
    switch (type) {
        case 0:   // PCM8
        case 1: { // PCM16
            const u32 samples = (c.loop_pos + c.length) >> type;
            if (c.pos >= samples) {
                if (repeat & 1) c.pos = c.loop_pos >> type;
                else if (one_shot) {
                    end_channel(c);
                    return;
                }
            }
            c.sample = type == 0 ? static_cast<s16>(fifo_read<s8>(c, memory) * 256) : fifo_read<s16>(c, memory);
            if (one_shot && !quirks_.late_busy_clear && c.pos + 1 == samples) c.cnt &= ~kBusy;
            break;
        }
        case 2: {   // IMA-ADPCM
            if (c.pos < 8) {
                if (c.pos == 0) {
                    const u32 header = fifo_read<u32>(c, memory);
                    c.adpcm_val = static_cast<s16>(header & 0xFFFF);
                    c.adpcm_index = static_cast<s32>((header >> 16) & 0x7F);
                    if (c.adpcm_index > 88) {
                        ++hits_.reserved_adpcm_indices;
                        if (quirks_.clamp_adpcm_header) c.adpcm_index = 88;
                    }
                    c.adpcm_val_loop = c.adpcm_val;
                    c.adpcm_index_loop = c.adpcm_index;
                }
                break;
            }
            const s32 total = static_cast<s32>(c.loop_pos + c.length);
            if (repeat && (c.pos >> 1) >= total) {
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
                const u32 step = c.adpcm_index <= 88 ? kAdpcmStepTable[c.adpcm_index] : 0;   // reserved header indices 89..127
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
            c.pos = (c.pos + 1) & 7;
            c.sample = kPsgDutyTable[(c.cnt >> 24) & 7][c.pos];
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
}

s32 Spu::run_channel(int index, SpuMemory& memory) {
    Channel& c = ch_[static_cast<size_t>(index)];
    const u32 format = (c.cnt >> 29) & 3;
    if (!(c.cnt & kBusy) && !c.running) return c.ended_hold ? (static_cast<s32>(c.held) << c.volume_shift) * c.volume : 0;
    int type;
    if (format == 3 && (c.cnt & kBusy)) {
        if (index >= 14) type = 4;
        else if (index >= 8) type = 3;
        else return 0;   // PSG and noise exist on channels 8-15 only
    } else {
        type = static_cast<int>(format);
    }
    if ((c.cnt & kBusy) && type < 3 && (c.cnt & (3u << 27)) && c.length + c.loop_pos < 16) return 0;   // short loop/one-shot stays busy and silent
    if (c.key_on) {
        start_channel(c, memory);
        c.key_on = false;
    }
    if (!c.running) return 0;
    c.timer += kStepTicks;
    while (c.timer >> 16) {
        c.timer = c.timer_reload + (c.timer - 0x10000);
        if (!(c.cnt & kBusy)) end_channel(c);   // finish the last sample even if the next block has been programmed
        else next_sample(c, type, memory);
        if (!c.running) break;
    }
    s32 val = c.sample;
    val <<= c.volume_shift;
    val *= c.volume;
    return val;
}

void Spu::capture_flush(Capture& c, SpuMemory& memory) {
    while (c.fifo_level >= 4) {
        if (c.fifo_off >= c.length_bytes()) c.fifo_off = 0;
        memory.write32((c.dst + c.fifo_off) & kAddressMask, c.fifo[c.fifo_read]);
        c.fifo_read = (c.fifo_read + 1) & 3;
        c.fifo_level -= 4;
        c.fifo_off += 4;
    }
}

void Spu::capture_push(Capture& c, u8 value, SpuMemory& memory) {
    // PCM8 to PCM16 can switch at any byte, including the last byte of the FIFO or destination.
    reinterpret_cast<u8*>(c.fifo)[c.fifo_write] = value;
    c.fifo_write = (c.fifo_write + 1) & 0xF;
    ++c.fifo_level;
    ++c.pos;
    const bool end = static_cast<u32>(c.pos) >= c.length_bytes();
    if (c.fifo_level == sizeof(c.fifo) || end) capture_flush(c, memory);
    if (end) {
        if (c.cnt & 4) c.cnt &= 0x7E;   // addition requires an active capture
        else c.pos = 0;
        c.fifo_off = 0;
    }
}

void Spu::capture_run(int unit, s32 v168, SpuMemory& memory) {
    Capture& c = cap_[static_cast<size_t>(unit)];
    c.timer += kStepTicks;
    const bool eight = (c.cnt & 8) != 0;
    while (c.timer >> 16) {
        c.timer = c.timer_reload + (c.timer - 0x10000);
        if (v168 < 0 && (v168 & (eight ? 0x8000 : 0x80))) ++hits_.capture_rounding;
        const s32 sample = drop_fraction(v168, eight ? 16 : 8, quirks_.floor_capture);
        capture_push(c, static_cast<u8>(sample), memory);
        if (!eight && (c.cnt & 0x80)) capture_push(c, static_cast<u8>(sample >> 8), memory);
        if (!(c.cnt & 0x80)) break;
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
        // Addition feeds both mixers before the even channel's pan. The odd channel's
        // separate DAC path and the capture unit's unpanned input still use the original values.
        for (size_t u = 0; u < 2; ++u) {
            const size_t a = 2 * u, b = a + 1;
            const bool mix_b = !(cnt_ & (0x1000u << u));
            if (!quirks_.ignore_capture_modes && (cap_[u].cnt & 0x81) == 0x81) {
                const bool enabled = (ch_[a].cnt & kBusy) || ch_[a].running || ch_[a].ended_hold;
                pan_out(ch_[a], c[a] + (enabled && mix_b ? c[b] : 0));
            } else {
                pan_out(ch_[a], c[a]);
                if (mix_b) pan_out(ch_[b], c[b]);
            }
        }
        for (int i = 4; i < 16; ++i) pan_out(ch_[static_cast<size_t>(i)], run_channel(i, memory));
        // The capture units: the mixer's left (unit 0) or right (unit 1) sum clipped to 16.8, or, with the source bit, channel 0 / 2 alone (GBATEK "DS Sound Capture").
        for (int u = 0; u < 2; ++u) {
            const Capture& cap = cap_[static_cast<size_t>(u)];
            if (!(cap.cnt & 0x80)) continue;
            s32 v;
            const s32 mixer = u == 0 ? left : right;
            if (cap.cnt & 3) ++hits_.capture_mode_steps;
            if (!quirks_.ignore_capture_modes && (cap.cnt & 2)) {
                const s32 a = c[u * 2], b = c[u * 2 + 1];   // 16.11, before pan
                if (cap.cnt & 1) {
                    const s32 sum = (a + b) >> 3;   // add at full precision, then wrap to signed 16.8
                    v = static_cast<s32>(static_cast<u32>(sum) << 8) >> 8;
                } else {
                    v = (a < 0 && b < 0) ? -0x800000 : (a >> 3);   // the both-negative bug
                }
            } else {
                v = std::clamp(mixer, -0x800000, 0x7FFFFF);
            }
            capture_run(u, v, memory);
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
