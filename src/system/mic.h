#pragma once
// The microphone as the machine sees it (DESIGN.txt section 15): a signal at virtual time, converted by the touch controller's AUX channel (GBATEK, DS Touch Screen Controller: channel 6, 12 bits,
// 0..FFFh) after the power-management chip's amplifier (GBATEK, DS Power Management Device: register 2 bit 0 enables it, register 3 bits 0-1 pick the gain 20, 40, 80 or 160).
//
// The signal is the sum of a live source (the window build's recording stream, placed on the virtual clock with a fixed delay by ui/mic_capture.h), clips and blows a script plays at a virtual
// time, and the clips and the blow the player's keys ask for. Silence is mid-scale (800h). The scale is fixed so that the amplifier at its highest gain (160) passes the host's full scale to the
// converter's full scale (800h counts either way), the same as melonDS does with its host input; a lower gain passes proportionally less (gain / 160), and the converter clips at 0 and FFFh as the
// hardware does. Everything runs on the emulation thread except the atomics the window's indicator, meter and keys use.

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include "common/bytes.h"

namespace ndogs {

struct MicClip {
    std::vector<float> samples;   // mono, -1..1
    u32 rate = 16000;
};

// A live signal placed on the virtual clock by its owner: called on the emulation thread, at the cycle of each conversion.
struct MicSource {
    virtual ~MicSource() = default;
    virtual float read(u64 cycle) = 0;
};

inline constexpr float kDefaultBlowStrength = 0.5f;

// A timed blow at the default strength, including its attack and decay. Scripts and generated WAVs scale this by their output level.
float mic_blow_sample(u32 seed, double seconds, double duration);

class Mic {
public:
    static constexpr u64 kCyclesPerSecond = 33513982;

    void set_source(MicSource* source) { source_ = source; }
    // Scripted sounds, at virtual times (the emulation thread).
    void play_clip(u64 start_cycle, std::shared_ptr<const MicClip> clip, float gain);
    // Shaped noise (low-pass, like breath on a microphone): a rate-limited random signal with a short attack and decay. `level` is a fraction of the host's full scale.
    void play_blow(u64 start_cycle, u64 duration_cycles, float level);

    // The player's keys (any thread): the clips are loaded before the machine runs; a request plays one from the next conversion on; the blow lasts as long as it is held.
    // Any thread: the overlay binds clips while the game runs (the lock is taken only when a clip is played).
    void set_clip_bank(std::vector<std::shared_ptr<const MicClip>> bank) {
        std::lock_guard lock(bank_lock_);
        bank_ = std::move(bank);
    }
    void request_clip(int index) { pending_clip_.store(index, std::memory_order_release); }
    void set_blow_held(bool held) { blow_held_.store(held, std::memory_order_release); }
    // The live control sets breath strength before soft saturation. Script levels scale the finished sound.
    void set_blow_level(float level) { blow_level_.store(level, std::memory_order_relaxed); }

    // The host-side signal at a cycle (before the DS's amplifier), -1..1.
    float signal(u64 cycle);
    // The AUX conversion (12 bits) at a cycle; the amplifier state as the power-management chip holds it. Counts the conversion.
    u16 convert(u64 cycle, bool amplifier_on, unsigned gain_step);

    // Observation.
    void keep_values(bool on) { keep_ = on; }
    struct Reading {
        u64 cycle;
        u16 value;
    };
    const std::vector<Reading>& readings() const { return values_; }   // every value the game read, with the virtual time of its conversion (keep_values)
    u64 conversions() const { return conversions_.load(std::memory_order_relaxed); }   // any thread: the window watches it to see whether the game samples
    u64 first_conversion_cycle() const { return first_; }
    u64 last_conversion_cycle() const { return last_.load(std::memory_order_relaxed); }
    // True while the game is sampling: a conversion within `window` cycles before `now` (the machine's clock).
    bool sampling(u64 now, u64 window = kCyclesPerSecond / 4) const {
        const u64 last = last_.load(std::memory_order_relaxed);
        return conversions() != 0 && now >= last && now - last <= window;
    }
    float peak_since_last_poll() { return peak_.exchange(0.0f, std::memory_order_relaxed); }   // the meter: the largest |counts - 800h| / 800h since the last call
    u64 clipped_conversions() const { return clipped_.load(std::memory_order_relaxed); }
    u64 amplifier_off_conversions() const { return amp_off_.load(std::memory_order_relaxed); }

private:
    struct Event {
        u64 start = 0, end = 0;
        std::shared_ptr<const MicClip> clip;   // null: a blow
        float gain = 1.0f;
        u32 seed = 0;
    };
    float event_value(const Event& e, u64 cycle) const;
    float held_blow(u64 cycle);

    MicSource* source_ = nullptr;
    std::vector<Event> events_;
    std::mutex bank_lock_;
    std::vector<std::shared_ptr<const MicClip>> bank_;
    std::atomic<int> pending_clip_{-1};
    std::atomic<bool> blow_held_{false};
    std::atomic<float> blow_level_{kDefaultBlowStrength};
    bool blow_on_ = false;
    u64 blow_start_ = 0, blow_last_ = 0;
    u32 blow_seed_ = 1000;
    bool keep_ = false;
    std::vector<Reading> values_;
    u64 first_ = 0, blow_count_ = 0;
    std::atomic<u64> conversions_{0}, clipped_{0}, amp_off_{0}, last_{0};
    std::atomic<float> peak_{0.0f};
};

// A deterministic hash to [-1, 1] (the blow's noise and the clip generator share it).
float mic_noise(u32 seed, u64 index);

}  // namespace ndogs
