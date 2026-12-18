#pragma once
// The mixer's output kept in memory and written as a WAV (`run --audio-wav`, the `audio` command): headless runs render the sound normally and stay muted; this is how it is heard and measured offline.

#include <filesystem>
#include <vector>

#include "common/json.h"
#include "system/audio_sink.h"

namespace ndogs {

// One mixer step's 10-bit pair as a signed 16-bit sample: the DAC's middle (200h) is zero, one step of the 10 bits is 64.
constexpr s16 audio_sample_from_10bit(u16 v) { return static_cast<s16>((static_cast<int>(v) - 0x200) * 64); }

class WavSink final : public AudioSink {
public:
    explicit WavSink(u64 reserve_steps = 0) { samples_.reserve(reserve_steps * 2); }
    void push(u16 left, u16 right) override {
        samples_.push_back(audio_sample_from_10bit(left));
        samples_.push_back(audio_sample_from_10bit(right));
    }
    void idle(u64 steps, u16 left, u16 right) override {
        const s16 l = audio_sample_from_10bit(left), r = audio_sample_from_10bit(right);
        for (u64 i = 0; i < steps; ++i) samples_.push_back(l), samples_.push_back(r);
    }
    const std::vector<s16>& samples() const { return samples_; }

private:
    std::vector<s16> samples_;   // interleaved left, right
};

// The mixer's sample rate: 33,513,982 / 1024 Hz (the header says 32728, the whole number).
constexpr u32 kWavRate = 32728;
void write_wav(const std::filesystem::path& file, const std::vector<s16>& interleaved, u32 channels, u32 rate);
// Reads a 16-bit PCM WAV (mono or stereo, any rate) into mono floats in -1..1 and its rate; false when it is another format.
bool read_wav_mono(const std::filesystem::path& file, std::vector<float>& samples, u32& rate);
bool read_wav_stereo(const std::filesystem::path& file, std::vector<s16>& interleaved, u32& rate);
// What the sound was: per-second levels, clipping, silence, the first sound and the dominant frequencies, as JSON (the `audio` command and `run --audio-wav`).
void audio_analyse(const std::vector<s16>& interleaved, JsonWriter& json, double rate = 33513982.0 / 1024, bool dac = true);

}  // namespace ndogs
