#pragma once
// nintendogs-tool audio: offline sound. Renders a run's audio (and the microphone the game read), analyses a WAV, and makes the synthetic clips the microphone scenarios use.

#include "common/json.h"
#include "install/install.h"
#include "system/run.h"

namespace ndogs {

struct AudioOptions {
    std::string make_clip;        // --make-clip FILE: a deterministic synthetic clip
    std::string kind = "a";       // --kind a|b|c|tone|noise|blow: a and b are two different spoken-like words (formant synthesis), c a third; tone a sine at --hz; noise white noise; blow shaped noise
    double seconds = 0;           // --seconds: tone, noise and blow lengths (default 1)
    double hz = 440;              // --hz
    double level = 0;             // --level: the peak as a fraction of full scale (default per kind)
    u64 seed = 1;                 // --seed
    std::string analyse;          // --analyse FILE.wav: levels, peaks, frequencies, as JSON
    std::string out;              // --out: the rendered audio WAV (default data/local/audio/render.wav)
    bool mic = false;             // --mic: also write what the game read from the microphone (the rendered WAV with .mic.wav)
};

int command_audio(const InstallPaths& paths, const AudioOptions& options, const RunOptions& run_options, JsonWriter& result);

}  // namespace ndogs
