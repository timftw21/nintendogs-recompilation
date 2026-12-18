#pragma once
// The sound out of the window build (DESIGN.txt section 5): an SDL3 audio stream on its own (SDL's) thread, fed from a lock-free ring the emulation thread fills one mixer step at a time.
//
// The emulation thread (AudioSink::push and idle) only writes into the ring: no allocation, no lock, no SDL call, no logging, and when the ring is full the newest sample is dropped and counted
// rather than waited for. The audio thread's callback (the only place that takes SDL's stream lock, which it is called holding) reads the ring and tops the stream up. SDL3 resamples from the
// mixer's 32,728.5 Hz to the device. The callback also steers the stream's frequency ratio by at most +-0.5 % to hold the ring's fill at the target, which bounds the latency when the emulation
// thread's clock and the device's drift apart; underruns (the ring running dry) are counted. Pausing mutes and empties it; resuming starts again from the target fill.

#include <SDL3/SDL.h>

#include <atomic>
#include <memory>
#include <vector>

#include "common/json.h"
#include "system/audio_sink.h"

namespace ndogs {

class AudioOutput final : public AudioSink {
public:
    struct Settings {
        bool enabled = true;
        float volume = 1.0f;          // 0..1
        u32 target_latency_ms = 60;   // the ring's fill the callback steers to
        std::string device;           // a part of an output device's name; empty: the default device
    };
    AudioOutput() = default;
    ~AudioOutput() override;
    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    // Opens the playback device (the first whose name holds settings.device, else the default; SDL_INIT_AUDIO must be on). Returns false with `why` set when there is none; the
    // sink then still accepts samples and drops them. The main thread may close and open it again while it is paused (the emulation thread then touches nothing but the pause).
    bool open(const Settings& settings, std::string& why);
    void close();
    bool is_open() const { return active_.load(std::memory_order_acquire); }
    void set_paused(bool paused);   // mutes and empties the ring; unpausing waits for the target fill again
    void set_volume(float volume);
    std::string device_name() const { return device_name_; }

    // AudioSink (the emulation thread).
    void push(u16 left, u16 right) override;
    void idle(u64 steps, u16 left, u16 right) override;
    bool needs_every_step() const override { return true; }

    void report(JsonWriter& json) const;

private:
    static void SDLCALL callback(void* user, SDL_AudioStream* stream, int additional, int total);
    void fill(SDL_AudioStream* stream, int frames_wanted);
    void write_frame(u32 packed);

    static constexpr u32 kRing = 1u << 14;   // frames (about half a second)
    std::vector<u32> ring_ = std::vector<u32>(kRing);
    std::atomic<u64> write_{0}, read_{0};
    SDL_AudioStream* stream_ = nullptr;
    std::string device_name_;
    bool opened_ = false;
    double device_buffer_ms_ = 0;
    u32 target_frames_ = 1966;
    std::atomic<bool> paused_{false}, active_{false};
    bool prefilling_ = true;   // the audio thread's: silence until the ring has reached the target
    u32 last_frame_ = 0;       // the audio thread's: the last frame played (an underrun holds it)
    float ratio_ = 1.0f, fill_ema_ = 0;
    // Statistics (written by one thread each, read at the end).
    std::atomic<u64> pushed_{0}, dropped_{0}, callbacks_{0}, underrun_events_{0}, underrun_frames_{0}, ratio_changes_{0}, played_{0}, prefills_{0};
    std::atomic<float> ratio_min_{1.0f}, ratio_max_{1.0f};
    std::atomic<double> fill_sum_{0};
    std::atomic<u64> fill_samples_{0};
    std::atomic<u32> fill_max_{0}, queued_max_bytes_{0};
};

}  // namespace ndogs
