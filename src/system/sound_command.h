#pragma once
// nintendogs-tool sound --check: the mixer replayed from a sound log (system/sound_log.h), sample for sample.

#include "common/json.h"
#include "install/install.h"

namespace ndogs {

struct SoundOptions {
    bool check = false;
    u64 frames = 0;           // --frames n: the sequencer comparison covers the first n frames only (a stretch where the two emulators are in the same game state)
    u32 scenario_steps = 0;   // --scenario n: write a log of n mixer steps of a randomised scenario (every channel format, loops, one-shots, PSG, noise, both capture units with every mode, holds, restarts) to --log, recorded by running our mixer on random sample memory
    u64 seed = 1;             // --seed
    bool melonds_rules = false;   // --melonds-rules: a scenario is recorded with melonDS's rules (so that its capture words can be checked against melonDS's)
    std::string log;      // --log: the sound log of a run (default data/local/sound/ours.log)
    std::string theirs;   // --theirs: melonDS's outputs for the same log, one u32 a step (left | right << 16, 10-bit), written by tools/melonds-frames --spu-replay
    std::string their_writes;   // --their-writes: the register writes melonDS's SPU received in its own run of the game (tools/melonds-frames --spu-writes)
};

int command_sound(const InstallPaths& paths, const SoundOptions& options, JsonWriter& result);

}  // namespace ndogs
