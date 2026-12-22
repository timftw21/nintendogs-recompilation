#include "ui/audio_output.h"

#include <algorithm>

#include "system/audio_wav.h"
#include "ui/audio_device.h"

namespace ndogs {

namespace {
constexpr u32 kRate = 32728;
}  // namespace

AudioOutput::~AudioOutput() { close(); }

bool AudioOutput::open(const Settings& settings, std::string& why) {
    release();
    why.clear();
    settings_ = settings;
    wanted_ = settings.enabled;
    if (!settings_.enabled) {
        why = "sound is off in the settings";
        return false;
    }
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        why = SDL_GetError();
        return false;
    }
    ring_.set_target(std::clamp<u32>(settings_.target_latency_ms, 20, 250) * kRate / 1000);
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = kRate;
    SDL_AudioDeviceID device = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (!settings_.device.empty()) {
        int count = 0, best = 0;
        SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
        for (int i = 0; ids && i < count; ++i)
            if (const char* name = SDL_GetAudioDeviceName(ids[i]))
                if (const int match = audio_device_match(name, settings_.device); match > best) best = match, device = ids[i];
        SDL_free(ids);
    }
    stream_ = SDL_OpenAudioDeviceStream(device, &spec, &AudioOutput::callback, this);
    if (!stream_) {
        why = SDL_GetError();
        return false;
    }
    device_name_.clear();
    device_buffer_ms_ = 0;
    if (!SDL_SetAudioStreamGain(stream_, std::clamp(settings_.volume, 0.0f, 1.0f))) {
        why = SDL_GetError();
        release();
        return false;
    }
    if (const char* name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(stream_))) device_name_ = name;
    {
        SDL_AudioSpec device_spec{};
        int device_frames = 0;
        if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream_), &device_spec, &device_frames) && device_spec.freq > 0) device_buffer_ms_ = static_cast<double>(device_frames) * 1000.0 / device_spec.freq;
    }
    ring_.restart();
    ring_.reset_ratio();
    if (!SDL_ResumeAudioStreamDevice(stream_)) {
        why = SDL_GetError();
        release();
        return false;
    }
    opened_ = true;
    active_.store(true, std::memory_order_release);
    return true;
}

void AudioOutput::close() {
    wanted_ = false;
    release();
}

void AudioOutput::release() {
    active_.store(false, std::memory_order_release);
    if (stream_) {
        SDL_DestroyAudioStream(stream_);   // stops the callback before returning
        stream_ = nullptr;
    }
}

bool AudioOutput::device_event(const SDL_AudioDeviceEvent& event, std::string& why) {
    if (!wanted_ || event.recording || (event.type != SDL_EVENT_AUDIO_DEVICE_ADDED && event.type != SDL_EVENT_AUDIO_DEVICE_REMOVED)) return false;
    AudioDeviceChange change;
    change.added = event.type == SDL_EVENT_AUDIO_DEVICE_ADDED;
    change.in_use = stream_ && event.which == SDL_GetAudioStreamDevice(stream_);
    const char* name = change.added ? SDL_GetAudioDeviceName(event.which) : nullptr;
    change.name = name ? name : "";
    if (!audio_device_reopen(stream_ != nullptr, settings_.device, device_name_, change)) return false;
    const bool paused = paused_.exchange(true, std::memory_order_acq_rel);
    const Settings same = settings_;
    open(same, why);
    ++reopens_;
    paused_.store(paused, std::memory_order_release);
    return true;
}

void AudioOutput::set_volume(float volume) {
    settings_.volume = volume;
    if (stream_) SDL_SetAudioStreamGain(stream_, std::clamp(volume, 0.0f, 1.0f));
}

void AudioOutput::set_paused(bool paused) {
    if (paused_.exchange(paused, std::memory_order_acq_rel) == paused || !paused || !stream_) return;
    // SDL holds this lock around fill(). Discard old samples before the producer resumes.
    if (SDL_LockAudioStream(stream_)) {
        SDL_ClearAudioStream(stream_);
        ring_.restart();
        ring_.refills.fetch_add(1, std::memory_order_relaxed);
        SDL_UnlockAudioStream(stream_);
    }
}

void AudioOutput::push(u16 left, u16 right) {
    if (paused_.load(std::memory_order_acquire) || !is_open()) return;
    const u32 l = static_cast<u16>(audio_sample_from_10bit(left)), r = static_cast<u16>(audio_sample_from_10bit(right));
    ring_.write(l | (r << 16));
}

void AudioOutput::idle(u64 steps, u16 left, u16 right) {
    if (paused_.load(std::memory_order_acquire) || !is_open()) return;
    const u32 l = static_cast<u16>(audio_sample_from_10bit(left)), r = static_cast<u16>(audio_sample_from_10bit(right));
    const u32 packed = l | (r << 16);
    if (steps > AudioRing::kFrames) ring_.dropped.fetch_add(steps - AudioRing::kFrames, std::memory_order_relaxed);
    for (u64 i = 0; i < steps && i < AudioRing::kFrames; ++i) ring_.write(packed);
}

void SDLCALL AudioOutput::callback(void* user, SDL_AudioStream* stream, int additional, int) {
    if (additional <= 0) return;
    static_cast<AudioOutput*>(user)->fill(stream, additional / 4);
}

void AudioOutput::fill(SDL_AudioStream* stream, int frames_wanted) {
    callbacks_.fetch_add(1, std::memory_order_relaxed);
    constexpr int kChunk = 512;
    u32 buffer[kChunk];
    if (ring_.begin(paused_.load(std::memory_order_acquire))) SDL_SetAudioStreamFrequencyRatio(stream, ring_.ratio());
    const int queued = SDL_GetAudioStreamQueued(stream);
    if (queued > 0 && static_cast<u32>(queued) > queued_max_bytes_.load(std::memory_order_relaxed)) queued_max_bytes_.store(static_cast<u32>(queued), std::memory_order_relaxed);
    for (int remaining = frames_wanted; remaining > 0;) {
        const int n = std::min(remaining, kChunk);
        ring_.read(buffer, static_cast<u32>(n));
        SDL_PutAudioStreamData(stream, buffer, n * 4);
        remaining -= n;
    }
    ring_.end();
}

void AudioOutput::report(JsonWriter& j) const {
    const auto ms = [](double frames) { return frames * 1000.0 / kRate; };
    j.key("audio").begin_object();
    j.field("device", device_name_.empty() ? "none" : device_name_).field("opened", opened_).field("reopened_for_a_device_change", reopens_).field("device_buffer_ms", device_buffer_ms_).field("target_latency_ms", ms(ring_.target()));
    j.field("frames_pushed", ring_.pushed.load()).field("frames_dropped_ring_full", ring_.dropped.load()).field("frames_played", ring_.played.load()).field("callbacks", callbacks_.load());
    j.field("underrun_events", ring_.underrun_events.load()).field("underrun_frames", ring_.underrun_frames.load()).field("refills_from_target", ring_.refills.load());
    j.field("stalls_dropped_to_target", ring_.stalls.load()).field("stall_frames_dropped", ring_.stall_frames.load());
    const u64 n = ring_.fill_samples.load();
    j.field("ring_fill_ms_mean", n ? ms(ring_.fill_sum.load() / static_cast<double>(n)) : 0.0).field("ring_fill_ms_max", ms(ring_.fill_max.load()));
    j.field("stream_queued_ms_max", ms(queued_max_bytes_.load() / 4.0));
    j.field("rate_adjustments", ring_.ratio_changes.load()).field("ratio_min", static_cast<double>(ring_.ratio_min.load())).field("ratio_max", static_cast<double>(ring_.ratio_max.load()));
    j.end_object();
}

}  // namespace ndogs
