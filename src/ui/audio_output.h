#pragma once
// The sound out of the window build (DESIGN.txt section 5): an SDL3 audio stream on its own (SDL's) thread, fed from a lock-free ring the emulation thread fills one mixer step at a time.
//
// The emulation thread (AudioSink::push and idle) only writes into the ring: no allocation, no lock, no SDL call, no logging, and when the ring is full the newest sample is dropped and counted
// rather than waited for. The audio thread's callback (the only place that takes SDL's stream lock, which it is called holding) reads the ring and tops the stream up. SDL3 resamples from the
// mixer's 32,728.5 Hz to the device. The callback also steers the stream's frequency ratio by at most +-0.5 % to hold the ring's fill at the target, which bounds the latency when the emulation
// thread's clock and the device's drift apart; what a stall leaves above that is dropped and counted (ui/audio_ring.h), and so are underruns (the ring running dry). Pausing mutes and empties it;
// resuming starts again from the target fill.

#include <SDL3/SDL.h>

#include <atomic>
#include <memory>
#include <string>

#include "common/json.h"
#include "system/audio_sink.h"
#include "ui/audio_ring.h"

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
    void close();   // and no device that appears opens it again, until the next open
    // Main thread, for every SDL_EVENT_AUDIO_DEVICE_ADDED and _REMOVED: opens the output again when the device it played on went away, when the one the settings name came back, or when there was
    // none to open before (ui/audio_device.h). True when it did so; `why` is then empty, or says why there is no sound now.
    bool device_event(const SDL_AudioDeviceEvent& event, std::string& why);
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
    void release();

    AudioRing ring_;
    SDL_AudioStream* stream_ = nullptr;
    Settings settings_;        // the last open's
    bool wanted_ = false;      // the player wants sound: open was called with it on, and close was not
    std::string device_name_;
    bool opened_ = false;
    double device_buffer_ms_ = 0;
    std::atomic<bool> paused_{false}, active_{false};
    std::atomic<u64> callbacks_{0};
    std::atomic<u32> queued_max_bytes_{0};
    u32 reopens_ = 0;
};

}  // namespace ndogs
