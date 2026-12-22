#include "system/audio_wav.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <format>
#include <span>

#include "common/file.h"

namespace ndogs {

void write_wav(const fs::path& file, const std::vector<s16>& samples, u32 channels, u32 rate) {
    if ((channels != 1 && channels != 2) || samples.size() % channels || !rate || rate > UINT32_MAX / (2 * channels) ||
        samples.size() > (UINT32_MAX - 36) / 2) fail("invalid PCM format or WAV too large");
    const u32 data_bytes = static_cast<u32>(samples.size() * 2);
    u8 out[44];
    auto put32 = [&](size_t at, u32 v) { std::memcpy(&out[at], &v, 4); };
    auto put16 = [&](size_t at, u16 v) { std::memcpy(&out[at], &v, 2); };
    std::memcpy(&out[0], "RIFF", 4);
    put32(4, 36 + data_bytes);
    std::memcpy(&out[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);
    put16(22, static_cast<u16>(channels));
    put32(24, rate);
    put32(28, rate * channels * 2);
    put16(32, static_cast<u16>(channels * 2));
    put16(34, 16);
    std::memcpy(&out[36], "data", 4);
    put32(40, data_bytes);
    OutputFile wav(file);
    wav.write(out);
    if (data_bytes) wav.write({reinterpret_cast<const u8*>(samples.data()), data_bytes});
    wav.close();
}

namespace {
template <typename Sample>
bool read_pcm(const fs::path& file, std::vector<Sample>& samples, u32& rate) {
    InputFile wav(file);
    u8 header[12];
    if (wav.size() < sizeof header) return false;
    wav.read(0, header);
    if (std::memcmp(header, "RIFF", 4) || std::memcmp(header + 8, "WAVE", 4)) return false;
    const u64 end = 8ull + load<u32>(header + 4);
    if (end > wav.size()) return false;
    u32 channels = 0, hz = 0;
    for (u64 at = 12; at + 8 <= end;) {
        u8 chunk[8];
        wav.read(at, chunk);
        at += 8;
        const u64 size = load<u32>(chunk + 4);
        if (size + (size & 1) > end - at) return false;
        if (!std::memcmp(chunk, "fmt ", 4)) {
            u8 fmt[40] = {};
            if (size < 16 || channels) return false;
            wav.read(at, std::span(fmt).first(std::min<size_t>(size, sizeof fmt)));
            // The extensible header: the format is the GUID at 24 (KSDATAFORMAT_SUBTYPE_PCM) and the bits that count are at 18.
            static constexpr u8 kPcm[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
            const u16 tag = load<u16>(fmt);
            const bool pcm = tag == 1 || (tag == 0xFFFE && size >= sizeof fmt && load<u16>(fmt + 18) == 16 && !std::memcmp(fmt + 24, kPcm, sizeof kPcm));
            channels = load<u16>(fmt + 2);
            hz = load<u32>(fmt + 4);
            if (!pcm || (channels != 1 && channels != 2) || !hz || load<u16>(fmt + 14) != 16 ||
                load<u16>(fmt + 12) != channels * 2 || load<u32>(fmt + 8) != 2ull * channels * hz) return false;
        } else if (!std::memcmp(chunk, "data", 4)) {
            if (!channels || size % (2 * channels)) return false;
            const size_t frames = size / (2 * channels);
            constexpr bool mono = std::is_same_v<Sample, float>;
            if (frames >= (1ull << 30) / 4) fail("decoded WAV exceeds the 1 GiB memory limit");
            samples.resize(frames * (mono ? 1 : 2));
            s16 block[4096];
            for (size_t i = 0; i < frames;) {
                const size_t n = std::min(frames - i, std::size(block) / channels);
                wav.read(at, {reinterpret_cast<u8*>(block), n * channels * 2});
                at += n * channels * 2;
                for (size_t k = 0; k < n; ++k, ++i) {
                    const s16 l = block[k * channels], r = block[k * channels + channels - 1];
                    if constexpr (mono) samples[i] = (l + r) / 65536.0f;
                    else samples[2 * i] = l, samples[2 * i + 1] = r;
                }
            }
            rate = hz;
            return true;
        }
        at += size + (size & 1);
    }
    return false;
}

void fft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const float ang = -2.0f * 3.14159265f / static_cast<float>(len);
        const std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1, 0);
            for (size_t k = 0; k < len / 2; ++k) {
                const std::complex<float> u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

}  // namespace

bool read_wav_mono(const fs::path& file, std::vector<float>& samples, u32& rate) { return read_pcm(file, samples, rate); }
bool read_wav_stereo(const fs::path& file, std::vector<s16>& samples, u32& rate) { return read_pcm(file, samples, rate); }

void audio_analyse(const std::vector<s16>& s, JsonWriter& json, double rate, bool dac) {
    if (!(rate >= 1 && rate <= UINT32_MAX) || s.size() % 2) fail("invalid stereo audio");
    const int maximum = dac ? 32704 : 32767;
    const size_t frames = s.size() / 2;
    json.begin_object();
    json.field("sample_rate", rate).field("frames", static_cast<u64>(frames)).field("seconds", static_cast<double>(frames) / rate);
    u64 silent = 0, clipped = 0;
    double sum_l = 0, sum_r = 0;
    size_t first = frames;
    int peak = 0;
    for (size_t i = 0; i < frames; ++i) {
        const s16 l = s[2 * i], r = s[2 * i + 1];
        if (l == 0 && r == 0) ++silent;
        else if (first == frames) first = i;
        clipped += (l == -32768 || l == maximum) + (r == -32768 || r == maximum);
        sum_l += l, sum_r += r;
        peak = std::max({peak, std::abs(l), std::abs(r)});
    }
    json.field("silent_fraction", frames ? static_cast<double>(silent) / static_cast<double>(frames) : 1.0).field("clipped_samples", clipped).field("peak", static_cast<int>(peak));
    json.field("dc_left", frames ? sum_l / static_cast<double>(frames) : 0.0).field("dc_right", frames ? sum_r / static_cast<double>(frames) : 0.0);
    if (first < frames) json.field("first_sound_at_seconds", static_cast<double>(first) / rate);
    // Per second: the level and the peak.
    json.key("per_second").begin_array();
    const size_t second = static_cast<size_t>(rate);
    for (size_t at = 0; at + 1 <= frames; at += second) {
        const size_t end = std::min(frames, at + second);
        double sq = 0;
        int pk = 0;
        for (size_t i = at; i < end; ++i) {
            const double l = s[2 * i], r = s[2 * i + 1];
            sq += (l * l + r * r) / 2;
            pk = std::max({pk, std::abs(s[2 * i]), std::abs(s[2 * i + 1])});
        }
        const double rms = std::sqrt(sq / static_cast<double>(end - at));
        json.begin_object().field("second", static_cast<u64>(at / second)).field("rms_dbfs", rms > 0 ? 20.0 * std::log10(rms / 32768.0) : -120.0).field("peak", pk).end_object();
    }
    json.end_array();
    // Use both channels' energy so opposite phases cannot cancel.
    if (frames >= 8192) {
        size_t best_at = 0;
        double best = -1;
        for (size_t at = 0; at + 8192 <= frames; at += 8192) {
            double sq = 0;
            for (size_t i = at; i < at + 8192; ++i) {
                const double l = s[2 * i], r = s[2 * i + 1];
                sq += l * l + r * r;
            }
            if (sq > best) best = sq, best_at = at;
        }
        std::vector<std::complex<float>> a(8192);
        for (size_t i = 0; i < 8192; ++i) {
            const float w = 0.5f - 0.5f * std::cos(2.0f * 3.14159265f * static_cast<float>(i) / 8191.0f);
            a[i] = std::complex<float>(s[2 * (best_at + i)], s[2 * (best_at + i) + 1]) * (w / 32768.0f);
        }
        fft(a);
        // With left and right packed into one complex FFT, opposite bins give their combined power.
        auto magnitude = [&](size_t k) { return std::sqrt((std::norm(a[k]) + std::norm(a[a.size() - k])) * 0.5f); };
        std::vector<std::pair<float, size_t>> bins;
        for (size_t k = 2; k < 4096; ++k) {
            const float mag = magnitude(k);
            if (mag > magnitude(k - 1) && mag >= magnitude(k + 1)) bins.emplace_back(mag, k);
        }
        std::sort(bins.rbegin(), bins.rend());
        json.key("dominant_frequencies_hz_at_the_loudest_moment").begin_object().field("at_seconds", static_cast<double>(best_at) / rate).key("peaks").begin_array();
        for (size_t i = 0; i < std::min<size_t>(5, bins.size()); ++i) json.begin_object().field("hz", static_cast<double>(bins[i].second) * rate / 8192.0).field("magnitude", static_cast<double>(bins[i].first)).end_object();
        json.end_array().end_object();
    }
    json.end_object();
}

}  // namespace ndogs
