// Known-answer tests of the sound hardware (audio/spu.cpp) from GBATEK "DS Sound": the volume, panning and master arithmetic, the start delays, the one-shot end, PSG duty, the noise counter,
// IMA-ADPCM, the capture units with their rounding rule, the output selections and the 10-bit clipping. Every expected value is worked out here from the documented formulas, never by running the
// code under test twice. After it, the way from the mixer to the host and from the host's microphone to the game, without a device: the sink's level, the output ring, the choice of a device and
// the clips' WAV headers.

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <memory>
#include <vector>

#include "common/file.h"
#include "common/selftest.h"
#include "audio/spu.h"
#include "cpu/arena.h"
#include "system/audio_wav.h"
#include "system/devices.h"
#include "system/machine.h"
#include "system/sound_log.h"
#include "ui/audio_device.h"
#include "ui/audio_ring.h"
#include "ui/mic_capture.h"

namespace ndogs {

namespace {

class TestMemory final : public SpuMemory {
public:
    std::vector<u8> ram = std::vector<u8>(0x10000, 0);   // at 0x02000000
    u32 reads = 0;
    u32 read32(u32 address) override {
        ++reads;
        const u32 at = address - 0x02000000;
        return at <= ram.size() - sizeof(u32) ? load<u32>(ram.data() + at) : 0;
    }
    void write32(u32 address, u32 value) override {
        const u32 at = address - 0x02000000;
        if (at <= ram.size() - sizeof(value)) std::memcpy(&ram[at], &value, sizeof(value));
    }
    u32 word(u32 address) const { return load<u32>(ram, address - 0x02000000); }
};

// A channel set up at address 0x02000000 + 0x1000 * index, one sample per mixer step (timer 0x10000 - 512).
void setup(Spu& s, int channel, u32 cnt, u32 words, u16 reload = 0x10000 - 512, u32 loop_words = 0) {
    const u32 base = 0x04000400 + 16u * static_cast<u32>(channel);
    s.write(base + 4, 4, 0x02000000 + 0x1000u * static_cast<u32>(channel));
    s.write(base + 8, 2, reload);
    s.write(base + 10, 2, loop_words);
    s.write(base + 12, 4, words);
    s.write(base, 4, cnt);
}

constexpr u32 kPcm8 = 0u << 29, kAdpcm = 2u << 29, kPsg = 3u << 29, kOneShot = 2u << 27, kLoop = 1u << 27, kStart = 0x80000000u;
constexpr u32 pan(u32 p) { return p << 16; }

// ---- the level the sink gets while the SDK switches the sound off and on (the lid): SOUNDBIAS goes to 0, the speakers off, on again, SOUNDBIAS back to 200h
void sink_level_selftests(const CheckFn& check) {
    struct Heard final : AudioSink {
        std::vector<u16> left;
        void push(u16 l, u16) override { left.push_back(l); }
        void idle(u64 steps, u16 l, u16) override { left.insert(left.end(), static_cast<size_t>(steps), l); }
        bool needs_every_step() const override { return true; }
    };
    Machine m{MachineOptions{}};
    m.current_cpu = -1;
    auto w = [&](u32 address, u32 width, u32 value) { m.io_write(*m.ctx[1], address, width, value, 0); };
    auto step = [&] {
        m.now += 1024;
        sound_event(m, m.now);
    };
    Heard heard;
    std::vector<SoundLogRecord> log;
    w(0x04000304, 2, 1);
    sound_set_log(m, &log);
    sound_set_sink(m, &heard);
    for (int level = 0x200; level >= 0; level -= 32) w(0x04000504, 2, static_cast<u32>(level)), step();
    w(0x04000304, 2, 0);
    step();
    w(0x04000304, 2, 1);
    for (int level = 0; level <= 0x200; level += 32) step(), w(0x04000504, 2, static_cast<u32>(level));
    step();
    u32 lowest = 0x3FF;
    for (const SoundLogRecord& r : log)
        if (r.kind() == kLogOutput) lowest = std::min(lowest, r.a);
    check("sound: the SOUNDBIAS ramps around the speakers' switch are silent at the sink (every sample 200h), while the DAC level itself goes to 0 in the log",
          heard.left.size() >= 36 && std::ranges::all_of(heard.left, [](u16 v) { return v == 0x200; }) && lowest == 0);
    // 4000h at volume 127, pan 64 and master 127 is 80h above the middle (worked out above), at any bias.
    std::memset(arena_ptr(Cpu::arm7, 0x02000000), 0x40, 0x40);
    w(0x04000504, 2, 0x180);
    w(0x04000500, 2, 0x8000 | 127);
    w(0x04000404, 4, 0x02000000);
    w(0x04000408, 2, 0x10000 - 512);
    w(0x0400040A, 2, 0);
    w(0x0400040C, 4, 4);
    w(0x04000400, 4, kStart | kLoop | kPcm8 | pan(64) | 127);
    for (int i = 0; i < 3; ++i) step();
    check(std::format("sound: with SOUNDBIAS at 180h the DAC gets 200h and the sink 280h, as at the usual bias ({:x}, {:x})", log.back().a, heard.left.back()), log.back().a == 0x200 && heard.left.back() == 0x280);
    sound_set_sink(m, nullptr);
    sound_set_log(m, nullptr);
}

// ---- the output ring: a producer at 32,728 frames a second, a device that takes 10 ms at a time, and a stall of either. Frames are numbered, so the difference of the newest and the last played
// is the latency.
struct RingRun {
    AudioRing ring;
    u32 written = 0, played = 0;
    double owed = 0;
    void produce(int ms) {
        const u32 until = static_cast<u32>(ms * 32.728) + 1;
        while (written < until) ring.write(++written);
    }
    void pull() {
        ring.begin(false);
        owed += 327.28 * ring.ratio();
        std::vector<u32> out(static_cast<size_t>(owed));
        owed -= static_cast<double>(out.size());
        ring.read(out.data(), static_cast<u32>(out.size()));
        ring.end();
        if (out.back()) played = out.back();
    }
    double latency_ms() const { return (written - played) / 32.728; }
};

void ring_selftests(const CheckFn& check) {
    {
        RingRun r;
        r.ring.set_target(1963);   // 60 ms
        for (int ms = 0; ms < 10000; ++ms) {
            if (ms % 17 == 0) r.produce(ms);   // a whole frame at once
            const int beat = ms % 1000;
            if (ms % 10 == 0 && (beat < 500 || beat >= 530)) r.pull();
            if (beat == 530) r.pull(), r.pull(), r.pull();   // a callback 30 ms late, which then takes what it missed
        }
        check(std::format("sound output: bursts of a frame and callbacks up to 30 ms late lose nothing and stay near the 60 ms target ({:.0f} ms)", r.latency_ms()),
              r.ring.stalls == 0 && r.ring.stall_frames == 0 && r.ring.dropped == 0 && r.ring.underrun_events == 0 && r.latency_ms() > 25 && r.latency_ms() < 75);
    }
    for (const bool device : {false, true}) {
        RingRun r;
        r.ring.set_target(1963);
        const int stall = device ? 600 : 200;
        double after = 0;
        for (int ms = 0; ms < 4000; ++ms) {
            const bool stalled = ms >= 2000 && ms < 2000 + stall;
            if (device || !stalled) r.produce(ms);   // after its own stall the machine makes up for it at once
            if (ms % 10 == 0 && !(device && stalled)) r.pull();
            if (ms == 2000 + stall + 200) after = r.latency_ms();
        }
        check(std::format("sound output: {} stops for {} ms; 200 ms later the sound is at the target again ({:.0f} ms), and what was dropped is counted once", device ? "the device" : "the machine", stall, after),
              after > 35 && after < 75 && r.ring.stalls == 1 && r.ring.stall_frames > 3000 && r.ring.underrun_events == (device ? 0u : 1u));
    }
    {
        AudioRing ring;
        ring.set_target(655);
        u32 out[100] = {};
        for (u32 i = 1; i <= 600; ++i) ring.write(i);
        ring.begin(false), ring.read(out, 100), ring.end();
        const bool waits = out[99] == 0;
        for (u32 i = 601; i <= 700; ++i) ring.write(i);
        ring.begin(true), ring.read(out, 100), ring.end();
        const bool silent = out[99] == 0;
        ring.begin(false), ring.read(out, 100), ring.end();
        check("sound output: silence until the ring holds the target and while paused, then the oldest frame first", waits && silent && out[0] == 1 && out[99] == 100);
    }
}

// ---- which device, and when to open it again, against a host whose devices come and go
struct FakeMic final : MicBackend {
    std::vector<std::string>& devices;   // the first is the default
    bool is_open = false;
    int attempts = 0;
    std::string name;
    Deliver sink;
    explicit FakeMic(std::vector<std::string>& d) : devices(d) {}
    bool open(u32, const std::string& wanted, Deliver deliver, std::string& why) override {
        ++attempts;
        int best = wanted.empty() && !devices.empty() ? 1 : 0;
        if (best) name = devices.front();
        else
            for (const std::string& d : devices)
                if (const int match = audio_device_match(d, wanted); match > best) best = match, name = d;
        if (!best) {
            why = "no device";
            return false;
        }
        sink = std::move(deliver);
        return is_open = true;
    }
    void close() override { is_open = false; }
    std::string device_name() const override { return name; }
};

void device_choice_selftests(const CheckFn& check) {
    check("sound device: the exact name is better than one that holds it; without a name nothing is better than the default",
          audio_device_match("Headset (USB)", "Headset") == 1 && audio_device_match("Headset", "Headset") == 2 && audio_device_match("Speakers", "Headset") == 0 && audio_device_match("Speakers", "") == 0);
    auto reopen = [](bool open, const char* wanted, const char* current, bool added, bool in_use, const char* name) { return audio_device_reopen(open, wanted, current, {added, in_use, name}); };
    check("sound output: it is opened again when its device goes away, not when another one does", reopen(true, "Headset", "Headset", false, true, "") && !reopen(true, "Headset", "Headset", false, false, ""));
    check("sound output: it moves back when the chosen device returns, and stays when it plays there already or none was chosen",
          reopen(true, "Headset", "Speakers", true, false, "Headset") && !reopen(true, "Headset", "Speakers", true, false, "Monitor") && !reopen(true, "Headset", "Headset", true, false, "Headset") && !reopen(true, "", "Speakers", true, false, "Headset"));
    check("sound output: started without any device, it opens when one appears", reopen(false, "", "", true, false, "Speakers") && reopen(false, "Headset", "", true, false, "Speakers") && !reopen(false, "", "", false, false, ""));

    std::vector<std::string> devices = {"Webcam", "Headset"};
    auto backend = std::make_unique<FakeMic>(devices);
    FakeMic* fake = backend.get();
    MicCapture mic(std::move(backend));
    MicCapture::Config config;
    config.device = "Headset";
    mic.configure(config);
    u64 conversions = 0;
    double t = 0;
    auto run = [&](bool sampling, int ticks = 1) {
        for (int i = 0; i < ticks; ++i) mic.update(t += 0.016, sampling ? conversions += 133 : conversions, false);
    };
    run(true);
    const bool chosen = fake->is_open && fake->name == "Headset";
    mic.device_changed({false, false, ""});   // the webcam
    run(true);
    const bool kept = fake->is_open && fake->attempts == 1;
    devices.pop_back();
    mic.device_changed({false, true, ""});
    run(true, 5);
    const bool gone = !fake->is_open && !mic.open() && fake->attempts == 2;
    devices.push_back("Headset");
    mic.device_changed({true, false, "Headset"});
    run(true);
    check("microphone device: when the chosen one is pulled out the capture closes, and it is open again in the first update after it returns", chosen && kept && gone && fake->is_open && fake->attempts == 3);
    run(false, 60);   // the game stops sampling
    const int before = fake->attempts;
    mic.device_changed({true, false, "Headset"});
    run(false, 5);
    check("microphone device: a device that appears while nobody listens is not opened", !fake->is_open && fake->attempts == before);
}

// ---- the settings' Microphone page: the meter moves by the rules of play, and the game hears nothing
void mic_page_selftests(const CheckFn& check) {
    std::vector<std::string> devices = {"Webcam"};
    const std::vector<float> voice(3200, 0.5f);
    for (const bool push_to_talk : {false, true}) {
        auto backend = std::make_unique<FakeMic>(devices);
        FakeMic* fake = backend.get();
        MicCapture mic(std::move(backend));
        MicCapture::Config config;
        config.push_to_talk = push_to_talk;
        mic.configure(config);
        u64 conversions = 0;
        double t = 0;
        auto tick = [&](bool held, bool page) { mic.update(t += 0.016, conversions += 133, held, true, page); };   // the overlay is open: the game gets no input
        mic.set_game_muted(true);
        tick(true, false);
        const bool other_page = !fake->is_open;
        tick(false, true);
        const bool shown = fake->is_open == !push_to_talk && mic.indicator() == (push_to_talk ? 2 : 1);
        tick(true, true);
        const bool held = fake->is_open && mic.indicator() == 1;
        if (held) fake->sink(voice.data(), voice.size());
        const bool heard = mic.meter() == 0.5f && mic.read(1000) == 0.0f && mic.read(2000000) == 0.0f;
        tick(false, true);
        const bool released = fake->is_open == !push_to_talk;
        tick(false, false);
        check(std::format("microphone page: with push-to-talk {} the device is open {}, the meter moves, the game reads silence, and leaving the page closes it", push_to_talk ? "on" : "off", push_to_talk ? "only while the key is held" : "while the page is shown"),
              other_page && shown && held && heard && released && !fake->is_open);
    }
}

// ---- 16-bit PCM under both of its WAV headers
void wav_header_selftests(const CheckFn& check) {
    auto file = [](u16 tag, u8 sub_format) {
        std::vector<u8> b;
        auto put = [&](auto v) { b.insert(b.end(), reinterpret_cast<const u8*>(&v), reinterpret_cast<const u8*>(&v) + sizeof v); };
        auto text = [&](std::string_view s) { b.insert(b.end(), s.begin(), s.end()); };
        const bool extensible = tag == 0xFFFE;
        const s16 pcm[4] = {1000, 3000, -8000, -8000};   // two stereo frames
        text("RIFF"), put(static_cast<u32>(4 + 8 + (extensible ? 40 : 16) + 8 + sizeof pcm)), text("WAVEfmt "), put(static_cast<u32>(extensible ? 40 : 16));
        put(tag), put(u16{2}), put(u32{96000}), put(u32{384000}), put(u16{4}), put(u16{16});
        if (extensible) {
            put(u16{22}), put(u16{16}), put(u32{3}), b.push_back(sub_format);
            for (const u8 v : {0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71}) b.push_back(v);
        }
        text("data"), put(static_cast<u32>(sizeof pcm));
        for (const s16 v : pcm) put(v);
        return b;
    };
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "ndogs_selftest_header.wav";
    auto reads = [&](u16 tag, u8 sub_format) {
        write_file(path, file(tag, sub_format));
        std::vector<float> samples;
        u32 rate = 0;
        return read_wav_mono(path, samples, rate) && rate == 96000 && samples == std::vector<float>{2000 / 32768.0f, -8000 / 32768.0f};
    };
    const bool plain = reads(1, 0), extensible = reads(0xFFFE, 1), floats = reads(0xFFFE, 3);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    check("WAV: 16-bit PCM is read under the plain and the extensible header, and an extensible header of another format is refused", plain && extensible && !floats);
}

}  // namespace

void spu_selftests(const CheckFn& check) {
    // ---- volume, panning and master (GBATEK: data*vol/128, then pan, then master/128/64, around the bias 200h)
    {
        Spu s;
        TestMemory mem;
        std::fill(mem.ram.begin() + 0x0000, mem.ram.begin() + 0x0100, 0x40);   // PCM8 0x40 = 4000h
        s.write(0x04000500, 2, 0x8000 | 127);   // master volume 127 (= 128), enabled
        setup(s, 0, kStart | kOneShot | kPcm8 | pan(64) | 127, 16);
        SpuOutput o[4];
        for (SpuOutput& x : o) x = s.step(mem);
        check(std::format("sound: PCM8 sample 40h (4000h) at volume 127, pan 64, master 127 comes out 200h + 4000h * 64/128 / 64 = 280h, after a start delay of 3 samples ({:x} {:x} {:x} {:x})", o[0].left, o[1].left, o[2].left, o[3].left),
              o[0].left == 0x200 && o[1].left == 0x200 && o[2].left == 0x280 && o[3].left == 0x280 && o[2].right == 0x280);
    }
    {
        Spu s;
        TestMemory mem;
        std::fill(mem.ram.begin(), mem.ram.begin() + 0x100, 0x40);
        s.write(0x04000500, 2, 0x8000 | 127);
        // divider 2 (divide by 4), volume 64 (half), pan 0 (all left): 4000h / 4 / 2 = 800h; master: 800h / 64 = 20h
        setup(s, 0, kStart | kOneShot | kPcm8 | pan(0) | (2u << 8) | 64, 16);
        SpuOutput o{};
        for (int i = 0; i < 3; ++i) o = s.step(mem);
        check(std::format("sound: divider 2 (divide by 4), volume 64 and pan 0 put 4000h/4/2 = 800h on the left, 20h after the master: left {:x}, right {:x}", o.left, o.right), o.left == 0x200 + 0x20 && o.right == 0x200);
    }
    {
        Spu s;
        TestMemory mem;
        std::fill(mem.ram.begin(), mem.ram.begin() + 0x100, 0x40);
        s.write(0x04000500, 2, 0x8000 | 63);   // master 63: half of 126
        setup(s, 0, kStart | kOneShot | kPcm8 | pan(127) | 127, 16);   // pan 127 is 128: all right
        SpuOutput o{};
        for (int i = 0; i < 3; ++i) o = s.step(mem);
        check(std::format("sound: pan 127 is 128 (all right), master 63 is 63/128: 4000h * 63/128 / 64 = 7Eh ({:x} {:x})", o.left, o.right), o.left == 0x200 && o.right == 0x200 + 0x7E);
    }
    // ---- the 10-bit speakers clip at 0 and 3FFh; the bias and the master enable
    {
        Spu s;
        TestMemory mem;
        std::fill(mem.ram.begin(), mem.ram.end(), 0x7F);
        s.write(0x04000500, 2, 0x8000 | 127);
        for (int c = 0; c < 16; ++c) setup(s, c, kStart | kOneShot | kPcm8 | pan(0) | 127, 16);
        SpuOutput o{};
        for (int i = 0; i < 4; ++i) o = s.step(mem);
        check("sound: sixteen full-scale channels clip at 3FFh on the left and leave the right at the bias", o.left == 0x3FF && o.right == 0x200);
        Spu n;
        std::fill(mem.ram.begin(), mem.ram.end(), 0x80);
        n.write(0x04000500, 2, 0x8000 | 127);
        for (int c = 0; c < 16; ++c) setup(n, c, kStart | kOneShot | kPcm8 | pan(0) | 127, 16);
        for (int i = 0; i < 4; ++i) o = n.step(mem);
        check("sound: sixteen full-scale negative channels clip at 0", o.left == 0);
        Spu off;
        off.write(0x04000504, 2, 0x155);
        off.write(0x04000500, 2, 127);   // master volume but not enabled
        o = off.step(mem);
        check("sound: with the master enable off the output is the bias alone (SOUNDBIAS stays active): 155h", o.left == 0x155 && o.right == 0x155 && off.idle());
    }
    // ---- one-shot: the busy bit clears at the beginning of the last sample, and the sound is over one sample later
    {
        Spu s;
        TestMemory mem;
        for (u32 i = 0; i < 16; ++i) mem.ram[i] = static_cast<u8>(i + 1);
        s.write(0x04000500, 2, 0x8000 | 127);
        setup(s, 0, kStart | kOneShot | kPcm8 | 127, 4);   // 16 samples
        int busy_clear_step = 0, over_step = 0;
        for (int i = 1; i <= 25; ++i) {
            s.step(mem);
            if (!busy_clear_step && !(s.read(0x04000400, 4) & kStart)) busy_clear_step = i;
            if (!over_step && !s.channel(0).running) over_step = i;
        }
        check(std::format("sound: a 16-sample one-shot starts after 3 samples, its busy bit clears at the beginning of the 16th sample (step {}) and the sound is over one sample later (step {})", busy_clear_step, over_step), busy_clear_step == 3 + 15 && over_step == 3 + 16);
        SpuQuirks q;
        q.late_busy_clear = true;
        Spu late(q);
        late.write(0x04000500, 2, 0x8000 | 127);
        setup(late, 0, kStart | kOneShot | kPcm8 | 127, 4);
        int late_step = 0;
        for (int i = 1; i <= 25; ++i) {
            late.step(mem);
            if (!late_step && !(late.read(0x04000400, 4) & kStart)) late_step = i;
        }
        check("sound: with melonDS's rule the busy bit clears when the sound is over (one sample after GBATEK's)", late_step == 3 + 16);
    }
    {
        Spu s;
        TestMemory mem;
        s.write(0x04000500, 2, 0x8000 | 127);
        setup(s, 0, kStart | kOneShot | kPcm8 | 127, 3);   // PNT + LEN under four words: nothing plays and the busy bit stays
        for (int i = 0; i < 40; ++i) s.step(mem);
        check("sound: a channel with fewer than four words stays busy and silent (GBATEK)", (s.read(0x04000400, 4) & kStart) && s.channel(0).sample == 0);
    }
    // ---- loop: the sound plays PNT once, then LEN forever
    {
        Spu s;
        TestMemory mem;
        for (u32 i = 0; i < 32; ++i) mem.ram[i] = static_cast<u8>(i < 16 ? 1 : 2);   // PNT = 4 words of 1, LEN = 4 words of 2
        s.write(0x04000500, 2, 0x8000 | 127);
        setup(s, 0, kStart | kLoop | kPcm8 | 127, 4, 0x10000 - 512, 4);
        std::vector<s16> seen;
        for (int i = 0; i < 3 + 16 + 20; ++i) {
            s.step(mem);
            seen.push_back(s.channel(0).sample);
        }
        bool ok = seen[2] == 0x100 && seen[2 + 15] == 0x100 && seen[2 + 16] == 0x200 && seen[2 + 16 + 15] == 0x200 && seen[2 + 16 + 16] == 0x200 && (s.read(0x04000400, 4) & kStart);
        check("sound: loop-infinite plays the PNT part once (1s), then the LEN part again and again (2s), and stays busy", ok);
    }
    // ---- PSG duty and the noise counter
    {
        Spu s;
        TestMemory mem;
        s.write(0x04000500, 2, 0x8000 | 127);
        setup(s, 8, kStart | kPsg | (3u << 24) | pan(64) | 127, 0);   // duty 3: 50%
        std::vector<u16> out;
        for (int i = 0; i < 16; ++i) out.push_back(s.step(mem).left);
        const u16 lo = 0x200 - 0x100, hi = 0x200 + 0xFF;
        bool ok = true;
        for (int i = 0; i < 16; ++i) ok = ok && out[i] == ((i & 7) < 4 ? lo : hi);
        check(std::format("sound: PSG duty 3 is four LOW then four HIGH samples, starting LOW, at +-7FFFh ({:x} {:x} ... {:x} {:x})", out[0], out[4], out[8], out[12]), ok);
        Spu z;
        setup(z, 8, kStart | kPsg | (7u << 24) | pan(64) | 127, 0);
        z.write(0x04000500, 2, 0x8000 | 127);
        bool all_low = true;
        for (int i = 0; i < 16; ++i) all_low = all_low && z.step(mem).left == lo;
        check("sound: PSG duty 7 is 0%: always LOW", all_low);
    }
    {
        Spu s;
        TestMemory mem;
        s.write(0x04000500, 2, 0x8000 | 127);
        setup(s, 14, kStart | kPsg | pan(64) | 127, 0);
        // the counter, worked out here: starts at 7FFFh; each sample shifts right and, when the bit shifted out was set, outputs LOW and XORs 6000h
        u16 x = 0x7FFF;
        bool ok = true;
        std::vector<u16> got;
        for (int i = 0; i < 64; ++i) {
            const bool carry = x & 1;
            x >>= 1;
            if (carry) x ^= 0x6000;
            const u16 expected = carry ? 0x200 - 0x100 : 0x200 + 0xFF;
            const u16 o = s.step(mem).left;
            got.push_back(o);
            ok = ok && o == expected;
        }
        check(std::format("sound: noise channels run the 15-bit counter from 7FFFh (X = X >> 1, carry: LOW and XOR 6000h): 64 samples ({:x} {:x} {:x})", got[0], got[1], got[2]), ok);
    }
    // ---- IMA-ADPCM: the header, the 8-sample start delay after the PCM one and the table
    {
        Spu s;
        TestMemory mem;
        // header: PCM16 0, index 20 (step 50 = 32h); data nibbles 7, 0, 8, F
        const u32 header = 0u | (20u << 16);
        std::memcpy(&mem.ram[0], &header, 4);
        mem.ram[4] = 0x07;   // nibbles 7 then 0
        mem.ram[5] = 0xF8;   // nibbles 8 then F
        mem.ram[6] = mem.ram[7] = 0;
        for (u32 i = 8; i < 16; ++i) mem.ram[i] = 0;
        s.write(0x04000500, 2, 0x8000 | 127);
        setup(s, 0, kStart | kOneShot | kAdpcm | 127, 4);
        std::vector<s16> v;
        for (int i = 0; i < 3 + 8 + 4; ++i) {
            s.step(mem);
            v.push_back(s.channel(0).sample);
        }
        // by hand (the step table of GBATEK): index 20 is step 50: nibble 7: diff = 6 + 12 + 25 + 50 = 93, value 93, index 20 + 8 = 28 (step 107)
        //   nibble 0: diff = 107>>3 = 13, value 106, index 27 (step 97); nibble 8 (negative, no magnitude bits): diff = 97>>3 = 12, value 94, index 26 (step 88)
        //   nibble F (negative, 7): diff = 11 + 22 + 44 + 88 = 165, value -71
        const s16 want[4] = {93, 106, 94, -71};
        check(std::format("sound: IMA-ADPCM: header value and index, then 93, 106, 94, -71 by the table (got {} {} {} {}); the first data sample comes 11 samples after the start", v[10], v[11], v[12], v[13]),
              v[10] == want[0] && v[11] == want[1] && v[12] == want[2] && v[13] == want[3] && v[9] == 0);
    }
    // ---- the capture units: a constant channel captured as PCM16 and as PCM8, and the rounding rule
    {
        Spu s;
        TestMemory mem;
        std::fill(mem.ram.begin(), mem.ram.begin() + 0x100, 0x40);
        s.write(0x04000500, 2, 0x8000 | 127);
        setup(s, 0, kStart | kLoop | kPcm8 | pan(64) | 127, 4);
        for (int i = 0; i < 3; ++i) s.step(mem);   // the channel is now producing 4000h
        s.write(0x04000408 + 16, 2, 0x10000 - 512);   // the timer of channel 1 is capture 0's timer
        s.write(0x04000510, 4, 0x02002000);
        s.write(0x04000514, 4, 4);   // four words: eight PCM16 samples
        s.write(0x04000508, 1, 0x80 | 0x04);   // start, one-shot, PCM16, the mixer as the source
        for (int i = 0; i < 9; ++i) s.step(mem);
        check(std::format("sound: capture 0 of the left mixer as PCM16 writes 2000h (4000h at pan 64) in 16 bytes at DAD, then stops: {:08x} {:08x}", mem.word(0x02002000), mem.word(0x0200200C)),
              mem.word(0x02002000) == 0x20002000 && mem.word(0x0200200C) == 0x20002000 && !(s.read(0x04000508, 1) & 0x80) && mem.word(0x02002010) == 0);
        Spu p;
        TestMemory m2;
        std::fill(m2.ram.begin(), m2.ram.begin() + 0x100, 0x40);
        p.write(0x04000500, 2, 0x8000 | 127);
        setup(p, 0, kStart | kLoop | kPcm8 | pan(64) | 127, 4);
        for (int i = 0; i < 3; ++i) p.step(m2);
        p.write(0x04000408 + 16, 2, 0x10000 - 512);
        p.write(0x04000510, 4, 0x02002000);
        p.write(0x04000514, 4, 1);   // one word: four PCM8 samples
        p.write(0x04000508, 1, 0x80 | 0x04 | 0x08);   // PCM8
        for (int i = 0; i < 6; ++i) p.step(m2);
        check(std::format("sound: capture as PCM8 divides the 16-bit value by 100h: 2000h becomes 20h ({:08x})", m2.word(0x02002000)), m2.word(0x02002000) == 0x20202020);
    }
    {
        // A mixer value with a fraction: PCM8 FFh (-100h), volume 5, pan 100: -256 * 16 * 5 = -20480; left = -20480 * 28 >> 10 = -560 = -2.1875 in 16.8. GBATEK: a negative value whose fraction's MSB
        // is set rounds up (-2); melonDS takes the floor (-3).
        for (int mode = 0; mode < 2; ++mode) {
            SpuQuirks q;
            q.floor_capture = mode == 1;
            Spu s(q);
            TestMemory mem;
            std::fill(mem.ram.begin(), mem.ram.begin() + 0x100, 0xFF);
            s.write(0x04000500, 2, 0x8000 | 127);
            setup(s, 0, kStart | kLoop | kPcm8 | pan(100) | 5, 4);
            for (int i = 0; i < 3; ++i) s.step(mem);
            s.write(0x04000408 + 16, 2, 0x10000 - 512);
            s.write(0x04000510, 4, 0x02002000);
            s.write(0x04000514, 4, 1);
            s.write(0x04000508, 1, 0x80 | 0x04);
            for (int i = 0; i < 4; ++i) s.step(mem);
            const u32 w = mem.word(0x02002000);
            check(std::format("sound: capture rounding of -2.1875: {} (got {:08x})", mode == 0 ? "GBATEK rounds the negative value up to -2" : "melonDS's floor gives -3", w), w == (mode == 0 ? 0xFFFEFFFEu : 0xFFFDFFFDu));
        }
    }
    // ---- the output selections of SOUNDCNT and the mixer mutes of channels 1 and 3
    {
        TestMemory mem;
        std::fill(mem.ram.begin(), mem.ram.end(), 0x40);
        auto run = [&](u16 control) {
            Spu s;
            s.write(0x04000500, 2, control);
            setup(s, 1, kStart | kOneShot | kPcm8 | pan(0) | 127, 16);   // channel 1 only, all left
            SpuOutput o{};
            for (int i = 0; i < 3; ++i) o = s.step(mem);
            return o;
        };
        const u16 enable = 0x8000 | 127;
        check("sound: channel 1 reaches the left mixer, and SOUNDCNT bit 12 mutes it there", run(enable).left == 0x200 + 0x100 && run(enable | 0x1000).left == 0x200);
        check("sound: SOUNDCNT bits 8-9 = 1 send channel 1 alone to the left output (even when it is muted from the mixer)", run(enable | 0x1000 | 0x0100).left == 0x200 + 0x100);
        check("sound: SOUNDCNT bits 10-11 = 1 send channel 1 alone to the right output (its pan is 0, so nothing)", run(enable | 0x0400).right == 0x200);
    }
    // ---- registers: write-only ones read 0, SOUNDxCNT keeps its writable bits, SOUNDBIAS 10 bits, the capture length 0 is one word
    {
        Spu s;
        s.write(0x04000400, 4, 0x7FFFFFFFu);
        s.write(0x04000504, 2, 0xFFFF);
        s.write(0x04000514, 4, 0);
        check("sound: SOUNDxCNT keeps bits 0-6, 8-9, 15, 16-22 and 24-31 (FF7F837Fh), SOUNDBIAS 10 bits, SNDCAPxLEN 0 is 1 word, source and timer read 0",
              s.read(0x04000400, 4) == (0x7FFFFFFFu & 0xFF7F837Fu) && s.read(0x04000504, 2) == 0x3FF && s.capture(0).length_bytes() == 4 && s.read(0x04000404, 4) == 0 && s.read(0x04000408, 2) == 0);
    }
    sink_level_selftests(check);
    ring_selftests(check);
    device_choice_selftests(check);
    mic_page_selftests(check);
    wav_header_selftests(check);
}

}  // namespace ndogs
