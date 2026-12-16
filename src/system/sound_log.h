#pragma once
// The sound log (`run --sound-log file`, DESIGN.txt section 5): everything that reaches the SPU in a run and everything it produced, so that the mixer can be replayed elsewhere and its output
// compared sample for sample (`nintendogs-tool sound --check`, tools/melonds-frames --spu-replay). Records are in the order they happened; steps are mixer steps (the step k fires at master
// cycle k * 1024; a register write at cycle t happens before step t / 1024 + 1).
//
//   write   a register write: `a` the address, `b` the value, `width` its width in bytes
//   read    a word the mixer read from the ARM7 bus during `step` (the sample data, as the machine had it)
//   capwr   a word a capture unit wrote during `step`
//   power   POWCNT2 bit 0 (the speakers) changed: `b` the new value
//   output  the step's 10-bit left (`a`) and right (`b`) output
//   access  an ARM7 store to a sound register as the program made it (address, width, value), before the machine merged it into the register: what the sequencer comparison reads (the replay ignores it)

#include <filesystem>
#include <vector>

#include "system/audio_sink.h"

namespace ndogs {

struct SoundLogRecord {
    u32 kind_width = 0;   // kind in the low byte, width in the next
    u32 step = 0;
    u32 a = 0, b = 0;
    u8 kind() const { return static_cast<u8>(kind_width & 0xFF); }
    u8 width() const { return static_cast<u8>((kind_width >> 8) & 0xFF); }
};
enum SoundLogKind : u8 { kLogWrite = 0, kLogRead = 1, kLogCaptureWrite = 2, kLogPower = 3, kLogOutput = 4, kLogAccess = 5 };

struct SoundLog final : AudioSink {
    std::vector<SoundLogRecord> records;
    void push(u16, u16) override {}   // the machine logs outputs itself (it knows the step index)
    void idle(u64, u16, u16) override {}
    bool needs_every_step() const override { return true; }   // every step is stepped, so every step has an output record
};

// flags bit 0: the run (or scenario) used melonDS's rules (SpuQuirks) instead of GBATEK's, so that its capture words are the ones melonDS's SPU must reproduce.
constexpr u32 kSoundLogMelonRules = 1;
void write_sound_log(const std::filesystem::path& file, const std::vector<SoundLogRecord>& records, u32 flags = 0);
std::vector<SoundLogRecord> read_sound_log(const std::filesystem::path& file, u32* flags = nullptr);

}  // namespace ndogs
