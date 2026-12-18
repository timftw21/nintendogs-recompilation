#include "system/mic.h"

#include <algorithm>
#include <cmath>

namespace ndogs {

namespace {
// The game needs sustained, irregular high peaks (knowledge/README.md, Bubble Blower).
constexpr double kBlowNoiseRate = 3000.0;   // linearly interpolated noise values per second
constexpr double kBlowAttack = 0.025, kBlowDecay = 0.040;   // seconds

float blow_noise(u32 seed, double seconds, float strength) {
    const double at = seconds * kBlowNoiseRate;
    const u64 i = static_cast<u64>(at);
    const float frac = static_cast<float>(at - static_cast<double>(i));
    const float noise = mic_noise(seed, i) * (1.0f - frac) + mic_noise(seed, i + 1) * frac;
    // Drive the breath into soft saturation. Keep the slopes at the peaks and leave the AUX converter and other sources alone.
    const float x = noise * (8.0f * strength);
    return x / std::sqrt(1.0f + x * x);
}
}  // namespace

float mic_blow_sample(u32 seed, double seconds, double duration) {
    const double envelope = std::min({1.0, seconds / kBlowAttack, (duration - seconds) / kBlowDecay});
    return blow_noise(seed, seconds, kDefaultBlowStrength) * static_cast<float>(std::max(0.0, envelope));
}

float mic_noise(u32 seed, u64 index) {
    u64 x = index * 0x9E3779B97F4A7C15ull + seed * 0xD1B54A32D192ED03ull + 0x1234567ull;
    x ^= x >> 30, x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27, x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return static_cast<float>(static_cast<double>(x >> 11) * (2.0 / 9007199254740992.0) - 1.0);
}

void Mic::play_clip(u64 start_cycle, std::shared_ptr<const MicClip> clip, float gain) {
    if (!clip || !clip->rate) fail("microphone clip has no sample rate");
    Event e;
    e.start = start_cycle;
    e.end = start_cycle + (clip->samples.size() * kCyclesPerSecond + clip->rate - 1) / clip->rate;
    e.clip = std::move(clip);
    e.gain = gain;
    events_.push_back(std::move(e));
}

void Mic::play_blow(u64 start_cycle, u64 duration_cycles, float level) {
    Event e;
    e.start = start_cycle, e.end = start_cycle + duration_cycles, e.gain = level, e.seed = static_cast<u32>(++blow_count_);
    events_.push_back(std::move(e));
}

float Mic::event_value(const Event& e, u64 cycle) const {
    const double seconds = static_cast<double>(cycle - e.start) / static_cast<double>(kCyclesPerSecond);
    if (e.clip) {
        const double at = seconds * e.clip->rate;
        const size_t i = static_cast<size_t>(at);
        if (i >= e.clip->samples.size()) return 0.0f;
        const float frac = static_cast<float>(at - static_cast<double>(i));
        const float a = e.clip->samples[i], b = i + 1 < e.clip->samples.size() ? e.clip->samples[i + 1] : 0.0f;
        return (a + (b - a) * frac) * e.gain;
    }
    const double total = static_cast<double>(e.end - e.start) / static_cast<double>(kCyclesPerSecond);
    return mic_blow_sample(e.seed, seconds, total) * e.gain;
}

// The blow a key holds: started at the first conversion that sees it held, kept while held, and let go over the decay time.
float Mic::held_blow(u64 cycle) {
    const bool held = blow_held_.load(std::memory_order_acquire);
    if (held) {
        if (!blow_on_) blow_on_ = true, blow_start_ = cycle, ++blow_seed_;
        blow_last_ = cycle;
    } else if (blow_on_ && static_cast<double>(cycle - blow_last_) / static_cast<double>(kCyclesPerSecond) > kBlowDecay) {
        blow_on_ = false;
    }
    if (!blow_on_) return 0.0f;
    const double since_start = static_cast<double>(cycle - blow_start_) / static_cast<double>(kCyclesPerSecond);
    const double since_release = held ? 0.0 : static_cast<double>(cycle - blow_last_) / static_cast<double>(kCyclesPerSecond);
    const double envelope = std::min(1.0, since_start / kBlowAttack) * std::max(0.0, 1.0 - since_release / kBlowDecay);
    return blow_noise(blow_seed_, since_start, blow_level_.load(std::memory_order_relaxed)) * static_cast<float>(envelope);
}

float Mic::signal(u64 cycle) {
    if (const int request = pending_clip_.exchange(-1, std::memory_order_acq_rel); request >= 0) {
        std::shared_ptr<const MicClip> clip;
        {
            std::lock_guard lock(bank_lock_);
            if (static_cast<size_t>(request) < bank_.size()) clip = bank_[static_cast<size_t>(request)];
        }
        if (clip) play_clip(cycle, clip, 1.0f);
    }
    float v = source_ ? source_->read(cycle) : 0.0f;
    for (size_t i = 0; i < events_.size();) {
        const Event& e = events_[i];
        if (cycle >= e.end) {   // over: forget it (the machine's time only moves forward)
            events_.erase(events_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (cycle >= e.start) v += event_value(e, cycle);
        ++i;
    }
    return v + held_blow(cycle);
}

u16 Mic::convert(u64 cycle, bool amplifier_on, unsigned gain_step) {
    if (conversions_.fetch_add(1, std::memory_order_relaxed) == 0) first_ = cycle;
    last_.store(cycle, std::memory_order_relaxed);
    float counts = 0.0f;
    const float s = signal(cycle);   // the clock moves through the clips whether or not the amplifier is on
    if (amplifier_on) {
        static const float kGain[4] = {20.0f / 160.0f, 40.0f / 160.0f, 80.0f / 160.0f, 1.0f};
        counts = std::round(s * kGain[gain_step & 3] * 2048.0f);
    } else {
        amp_off_.fetch_add(1, std::memory_order_relaxed);
    }
    const float raw = 2048.0f + counts;
    const u16 value = static_cast<u16>(std::clamp(raw, 0.0f, 4095.0f));
    if (raw < 0.0f || raw > 4095.0f) clipped_.fetch_add(1, std::memory_order_relaxed);
    const float level = std::fabs(static_cast<float>(value) - 2048.0f) / 2048.0f;
    if (level > peak_.load(std::memory_order_relaxed)) peak_.store(level, std::memory_order_relaxed);
    if (keep_ && values_.size() < (1u << 24)) values_.push_back({cycle, value});
    return value;
}

}  // namespace ndogs
