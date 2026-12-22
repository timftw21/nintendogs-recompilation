#pragma once
// The live microphone input of the window build (DESIGN.txt section 15), without SDL: the recording device sits behind `MicBackend`, so that the policy (when the device is open), the signal path
// (gain, noise gate, placement on the virtual clock) and the diagnostics run the same in the tests with a backend that delivers what they say.
//
// Threads. The backend's recording thread calls `deliver`: it only does arithmetic on fixed buffers and atomics, never allocating, locking or logging. The emulation thread calls `read` (the signal
// at a virtual time, 20 ms behind the newest sample, so that the stream never runs dry). The main thread calls `update` (opening and closing the device, which are the only slow things here) and
// reads the diagnostics. Nothing is written to disk but the JSON report: no audio.
//
// Policy. The device is open only while the game samples the microphone (the AUX conversions go on), and in push-to-talk mode only while the key is held as well. It closes `kCloseGraceSeconds`
// after the game stops sampling (a key release closes it at once). The settings' Microphone page takes the game's place while it is shown, so that its meter moves; the game reads silence then
// (set_game_muted). A closed or failed device reads as silence.

#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "common/json.h"
#include "system/mic.h"
#include "ui/audio_device.h"

namespace ndogs {

struct MicBackend {
    using Deliver = std::function<void(const float* samples, size_t count)>;
    virtual ~MicBackend() = default;
    // Opens the recording device (empty `device`: the default; otherwise the first whose name contains it) as mono float at `rate`; samples arrive through `deliver` on the backend's own thread.
    virtual bool open(u32 rate, const std::string& device, Deliver deliver, std::string& why) = 0;
    virtual void close() = 0;
    virtual std::string device_name() const { return {}; }
    virtual u32 device_id() const { return 0; }   // the open device, as the host's "removed" event names it
};

class MicCapture final : public MicSource {
public:
    static constexpr u32 kRate = 16000;
    static constexpr double kCloseGraceSeconds = 0.5;
    static constexpr u32 kDelaySamples = kRate / 50;        // 20 ms
    static constexpr u32 kBlockSamples = kRate / 100;       // the gate decides per 10 ms
    static constexpr u32 kRing = 1u << 15;                  // 2 s

    struct Config {
        bool enabled = true;
        std::string device;
        float gain = 1.0f;          // the input gain, a factor on the host's samples
        float gate = 0.0f;          // the noise gate: blocks whose RMS (after the gain) is below this fraction of full scale read as silence; 0 is off
        bool push_to_talk = false;
        bool diagnostic = false;    // keep the per-second record for the report
    };

    explicit MicCapture(std::unique_ptr<MicBackend> backend);
    ~MicCapture() override;

    void configure(const Config& config);   // main thread; takes effect at once for the gain and the gate, at the next update for the rest
    // Main thread, every loop iteration: `game_conversions` is Mic::conversions() (the game samples while it grows), `host_seconds` a monotonic clock, `paused` that the game gets no input now
    // (paused, the overlay open, the window in the background), `page_shown` that the settings' Microphone page is on the screen of a window in front.
    void update(double host_seconds, u64 game_conversions, bool push_to_talk_held, bool paused = false, bool page_shown = false);
    // Main thread: a recording device appeared or went away (ui/mic_sdl.h passes SDL's events on). The next update opens the device again, if it is wanted then.
    void device_changed(const AudioDeviceChange& change);
    u32 device_id() const { return open() ? backend_->device_id() : 0; }
    bool open() const { return open_.load(std::memory_order_acquire); }
    // For the window's indicator: 0 none, 1 recording, 2 waiting for the push-to-talk key.
    int indicator() const;
    float meter() { return meter_.exchange(0.0f, std::memory_order_relaxed); }   // the largest sample since the last call, after gain and gate

    void deliver(const float* samples, size_t count);   // the backend's thread
    float read(u64 cycle) override;                      // the emulation thread

    // The overlay's clip recorder (main thread): while it records the device is open whatever the game does, and the samples after the input gain (before the gate) are kept,
    // up to kRecordSeconds at kRate. stop_recording returns them.
    static constexpr u32 kRecordSeconds = 4;
    void start_recording();
    std::vector<float> stop_recording();
    bool recording() const { return recording_.load(std::memory_order_relaxed); }
    float recorded_seconds() const { return static_cast<float>(rec_count_.load(std::memory_order_relaxed)) / static_cast<float>(kRate); }
    std::string last_error() const { return open_failed_ ? last_error_ : std::string{}; }
    // While the settings overlay is open the game takes no input: it reads silence even when a clip recording holds the device open.
    void set_game_muted(bool muted) { game_muted_.store(muted, std::memory_order_release); }

    void finish(double host_seconds);                   // closes the device (main thread)
    void report(JsonWriter& json) const;                // main thread, after finish: the diagnostic report

private:
    struct Session {
        double opened_at = 0, closed_at = -1;
        u64 samples_at_open = 0, samples_at_close = 0;
        std::string reason_closed;
    };
    struct Second {
        float peak, rms;   // after the gain and the gate, linear
        u32 gated_blocks;
    };
    void open_device(double host_seconds);
    void close_device(double host_seconds, const char* why);
    static float db(float linear) { return linear > 1e-6f ? 20.0f * std::log10(linear) : -120.0f; }

    std::unique_ptr<MicBackend> backend_;
    Config config_;
    std::atomic<float> gain_{1.0f}, gate_{0.0f};
    std::atomic<bool> open_{false}, game_muted_{false};
    std::atomic<u32> generation_{0};
    bool game_sampling_ = false, page_shown_ = false;
    double last_update_ = 0;
    double last_sampling_seen_ = -1e9;
    u64 last_conversions_ = 0;
    std::string device_name_, last_error_;
    bool open_failed_ = false;
    u32 open_failures_ = 0;
    double next_retry_ = 0;
    // The ring (written by `deliver`, read by `read`).
    std::vector<std::atomic<float>> ring_ = std::vector<std::atomic<float>>(kRing);
    std::atomic<u64> written_{0};
    // `deliver`'s own state.
    float block_[kBlockSamples] = {};
    u32 block_fill_ = 0;
    u32 gate_hold_ = 0;
    double sec_sq_ = 0;
    float sec_peak_ = 0;
    u32 sec_n_ = 0, sec_gated_ = 0;
    std::atomic<u64> delivered_{0}, input_clipped_{0}, blocks_{0}, gated_blocks_{0};
    std::atomic<float> meter_{0.0f};
    std::atomic<bool> recording_{false};
    std::vector<float> rec_ = std::vector<float>(static_cast<size_t>(kRecordSeconds) * kRate, 0.0f);
    std::atomic<u32> rec_count_{0};
    const char* reopen_ = nullptr;   // why the next update closes an open device
    static constexpr size_t kMaxSeconds = 4096;
    std::vector<Second> seconds_ = std::vector<Second>(kMaxSeconds);
    std::atomic<u32> seconds_written_{0};
    std::vector<u32> second_session_ = std::vector<u32>(kMaxSeconds, 0);   // main thread: filled from the generation when read
    // `read`'s own state (the emulation thread).
    bool anchored_ = false;
    u32 anchored_generation_ = 0;
    u64 anchor_cycle_ = 0, resume_at_ = 0;
    double anchor_pos_ = 0;
    std::atomic<u64> underruns_{0}, resyncs_{0}, reads_{0};
    std::vector<Session> sessions_;
};

}  // namespace ndogs
