#include "ui/mic_capture.h"

#include <algorithm>
#include <cmath>

namespace ndogs {

MicCapture::MicCapture(std::unique_ptr<MicBackend> backend) : backend_(std::move(backend)) { sessions_.reserve(256); }

MicCapture::~MicCapture() { finish(last_update_); }

void MicCapture::configure(const Config& config) {
    if (config.device != config_.device || config.enabled != config_.enabled) {
        reopen_ = "the device was changed in the settings";
        open_failed_ = false;
        next_retry_ = 0;
    }
    config_ = config;
    gain_.store(std::max(0.0f, config.gain), std::memory_order_relaxed);
    gate_.store(std::clamp(config.gate, 0.0f, 1.0f), std::memory_order_relaxed);
}

int MicCapture::indicator() const {
    if (open()) return 1;
    return config_.enabled && config_.push_to_talk && (game_sampling_ || page_shown_) ? 2 : 0;
}

void MicCapture::device_changed(const AudioDeviceChange& change) {
    if (!audio_device_reopen(open(), config_.device, device_name_, change)) return;
    next_retry_ = 0;   // a device that failed to open is tried at once
    if (open()) reopen_ = change.added ? "the device chosen in the settings came back" : "the device was removed";
}

void MicCapture::open_device(double host_seconds) {
    if (!backend_ || host_seconds < next_retry_) return;
    // The previous callback has stopped. A new session must accumulate its own delay.
    written_.store(0, std::memory_order_release);
    const u64 at_open = delivered_.load(std::memory_order_relaxed);
    std::string why;
    if (backend_->open(kRate, config_.device, [this](const float* s, size_t n) { deliver(s, n); }, why)) {
        generation_.fetch_add(1, std::memory_order_release);
        open_failed_ = false;
        device_name_ = backend_->device_name();
        Session s;
        s.opened_at = host_seconds;
        s.samples_at_open = at_open;
        sessions_.push_back(s);
        open_.store(true, std::memory_order_release);
    } else {
        open_failed_ = true;
        last_error_ = why;
        ++open_failures_;
        next_retry_ = host_seconds + 5.0;   // a missing device is tried again in a few seconds, not every frame
    }
}

void MicCapture::close_device(double host_seconds, const char* why) {
    if (!open_.load(std::memory_order_acquire)) return;
    open_.store(false, std::memory_order_release);
    if (backend_) backend_->close();   // returns after the backend's thread has stopped delivering
    if (!sessions_.empty()) {
        Session& s = sessions_.back();
        s.closed_at = host_seconds;
        s.samples_at_close = delivered_.load(std::memory_order_relaxed);
        s.reason_closed = why;
    }
    meter_.store(0, std::memory_order_relaxed);
    block_fill_ = 0;
    gate_hold_ = 0;
    sec_sq_ = 0, sec_peak_ = 0, sec_n_ = 0, sec_gated_ = 0;
}

void MicCapture::update(double host_seconds, u64 game_conversions, bool ptt_held, bool paused, bool page_shown) {
    last_update_ = host_seconds;
    if (game_conversions != last_conversions_) {
        last_conversions_ = game_conversions;
        last_sampling_seen_ = host_seconds;
    }
    game_sampling_ = !paused && host_seconds - last_sampling_seen_ <= kCloseGraceSeconds;
    const bool page_left = page_shown_ && !page_shown;
    page_shown_ = page_shown;
    if (reopen_ && open()) close_device(host_seconds, reopen_);
    reopen_ = nullptr;
    const bool listened_to = game_sampling_ || page_shown_;
    const bool want = config_.enabled && ((listened_to && (!config_.push_to_talk || ptt_held)) || recording());
    if (want && !open()) open_device(host_seconds);
    else if (!want && open())
        close_device(host_seconds, !config_.enabled ? "the microphone was turned off in the settings" : listened_to ? "the push-to-talk key was released" : page_left ? "the settings page was left" : "the game stopped sampling");
}

void MicCapture::finish(double host_seconds) { close_device(host_seconds, "the run ended"); }

void MicCapture::start_recording() {
    if (recording() || !config_.enabled) return;
    rec_count_.store(0, std::memory_order_relaxed);
    recording_.store(true, std::memory_order_release);
}

std::vector<float> MicCapture::stop_recording() {
    if (!recording_.exchange(false, std::memory_order_acq_rel)) return {};
    close_device(last_update_, "clip recording stopped");
    const u32 n = rec_count_.load(std::memory_order_acquire);
    return std::vector<float>(rec_.begin(), rec_.begin() + n);
}

// The recording thread: gain, a per-block noise gate with a short hold, the meter and the per-second record, then the ring.
void MicCapture::deliver(const float* samples, size_t count) {
    const float gain = gain_.load(std::memory_order_relaxed), gate = gate_.load(std::memory_order_relaxed);
    for (size_t i = 0; i < count; ++i) {
        const float raw = std::isfinite(samples[i]) ? std::clamp(samples[i], -1.0f, 1.0f) : 0.0f;
        if (recording_.load(std::memory_order_acquire)) {
            const u32 n = rec_count_.load(std::memory_order_relaxed);
            if (n < rec_.size()) {
                rec_[n] = std::clamp(raw * gain, -1.0f, 1.0f);
                rec_count_.store(n + 1, std::memory_order_release);
            }
        }
        if (std::fabs(raw) >= 0.999f) input_clipped_.fetch_add(1, std::memory_order_relaxed);
        block_[block_fill_++] = raw * gain;
        if (block_fill_ < kBlockSamples) continue;
        block_fill_ = 0;
        double sq = 0;
        float peak = 0;
        for (u32 k = 0; k < kBlockSamples; ++k) sq += static_cast<double>(block_[k]) * block_[k], peak = std::max(peak, std::fabs(block_[k]));
        const float rms = static_cast<float>(std::sqrt(sq / kBlockSamples));
        blocks_.fetch_add(1, std::memory_order_relaxed);
        bool pass = true;
        if (gate > 0.0f) {
            if (rms >= gate) gate_hold_ = 10;   // 100 ms of hold keeps word endings
            else if (gate_hold_) --gate_hold_;
            else pass = false;
        }
        if (!pass) {
            gated_blocks_.fetch_add(1, std::memory_order_relaxed);
            ++sec_gated_;
            for (u32 k = 0; k < kBlockSamples; ++k) block_[k] = 0.0f;
            peak = 0, sq = 0;
        }
        const u64 w = written_.load(std::memory_order_relaxed);
        for (u32 k = 0; k < kBlockSamples; ++k) ring_[(w + k) & (kRing - 1)].store(block_[k], std::memory_order_relaxed);
        written_.store(w + kBlockSamples, std::memory_order_release);
        delivered_.fetch_add(kBlockSamples, std::memory_order_relaxed);
        if (peak > meter_.load(std::memory_order_relaxed)) meter_.store(peak, std::memory_order_relaxed);
        sec_sq_ += sq, sec_peak_ = std::max(sec_peak_, peak), sec_n_ += kBlockSamples;
        if (sec_n_ >= kRate) {
            const u32 n = seconds_written_.load(std::memory_order_relaxed);
            if (n < kMaxSeconds) {
                seconds_[n] = {sec_peak_, static_cast<float>(std::sqrt(sec_sq_ / sec_n_)), sec_gated_};
                second_session_[n] = generation_.load(std::memory_order_relaxed);   // a second recorded by this thread, tagged with the open it belongs to (read after finish)
                seconds_written_.store(n + 1, std::memory_order_release);
            }
            sec_sq_ = 0, sec_peak_ = 0, sec_n_ = 0, sec_gated_ = 0;
        }
    }
}

// The emulation thread: the signal at a virtual time, kept 20 ms behind the newest sample. The position advances with the virtual clock; slow drift against the device's clock is followed gently,
// and a ring that has run dry (or got too far ahead) is re-anchored and counted.
float MicCapture::read(u64 cycle) {
    reads_.fetch_add(1, std::memory_order_relaxed);
    if (!open_.load(std::memory_order_acquire) || game_muted_.load(std::memory_order_acquire)) {
        anchored_ = false;
        return 0.0f;
    }
    const u32 generation = generation_.load(std::memory_order_acquire);
    const u64 w = written_.load(std::memory_order_acquire);
    if (anchored_generation_ != generation) {
        anchored_generation_ = generation;
        anchored_ = false;
        resume_at_ = kDelaySamples;
    }
    if (w < resume_at_) return 0.0f;
    double pos = anchor_pos_ + static_cast<double>(cycle - anchor_cycle_) * kRate / static_cast<double>(Mic::kCyclesPerSecond);
    const double lead = static_cast<double>(w) - pos;
    if (anchored_ && lead < 1.0) {
        // Wait for fresh audio. Anchoring to the same tail would repeat it on each underrun.
        underruns_.fetch_add(1, std::memory_order_relaxed);
        anchored_ = false;
        resume_at_ = w + kDelaySamples;
        return 0.0f;
    }
    if (!anchored_ || lead > 6.0 * kDelaySamples) {
        if (anchored_) resyncs_.fetch_add(1, std::memory_order_relaxed);
        anchored_ = true;
        anchor_cycle_ = cycle;
        pos = anchor_pos_ = static_cast<double>(w - kDelaySamples);
    } else {
        anchor_pos_ += (lead - kDelaySamples) * 0.0004;   // take up drift slowly
    }
    const u64 i = static_cast<u64>(pos);
    const float frac = static_cast<float>(pos - static_cast<double>(i));
    const float a = ring_[i & (kRing - 1)].load(std::memory_order_relaxed);
    const float b = ring_[(i + 1) & (kRing - 1)].load(std::memory_order_relaxed);
    if (!open() || generation != generation_.load(std::memory_order_acquire) || written_.load(std::memory_order_acquire) - i >= kRing)
        return 0.0f;
    return i + 1 < w ? a * (1.0f - frac) + b * frac : a;
}

void MicCapture::report(JsonWriter& j) const {
    j.begin_object();
    j.field("device", device_name_.empty() ? "none" : device_name_).field("enabled", config_.enabled).field("push_to_talk", config_.push_to_talk).field("gain", static_cast<double>(config_.gain)).field("gate", static_cast<double>(config_.gate));
    j.field("sample_rate", kRate).field("placement_delay_ms", static_cast<double>(kDelaySamples) * 1000.0 / kRate);
    j.key("opens").begin_array();
    for (const Session& s : sessions_) {
        j.begin_object().field("opened_at_s", s.opened_at);
        if (s.closed_at >= 0) j.field("closed_at_s", s.closed_at).field("closed_because", s.reason_closed);
        else j.field("still_open", true);
        j.field("samples_delivered", (s.closed_at >= 0 ? s.samples_at_close : delivered_.load()) - s.samples_at_open).end_object();
    }
    j.end_array();
    j.field("open_failures", open_failures_);
    if (open_failures_) j.field("last_open_error", last_error_);
    j.field("samples_delivered", delivered_.load()).field("input_samples_clipped", input_clipped_.load());
    j.field("blocks", blocks_.load()).field("blocks_gated_to_silence", gated_blocks_.load());
    j.field("conversions_read_while_dry", underruns_.load()).field("resynchronisations", resyncs_.load()).field("conversions_read_by_the_game_through_the_input", reads_.load());
    j.key("per_second").begin_array();
    const u32 n = config_.diagnostic ? seconds_written_.load(std::memory_order_acquire) : 0;
    for (u32 i = 0; i < n; ++i) j.begin_object().field("open", second_session_[i]).field("peak_dbfs", static_cast<double>(db(seconds_[i].peak))).field("rms_dbfs", static_cast<double>(db(seconds_[i].rms))).field("gated_blocks", seconds_[i].gated_blocks).end_object();
    j.end_array();
    j.end_object();
}

}  // namespace ndogs
