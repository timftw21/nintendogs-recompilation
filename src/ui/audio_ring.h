#pragma once
// The lock-free ring between the emulation thread and the sound device's callback (ui/audio_output.h), without SDL so that `selftest` can stall either side: when playing starts, how the latency is
// held, and what happens when a side stops.
//
// The emulation thread calls `write`; everything else belongs to the consumer (the device's callback, or the main thread while the callback cannot run).

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

#include "common/bytes.h"

namespace ndogs {

class AudioRing {
public:
    static constexpr u32 kFrames = 1u << 14;        // about half a second
    static constexpr float kMaxRatioStep = 0.005f;  // +-0.5 %
    static constexpr u32 kStallFrames = 1309;       // 40 ms at 32,728 Hz

    void set_target(u32 frames) { target_ = frames; }
    u32 target() const { return target_; }

    void write(u32 packed) {
        const u64 w = write_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) >= kFrames) {
            dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        ring_[w & (kFrames - 1)] = packed;
        write_.store(w + 1, std::memory_order_release);
        pushed.fetch_add(1, std::memory_order_relaxed);
    }

    // Empties the ring; the next frames play once it holds the target again.
    void restart() {
        read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
        prefilling_ = true;
        last_frame_ = 0;
    }
    void reset_ratio() { ratio_ = 1.0f; }

    // Starts a callback. True when ratio() changed: the stream's frequency ratio has to follow.
    bool begin(bool paused) {
        silent_ = paused;
        underran_ = false;
        end_ = write_.load(std::memory_order_acquire);
        u64 r = read_.load(std::memory_order_relaxed);
        u32 fill = static_cast<u32>(end_ - r);
        if (paused || (prefilling_ && fill < target_)) {
            silent_ = true;
            return false;
        }
        // This far above the target only a stall gets: the machine caught up after one in a burst, or the device stopped taking sound for a while. The steering would need up to a minute and a half
        // to take it back, with every sound that much behind the picture, so the oldest frames go.
        if (fill > target_ + kStallFrames) {
            const u32 late = fill - target_;
            read_.store(r += late, std::memory_order_release);
            fill = target_;
            fill_ema_ = static_cast<float>(fill);
            stalls.fetch_add(1, std::memory_order_relaxed);
            stall_frames.fetch_add(late, std::memory_order_relaxed);
        }
        if (prefilling_) {
            prefilling_ = false;
            fill_ema_ = static_cast<float>(fill);
        }
        fill_sum.store(fill_sum.load(std::memory_order_relaxed) + fill, std::memory_order_relaxed);
        fill_samples.fetch_add(1, std::memory_order_relaxed);
        if (fill > fill_max.load(std::memory_order_relaxed)) fill_max.store(fill, std::memory_order_relaxed);
        // Steer the ratio: a ring fuller than the target means the stream is draining it too slowly (play a little faster), emptier the opposite.
        fill_ema_ += (static_cast<float>(fill) - fill_ema_) * 0.05f;
        const float err = (fill_ema_ - static_cast<float>(target_)) / (0.5f * static_cast<float>(target_));
        const float want = 1.0f + kMaxRatioStep * std::clamp(err, -1.0f, 1.0f);
        if (std::fabs(want - ratio_) <= 0.0002f) return false;
        ratio_ = want;
        ratio_changes.fetch_add(1, std::memory_order_relaxed);
        if (ratio_ < ratio_min.load(std::memory_order_relaxed)) ratio_min.store(ratio_, std::memory_order_relaxed);
        if (ratio_ > ratio_max.load(std::memory_order_relaxed)) ratio_max.store(ratio_, std::memory_order_relaxed);
        return true;
    }
    float ratio() const { return ratio_; }

    // The callback's next frames: the ring's, silence while paused or filling, or the last frame again once the ring has run dry.
    void read(u32* out, u32 frames) {
        if (silent_) {
            std::fill_n(out, frames, 0u);
            return;
        }
        u64 r = read_.load(std::memory_order_relaxed);
        for (u32 i = 0; i < frames; ++i) {
            if (r < end_) {
                last_frame_ = ring_[r & (kFrames - 1)];
                ++r;
            } else {
                underran_ = true;
                underrun_frames.fetch_add(1, std::memory_order_relaxed);
            }
            out[i] = last_frame_;
        }
        read_.store(r, std::memory_order_release);
        played.fetch_add(frames, std::memory_order_relaxed);
    }

    // Ends a callback: after an underrun, start again from the target fill instead of stuttering along the empty ring.
    void end() {
        if (!underran_) return;
        underrun_events.fetch_add(1, std::memory_order_relaxed);
        refills.fetch_add(1, std::memory_order_relaxed);
        prefilling_ = true;
        last_frame_ = 0;
    }

    // Statistics (written by one thread each, read at the end).
    std::atomic<u64> pushed{0}, dropped{0}, played{0}, underrun_events{0}, underrun_frames{0}, refills{0}, stalls{0}, stall_frames{0}, ratio_changes{0}, fill_samples{0};
    std::atomic<double> fill_sum{0};
    std::atomic<float> ratio_min{1.0f}, ratio_max{1.0f};
    std::atomic<u32> fill_max{0};

private:
    std::vector<u32> ring_ = std::vector<u32>(kFrames);
    std::atomic<u64> write_{0}, read_{0};
    // The consumer's own state.
    u32 target_ = 1963;
    u64 end_ = 0;              // the frames written when the callback began
    u32 last_frame_ = 0;       // the last frame played (an underrun holds it)
    bool prefilling_ = true;   // silence until the ring has reached the target
    bool silent_ = true, underran_ = false;
    float ratio_ = 1.0f, fill_ema_ = 0;
};

}  // namespace ndogs
