// The sound hardware's state machine (DESIGN.txt sections 3 and 5, GBATEK "DS Sound"): 16 channels and two capture units on the ARM7. The mixer steps on the
// virtual clock at 32,728.5 Hz (one step per 1024 master cycles); its output is muted, but every channel's visible state is exact: the start/busy flag
// (cleared when a one-shot channel reaches its end), the position, loops, and the capture units, which record the silent mix.

#include "cpu/arena.h"
#include "system/devices.h"

namespace ndogs {

namespace {

constexpr u32 kMixerCycles = 1024;  // the master clock / 32,728.5 Hz

SoundState& S(Machine& m) { return *m.snd; }

u32 samples_per_word(u32 format) { return format == 0 ? 4 : format == 1 ? 2 : format == 2 ? 8 : 0; }

void kick(Machine& m) {
    SoundState& s = S(m);
    if (s.mixer_scheduled) return;
    s.mixer_scheduled = true;
    s.mixer_time = (m.now / kMixerCycles + 1) * kMixerCycles;
    m.schedule(s.mixer_time, EventKind::Sound, 0);
}

bool any_active(const SoundState& s) {
    for (const SoundChannel& c : s.channel)
        if (c.playing) return true;
    return (s.capture_control[0] | s.capture_control[1]) & 0x80;
}

}  // namespace

void sound_channel_control_write(Machine& m, int n, u32 v) {
    SoundState& s = S(m);
    SoundChannel& c = s.channel[n];
    const bool start = (v >> 31) & 1;
    c.control = v;
    if (start && !c.playing) {
        ++m.stats.sound_channel_starts;
        c.playing = true;
        c.position = 0;
        c.accumulated = 0;
        kick(m);
    } else if (!start) {
        c.playing = false;
    }
}

void sound_event(Machine& m, u64) {
    SoundState& s = S(m);
    s.mixer_scheduled = false;
    ++s.steps;
    ++m.stats.sound_steps;
    const bool master = (s.control >> 15) & 1 && (m.powcnt2 & 1);
    if (!master) ++m.stats.sound_steps_master_off;
    if (master) {
        for (SoundChannel& c : s.channel) {
            if (!c.playing) continue;
            const u32 format = (c.control >> 29) & 3;
            const u64 period = static_cast<u64>(0x10000 - c.timer) * 2;  // master cycles per sample: the timer runs at half the master clock
            c.accumulated += kMixerCycles;
            const u64 samples = c.accumulated / period;
            c.accumulated %= period;
            c.position += samples;
            const u32 spw = samples_per_word(format);
            if (!spw) continue;  // PSG and noise play forever
            const u64 end = static_cast<u64>(c.loop_start + c.length) * spw;  // the loop start and the length are in words; the length counts from the loop start
            const u64 loop = static_cast<u64>(c.loop_start) * spw;
            if (c.position < end) continue;
            const u32 repeat = (c.control >> 27) & 3;
            if (repeat == 1 && end > loop) {
                c.position = loop + (c.position - end) % (end - loop);
            } else if (repeat == 2 || end <= loop) {
                c.playing = false;
                c.control &= ~0x80000000u;
            } else {
                c.position = loop + (c.position - end) % (end - loop);
            }
        }
        // The capture units write what the mixer produced (silence): one sample a step into their buffer.
        for (int i = 0; i < 2; ++i) {
            if (!(s.capture_control[i] & 0x80)) continue;
            const bool eight = (s.capture_control[i] >> 3) & 1;
            const u32 unit = eight ? 1 : 2;
            const u32 bytes = static_cast<u32>(s.capture_length[i] ? s.capture_length[i] : 0x10000) * 4;  // the length is in words
            const u32 address = s.capture_destination[i] + static_cast<u32>(s.capture_position[i] % bytes);
            std::memset(arena_ptr(Cpu::arm7, address & ~(unit - 1)), 0, unit);
            s.capture_position[i] += unit;
            if (s.capture_position[i] >= bytes && ((s.capture_control[i] >> 2) & 1)) s.capture_control[i] &= ~0x80;  // one-shot: done
            else if (s.capture_position[i] >= bytes) s.capture_position[i] = 0;
        }
    }
    if (any_active(s)) kick(m);
}

void register_sound(std::vector<IoReg>& regs) {
    auto add = [&](u32 address, u8 width, const char* name, IoReadFn r, IoWriteFn w, bool subword = false) {
        IoReg x;
        x.address = address;
        x.width = width;
        x.cpus = 2;
        x.name = name;
        x.device = "sound";
        x.read = r;
        x.write = w;
        x.subword = subword;
        regs.push_back(x);
    };
    for (int n = 0; n < 16; ++n) {
        const u32 b = 0x04000400 + 16 * n;
        add(b, 4, "SOUNDxCNT", [](Machine& m, int, u32 a) -> u32 { return (S(m).channel[(a - 0x04000400) / 16].control & ~0x80000000u) | (S(m).channel[(a - 0x04000400) / 16].playing ? 0x80000000u : 0); },
            [](Machine& m, int, u32 a, u32 v) { sound_channel_control_write(m, static_cast<int>((a - 0x04000400) / 16), v); }, true);
        add(b + 4, 4, "SOUNDxSAD", nullptr, [](Machine& m, int, u32 a, u32 v) { S(m).channel[(a - 0x04000404) / 16].source = v & 0x07FFFFFC; });
        add(b + 8, 2, "SOUNDxTMR", nullptr, [](Machine& m, int, u32 a, u32 v) { S(m).channel[(a - 0x04000408) / 16].timer = static_cast<u16>(v); });
        add(b + 10, 2, "SOUNDxPNT", nullptr, [](Machine& m, int, u32 a, u32 v) { S(m).channel[(a - 0x0400040A) / 16].loop_start = static_cast<u16>(v); });
        add(b + 12, 4, "SOUNDxLEN", nullptr, [](Machine& m, int, u32 a, u32 v) { S(m).channel[(a - 0x0400040C) / 16].length = v & 0x3FFFFF; });
    }
    add(0x04000500, 2, "SOUNDCNT", [](Machine& m, int, u32) -> u32 { return S(m).control; }, [](Machine& m, int, u32, u32 v) { S(m).control = static_cast<u16>(v & 0xBF7F); kick(m); }, true);
    add(0x04000504, 2, "SOUNDBIAS", [](Machine& m, int, u32) -> u32 { return S(m).bias; }, [](Machine& m, int, u32, u32 v) { S(m).bias = static_cast<u16>(v & 0x3FF); });
    for (int i = 0; i < 2; ++i) {
        add(0x04000508 + i, 1, "SNDCAPxCNT", [](Machine& m, int, u32 a) -> u32 { return S(m).capture_control[a - 0x04000508]; },
            [](Machine& m, int, u32 a, u32 v) {
                const u32 i = a - 0x04000508;
                const bool start = (v & 0x80) && !(S(m).capture_control[i] & 0x80);
                if (start) ++m.stats.sound_capture_starts;
                S(m).capture_control[i] = static_cast<u8>(v & 0x8F);
                if (start) {
                    S(m).capture_position[i] = 0;
                    kick(m);
                }
            });
        add(0x04000510 + 8 * i, 4, "SNDCAPxDAD", nullptr, [](Machine& m, int, u32 a, u32 v) { S(m).capture_destination[(a - 0x04000510) / 8] = v & 0x07FFFFFC; });
        add(0x04000514 + 8 * i, 2, "SNDCAPxLEN", nullptr, [](Machine& m, int, u32 a, u32 v) { S(m).capture_length[(a - 0x04000514) / 8] = static_cast<u16>(v); });
    }
}

}  // namespace ndogs
