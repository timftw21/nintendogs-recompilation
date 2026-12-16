// Known-answer tests of the sound hardware (audio/spu.cpp) from GBATEK "DS Sound": the volume, panning and master arithmetic, the start delays, the one-shot end, PSG duty, the noise counter,
// IMA-ADPCM, the capture units with their rounding rule, the output selections and the 10-bit clipping. Every expected value is worked out here from the documented formulas, never by running the
// code under test twice.

#include <format>
#include <vector>

#include "common/selftest.h"
#include "audio/spu.h"

namespace ndogs {

namespace {

class TestMemory final : public SpuMemory {
public:
    std::vector<u8> ram = std::vector<u8>(0x10000, 0);   // at 0x02000000
    u32 reads = 0;
    u32 read32(u32 address) override {
        ++reads;
        const u32 at = address - 0x02000000;
        if (at + 4 > ram.size()) return 0;
        u32 v;
        std::memcpy(&v, &ram[at], 4);
        return v;
    }
    void write32(u32 address, u32 value) override {
        const u32 at = address - 0x02000000;
        if (at + 4 <= ram.size()) std::memcpy(&ram[at], &value, 4);
    }
    u32 word(u32 address) const {
        u32 v;
        std::memcpy(&v, &ram[address - 0x02000000], 4);
        return v;
    }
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
        Spu m;   // melonDS clears the busy bit one sample later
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
    // ---- IMA-ADPCM: the header, the 8-sample start delay after the PCM one, the table, the loop's restored state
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
              s.read(0x04000400, 4) == (0x7FFFFFFFu & 0xFF7F837Fu) && s.read(0x04000504, 2) == 0x3FF && s.capture(0).length == 4 && s.read(0x04000404, 4) == 0 && s.read(0x04000408, 2) == 0);
    }
}

}  // namespace ndogs
