#pragma once
// The DS sound hardware (DESIGN.txt sections 3 and 5, GBATEK "DS Sound"): 16 channels, the mixer, the two capture units and the 10-bit output. Pure: no machine, no host calls, so the
// machine (system/sound.cpp), the offline replay (`sound --check`) and the selftests all drive the same code.
//
// The unit of time is the mixer step, 1024 master cycles (32,728.5 Hz). Each step every running channel takes its current sample (no interpolation: the hardware has none), the mixer
// adds them and the output is one 10-bit left and right pair. A channel's timer runs at half the master clock, 512 timer ticks a step; a sample is taken when it overflows.
//
// The default rules follow GBATEK. SpuQuirks selects the corresponding melonDS 1.1 behavior
// for sample-by-sample comparisons (knowledge/references.json hardware_confirmation).

#include <array>

#include "common/bytes.h"

namespace ndogs {

struct SpuQuirks {
    bool floor_capture = false;       // melonDS: a capture takes the floor of the 16.8 mixer value (GBATEK: a negative value whose fraction's MSB is set rounds up)
    bool late_busy_clear = false;     // melonDS: a one-shot channel's busy bit clears one sample period after GBATEK's (the beginning of the last sample)
    bool ignore_hold = false;         // melonDS has no Hold
    bool ignore_capture_modes = false;  // melonDS has no addition mode and no channel-source capture (and none of their bugs)
    bool short_length = false;        // melonDS masks SOUNDxLEN to 21 bits, GBATEK specifies bits 0..21
    bool clamp_adpcm_header = false;  // melonDS clamps reserved initial indices before the first nibble
};

// The sample memory: ARM7 bus word accesses (main RAM, WRAMs). Reads of other places give 0, writes there are dropped (nothing the game does reaches them).
class SpuMemory {
public:
    virtual ~SpuMemory() = default;
    virtual u32 read32(u32 address) = 0;
    virtual void write32(u32 address, u32 value) = 0;
};

struct SpuOutput {
    u16 left = 0x200, right = 0x200;   // 10-bit, 0..3FFh, 200h the middle
};

class Spu {
public:
    explicit Spu(const SpuQuirks& quirks = {}) : quirks_(quirks) { reset(); }
    void reset();

    // Registers 0x04000400-0x0400051F, aligned 1, 2 or 4 bytes, little endian. Reads of write-only registers give 0.
    u32 read(u32 address, int width) const;
    void write(u32 address, int width, u32 value);
    void set_power(bool on) { power_ = on; }   // POWCNT2 bit 0: the speakers

    // One mixer step: advances every running channel and capture unit and returns the output.
    SpuOutput step(SpuMemory& memory);
    // True when a step would change nothing but the step counter (no channel is running or has a pending start, no capture is running): the output is then constant.
    bool idle() const;
    SpuOutput idle_output() const;   // what a step returns while idle

    // The state the machine hashes and the selftests read.
    struct Channel {
        u32 cnt = 0, sad = 0, loop_pos = 0, length = 0;   // loop_pos and length in bytes
        u16 timer_reload = 0;
        u8 volume = 0, volume_shift = 0, pan = 0;         // volume 0..128, shift 0..4 (the divider), pan 0..128
        bool key_on = false, running = false, ended_hold = false, hold_start = false;
        u32 timer = 0;
        s64 pos = 0;   // manual playback continues until stopped, even past a full address-space wrap
        s16 sample = 0, held = 0;
        u16 noise = 0x7FFF;
        s32 adpcm_val = 0, adpcm_index = 0, adpcm_val_loop = 0, adpcm_index_loop = 0;
        u8 adpcm_byte = 0;
        u32 fifo[8] = {};
        u32 fifo_read = 0, fifo_write = 0, fifo_off = 0, fifo_level = 0;
    };
    struct Capture {
        u8 cnt = 0;
        u32 dst = 0;
        u16 length_words = 0;   // keep the written bits for byte writes, even when zero means one word
        u32 length_bytes() const { return length_words ? 4u * length_words : 4u; }
        u16 timer_reload = 0;
        u32 timer = 0;
        s32 pos = 0;
        u32 fifo[4] = {};
        u32 fifo_read = 0, fifo_write = 0, fifo_off = 0, fifo_level = 0;
    };
    const Channel& channel(int i) const { return ch_[static_cast<size_t>(i)]; }
    const Capture& capture(int i) const { return cap_[static_cast<size_t>(i)]; }
    u16 control() const { return cnt_; }
    u16 bias() const { return bias_; }
    u64 steps() const { return steps_; }
    // How often a rule on which GBATEK and melonDS differ applied (whichever rule was selected): the replay check attributes differences to them.
    struct RuleHits {
        u64 capture_rounding = 0;      // capture samples whose value is negative with the fraction's MSB set (GBATEK rounds up, melonDS takes the floor)
        u64 one_shot_ends = 0;         // one-shot sounds that ended (the busy bit clears a sample earlier under GBATEK)
        u64 hold_ends = 0;             // one-shot sounds that ended with Hold set (melonDS ignores Hold)
        u64 capture_mode_steps = 0;    // capture steps with the addition or the channel-source bit set (melonDS has neither)
        u64 long_lengths = 0;
        u64 reserved_adpcm_indices = 0;
    };
    const RuleHits& rule_hits() const { return hits_; }
    bool power() const { return power_; }

private:
    s32 run_channel(int index, SpuMemory& memory);
    void start_channel(Channel& c, SpuMemory& memory);
    void next_sample(Channel& c, int type, SpuMemory& memory);
    void buffer(Channel& c, SpuMemory& memory);
    template <class T>
    T fifo_read(Channel& c, SpuMemory& memory);
    void capture_run(int unit, s32 sample, SpuMemory& memory);
    void capture_flush(Capture& c, SpuMemory& memory);
    void capture_push(Capture& c, u8 value, SpuMemory& memory);
    void set_channel_cnt(int index, u32 value);
    void end_channel(Channel& c);

    SpuQuirks quirks_;
    std::array<Channel, 16> ch_;
    std::array<Capture, 2> cap_;
    u16 cnt_ = 0, bias_ = 0x200;
    u8 master_ = 0;   // 0..128
    bool power_ = true;
    u64 steps_ = 0;
    RuleHits hits_;
};

// The table-driven pieces, exposed for the selftests (GBATEK "DS Sound Notes").
extern const u16 kAdpcmStepTable[89];
extern const s8 kAdpcmIndexTable[8];
extern const s16 kPsgDutyTable[8][8];

}  // namespace ndogs
