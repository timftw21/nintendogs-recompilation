// The sound device on the machine (DESIGN.txt sections 3 and 5): the registers on the ARM7's bus, the mixer stepped on the virtual clock, the sample memory the SPU reads and the capture units
// write, and the audio sink. The hardware itself is audio/spu.cpp.

#include <algorithm>
#include <bit>
#ifdef _WIN32
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

#include "cpu/arena.h"
#include "system/devices.h"
#include "system/sound_log.h"

namespace ndogs {

namespace {

constexpr u32 kMixerCycles = 1024;  // the master clock / 32,728.5 Hz

SoundState& S(Machine& m) { return *m.snd; }

// The ARM7 bus as the sound DMA sees it: main RAM, the WRAMs, VRAM and the empty slot are mapped (their views exist for the whole zone); anything else reads as 0 and swallows writes.
bool reachable(u32 address) { return (address >= 0x02000000 && address < 0x04000000) || (address >= 0x06000000 && address < 0x07000000) || (address >= 0x08000000 && address < 0x0B000000); }

class MachineMemory final : public SpuMemory {
public:
    explicit MachineMemory(Machine& m) : m_(m) {}
    u32 read32(u32 address) override {
        ++S(m_).reads;
        u32 v = 0;
        if (reachable(address)) std::memcpy(&v, arena_ptr(Cpu::arm7, address & ~3u), 4);
        if (S(m_).log) S(m_).log->push_back({kLogRead, S(m_).step_index, address, v});
        return v;
    }
    void write32(u32 address, u32 value) override {
        ++S(m_).writes;
        if (S(m_).log) S(m_).log->push_back({kLogCaptureWrite, S(m_).step_index, address, value});
        if (!reachable(address)) return;
        std::memcpy(arena_ptr(Cpu::arm7, address & ~3u), &value, 4);
    }

private:
    Machine& m_;
};

// Every write the ARM7 makes to the sound registers goes through here: it reaches the SPU and the log.
void spu_write(Machine& m, u32 address, int width, u32 value) {
    SoundState& s = S(m);
    if (s.log) s.log->push_back({kLogWrite | (static_cast<u32>(width) << 8), static_cast<u32>(m.now / kMixerCycles + 1), address, value});
    s.spu.write(address, width, value);
}

// What the sink hears: the signal around the middle, without the level SOUNDBIAS puts it on. The SDK takes that level slowly down to 0 before it switches the speakers off, and up again after it
// switches them on, with the mixer off, so that nothing is heard. As a sample, though, level 0 is full scale and switching off is a jump from there.
constexpr u16 kMiddle = 0x200;
u16 without_bias(const Spu& spu, u16 out) { return spu.power() ? static_cast<u16>(std::clamp(out - spu.bias() + kMiddle, 0, 0x3FF)) : kMiddle; }

void kick(Machine& m) {
    SoundState& s = S(m);
    if (s.mixer_scheduled) return;
    if (s.spu.idle() && !s.log && !(s.sink && s.sink->needs_every_step())) return;
    s.mixer_scheduled = true;
    s.mixer_time = (m.now / kMixerCycles + 1) * kMixerCycles;
    m.schedule(s.mixer_time, EventKind::Sound, 0);
}

}  // namespace

void sound_power_changed(Machine& m) {
    S(m).spu.set_power((m.powcnt2 & 1) != 0);
    kick(m);
}

void sound_channel_control_write(Machine& m, int n, u32 v) {
    SoundState& s = S(m);
    const bool was_busy = s.spu.channel(n).cnt & 0x80000000u;
    spu_write(m, 0x04000400 + 16 * static_cast<u32>(n), 4, v);
    if ((v & 0x80000000u) && !was_busy) ++m.stats.sound_channel_starts;
    kick(m);
}

void sound_event(Machine& m, u64 time) {
    SoundState& s = S(m);
    s.mixer_scheduled = false;
    ++s.steps;
    ++m.stats.sound_steps;
    const u64 index = time / kMixerCycles;
    // The steps since the last one were idle.
    if (s.sink && index > s.next_index) s.sink->idle(index - s.next_index, kMiddle, kMiddle);
    MachineMemory memory(m);
    s.step_index = static_cast<u32>(index);
    const bool power = (m.powcnt2 & 1) != 0;
    if (s.log && power != s.last_power) s.log->push_back({kLogPower, s.step_index, 0, power ? 1u : 0u});
    s.last_power = power;
    s.spu.set_power(power);
    const u64 t0 = m.options.profile ? __rdtsc() : 0;
    const SpuOutput out = s.spu.step(memory);
    if (m.options.profile) m.prof.sound_ticks += __rdtsc() - t0;
    if (!(s.spu.control() & 0x8000)) ++m.stats.sound_steps_master_off;
    s.last_left = out.left, s.last_right = out.right;
    if (s.log) s.log->push_back({kLogOutput, s.step_index, out.left, out.right});
    if (s.sink) s.sink->push(without_bias(s.spu, out.left), without_bias(s.spu, out.right));
    s.next_index = index + 1;
    if (s.spu.idle()) {
        const SpuOutput quiet = s.spu.idle_output();
        s.last_left = quiet.left, s.last_right = quiet.right;
    }
    kick(m);
}

void sound_log_access(Machine& m, u32 address, u32 width, u32 value) {
    S(m).log->push_back({kLogAccess | (width << 8), static_cast<u32>(m.now / kMixerCycles + 1), address, value});
}

void sound_set_log(Machine& m, std::vector<SoundLogRecord>* log) {
    m.snd->log = log;
    m.snd->last_power = true;   // the initial state of the replay SPU
    kick(m);
}

void sound_set_sink(Machine& m, AudioSink* sink) {
    m.snd->sink = sink;
    m.snd->next_index = m.now / kMixerCycles + 1;
    kick(m);
}

// The mixer's steps up to `now` are all accounted: a sink that is about to be read (the end of a run, a pause) calls this.
void sound_flush(Machine& m) {
    SoundState& s = S(m);
    if (!s.sink) return;
    u64 end = m.now / kMixerCycles + 1;
    if (s.mixer_scheduled) end = std::min(end, s.mixer_time / kMixerCycles);
    if (end > s.next_index) {
        s.sink->idle(end - s.next_index, kMiddle, kMiddle);
        s.next_index = end;
    }
}

void register_sound(std::vector<IoReg>& regs) {
    auto add = [&](u32 address, u8 width, const char* name, IoWriteFn write, bool write_only = false) {
        IoReg x;
        x.address = address;
        x.width = width;
        x.cpus = 2;
        x.name = name;
        x.device = "sound";
        x.write = write;
        x.subword = true;
        if (write_only) {
            x.read = [](Machine&, int, u32) -> u32 { return 0; };
            x.write_partial = spu_write;   // only the SPU can merge these with the latched value
        } else {
            x.read = [](Machine& m, int, u32 a) -> u32 { return S(m).spu.read(a, 4); };
        }
        regs.push_back(x);
    };
    auto word = [](Machine& m, int, u32 a, u32 v) { spu_write(m, a, 4, v); };
    auto half = [](Machine& m, int, u32 a, u32 v) { spu_write(m, a, 2, v); };
    for (int n = 0; n < 16; ++n) {
        const u32 b = 0x04000400 + 16 * n;
        add(b, 4, "SOUNDxCNT", [](Machine& m, int, u32 a, u32 v) { sound_channel_control_write(m, static_cast<int>((a - 0x04000400) / 16), v); });
        add(b + 4, 4, "SOUNDxSAD", word, true);
        add(b + 8, 2, "SOUNDxTMR", half, true);
        add(b + 10, 2, "SOUNDxPNT", half, true);
        add(b + 12, 4, "SOUNDxLEN", word, true);
    }
    auto control = [](Machine& m, int, u32 a, u32 v) {
        spu_write(m, a, 4, v);
        kick(m);
    };
    add(0x04000500, 4, "SOUNDCNT", control);
    add(0x04000504, 4, "SOUNDBIAS", control);
    add(0x04000508, 4, "SNDCAPxCNT", [](Machine& m, int, u32 a, u32 v) {
        const u32 starts = v & ~S(m).spu.read(a, 4) & 0x8080;
        m.stats.sound_capture_starts += std::popcount(starts);
        spu_write(m, a, 4, v);
        kick(m);
    });
    for (int i = 0; i < 2; ++i) {
        add(0x04000510 + 8 * i, 4, "SNDCAPxDAD", word);
        add(0x04000514 + 8 * i, 4, "SNDCAPxLEN", word, true);
    }
}

}  // namespace ndogs
