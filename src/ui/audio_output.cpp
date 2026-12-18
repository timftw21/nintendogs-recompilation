#include "ui/audio_output.h"

#include <algorithm>
#include <cmath>

#include "system/audio_wav.h"

namespace ndogs {

namespace {
constexpr float kMaxRatioStep = 0.005f;   // +-0.5 %
constexpr u32 kRate = 32728;
}  // namespace

AudioOutput::~AudioOutput() { close(); }

bool AudioOutput::open(const Settings& settings, std::string& why) {
    close();
    why.clear();
    if (!settings.enabled) {
        why = "sound is off in the settings";
        return false;
    }
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        why = SDL_GetError();
        return false;
    }
    target_frames_ = std::clamp<u32>(settings.target_latency_ms, 20, 250) * kRate / 1000;
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = kRate;
    SDL_AudioDeviceID device = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (!settings.device.empty()) {
        int count = 0;
        SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
        for (int i = 0; ids && i < count; ++i)
            if (const char* name = SDL_GetAudioDeviceName(ids[i]); name && std::string_view(name).find(settings.device) != std::string_view::npos) {
                if (device == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK || settings.device == name) device = ids[i];
                if (settings.device == name) break;
            }
        SDL_free(ids);
    }
    stream_ = SDL_OpenAudioDeviceStream(device, &spec, &AudioOutput::callback, this);
    if (!stream_) {
        why = SDL_GetError();
        return false;
    }
    device_name_.clear();
    device_buffer_ms_ = 0;
    if (!SDL_SetAudioStreamGain(stream_, std::clamp(settings.volume, 0.0f, 1.0f))) {
        why = SDL_GetError();
        close();
        return false;
    }
    if (const char* name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(stream_))) device_name_ = name;
    {
        SDL_AudioSpec device_spec{};
        int device_frames = 0;
        if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream_), &device_spec, &device_frames) && device_spec.freq > 0) device_buffer_ms_ = static_cast<double>(device_frames) * 1000.0 / device_spec.freq;
    }
    read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
    prefilling_ = true;
    last_frame_ = 0;
    ratio_ = 1.0f;
    fill_ema_ = static_cast<float>(target_frames_);
    if (!SDL_ResumeAudioStreamDevice(stream_)) {
        why = SDL_GetError();
        close();
        return false;
    }
    opened_ = true;
    active_.store(true, std::memory_order_release);
    return true;
}

void AudioOutput::close() {
    active_.store(false, std::memory_order_release);
    if (stream_) {
        SDL_DestroyAudioStream(stream_);   // stops the callback before returning
        stream_ = nullptr;
    }
}

void AudioOutput::set_volume(float volume) {
    if (stream_) SDL_SetAudioStreamGain(stream_, std::clamp(volume, 0.0f, 1.0f));
}

void AudioOutput::set_paused(bool paused) {
    if (paused_.exchange(paused, std::memory_order_acq_rel) == paused || !paused || !stream_) return;
    // SDL holds this lock around fill(). Discard old samples before the producer resumes.
    if (SDL_LockAudioStream(stream_)) {
        SDL_ClearAudioStream(stream_);
        read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
        last_frame_ = 0;
        prefilling_ = true;
        prefills_.fetch_add(1, std::memory_order_relaxed);
        SDL_UnlockAudioStream(stream_);
    }
}

void AudioOutput::write_frame(u32 packed) {
    const u64 w = write_.load(std::memory_order_relaxed);
    if (w - read_.load(std::memory_order_acquire) >= kRing) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    ring_[w & (kRing - 1)] = packed;
    write_.store(w + 1, std::memory_order_release);
    pushed_.fetch_add(1, std::memory_order_relaxed);
}

void AudioOutput::push(u16 left, u16 right) {
    if (paused_.load(std::memory_order_acquire) || !is_open()) return;
    const u32 l = static_cast<u16>(audio_sample_from_10bit(left)), r = static_cast<u16>(audio_sample_from_10bit(right));
    write_frame(l | (r << 16));
}

void AudioOutput::idle(u64 steps, u16 left, u16 right) {
    if (paused_.load(std::memory_order_acquire) || !is_open()) return;
    const u32 l = static_cast<u16>(audio_sample_from_10bit(left)), r = static_cast<u16>(audio_sample_from_10bit(right));
    const u32 packed = l | (r << 16);
    if (steps > kRing) dropped_.fetch_add(steps - kRing, std::memory_order_relaxed);
    for (u64 i = 0; i < steps && i < kRing; ++i) write_frame(packed);
}

void SDLCALL AudioOutput::callback(void* user, SDL_AudioStream* stream, int additional, int) {
    if (additional <= 0) return;
    static_cast<AudioOutput*>(user)->fill(stream, additional / 4);
}

void AudioOutput::fill(SDL_AudioStream* stream, int frames_wanted) {
    callbacks_.fetch_add(1, std::memory_order_relaxed);
    constexpr int kChunk = 512;
    u32 buffer[kChunk];
    const bool paused = paused_.load(std::memory_order_acquire);
    u64 w = write_.load(std::memory_order_acquire), r = read_.load(std::memory_order_relaxed);
    u32 fill = static_cast<u32>(w - r);
    if (prefilling_ && !paused && fill >= target_frames_) prefilling_ = false;
    // Steer the ratio: a ring fuller than the target means the stream is draining it too slowly (play a little faster), emptier the opposite.
    if (!prefilling_ && !paused) {
        fill_ema_ += (static_cast<float>(fill) - fill_ema_) * 0.05f;
        const float err = (fill_ema_ - static_cast<float>(target_frames_)) / (0.5f * static_cast<float>(target_frames_));
        const float want = 1.0f + kMaxRatioStep * std::clamp(err, -1.0f, 1.0f);
        if (std::fabs(want - ratio_) > 0.0002f) {
            ratio_ = want;
            SDL_SetAudioStreamFrequencyRatio(stream, ratio_);
            ratio_changes_.fetch_add(1, std::memory_order_relaxed);
            float lo = ratio_min_.load(std::memory_order_relaxed), hi = ratio_max_.load(std::memory_order_relaxed);
            if (ratio_ < lo) ratio_min_.store(ratio_, std::memory_order_relaxed);
            if (ratio_ > hi) ratio_max_.store(ratio_, std::memory_order_relaxed);
        }
        fill_sum_.store(fill_sum_.load(std::memory_order_relaxed) + fill, std::memory_order_relaxed);
        fill_samples_.fetch_add(1, std::memory_order_relaxed);
        if (fill > fill_max_.load(std::memory_order_relaxed)) fill_max_.store(fill, std::memory_order_relaxed);
        const int queued = SDL_GetAudioStreamQueued(stream);
        if (queued > 0 && static_cast<u32>(queued) > queued_max_bytes_.load(std::memory_order_relaxed)) queued_max_bytes_.store(static_cast<u32>(queued), std::memory_order_relaxed);
    }
    int remaining = frames_wanted;
    bool underran = false;
    while (remaining > 0) {
        const int n = std::min(remaining, kChunk);
        if (paused || prefilling_) {
            for (int i = 0; i < n; ++i) buffer[i] = 0;
        } else {
            for (int i = 0; i < n; ++i) {
                if (r < w) {
                    last_frame_ = ring_[r & (kRing - 1)];
                    ++r;
                } else {
                    underran = true;
                    underrun_frames_.fetch_add(1, std::memory_order_relaxed);
                }
                buffer[i] = last_frame_;
            }
            read_.store(r, std::memory_order_release);
            played_.fetch_add(static_cast<u64>(n), std::memory_order_relaxed);
        }
        SDL_PutAudioStreamData(stream, buffer, n * 4);
        remaining -= n;
    }
    if (underran) {
        underrun_events_.fetch_add(1, std::memory_order_relaxed);
        prefilling_ = true;   // start again from the target fill instead of stuttering along the empty ring
        prefills_.fetch_add(1, std::memory_order_relaxed);
        last_frame_ = 0x00000000u;
    }
}

void AudioOutput::report(JsonWriter& j) const {
    j.key("audio").begin_object();
    j.field("device", device_name_.empty() ? "none" : device_name_).field("opened", opened_).field("device_buffer_ms", device_buffer_ms_).field("target_latency_ms", static_cast<double>(target_frames_) * 1000.0 / kRate);
    j.field("frames_pushed", pushed_.load()).field("frames_dropped_ring_full", dropped_.load()).field("frames_played", played_.load()).field("callbacks", callbacks_.load());
    j.field("underrun_events", underrun_events_.load()).field("underrun_frames", underrun_frames_.load()).field("refills_from_target", prefills_.load());
    const u64 n = fill_samples_.load();
    j.field("ring_fill_ms_mean", n ? fill_sum_.load() / static_cast<double>(n) * 1000.0 / kRate : 0.0).field("ring_fill_ms_max", static_cast<double>(fill_max_.load()) * 1000.0 / kRate);
    j.field("stream_queued_ms_max", static_cast<double>(queued_max_bytes_.load()) / 4.0 * 1000.0 / kRate);
    j.field("rate_adjustments", ratio_changes_.load()).field("ratio_min", static_cast<double>(ratio_min_.load())).field("ratio_max", static_cast<double>(ratio_max_.load()));
    j.end_object();
}

}  // namespace ndogs
