#include "system/audio_wav.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <format>

#include "common/file.h"

namespace ndogs {

void write_wav(const fs::path& file, const std::vector<s16>& samples, u32 channels, u32 rate) {
    const u32 data_bytes = static_cast<u32>(samples.size() * 2);
    std::vector<u8> out(44 + data_bytes);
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
    std::memcpy(&out[44], samples.data(), data_bytes);
    write_file(file, out);
}

bool read_wav_mono(const fs::path& file, std::vector<float>& samples, u32& rate) {
    const std::vector<u8> b = read_file(file);
    if (b.size() < 44 || std::memcmp(b.data(), "RIFF", 4) || std::memcmp(b.data() + 8, "WAVE", 4)) return false;
    size_t at = 12;
    u16 format = 0, channels = 0, bits = 0;
    u32 sample_rate = 0;
    const u8* data = nullptr;
    u32 data_bytes = 0;
    while (at + 8 <= b.size()) {
        u32 size;
        std::memcpy(&size, &b[at + 4], 4);
        if (!std::memcmp(&b[at], "fmt ", 4) && at + 8 + 16 <= b.size()) {
            std::memcpy(&format, &b[at + 8], 2);
            std::memcpy(&channels, &b[at + 10], 2);
            std::memcpy(&sample_rate, &b[at + 12], 4);
            std::memcpy(&bits, &b[at + 22], 2);
        } else if (!std::memcmp(&b[at], "data", 4)) {
            data = &b[at + 8];
            data_bytes = std::min<u32>(size, static_cast<u32>(b.size() - at - 8));
            break;
        }
        at += 8 + size + (size & 1);
    }
    if (!data || format != 1 || bits != 16 || channels < 1 || channels > 2) return false;
    const size_t frames = data_bytes / (2u * channels);
    samples.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        s16 l, r;
        std::memcpy(&l, data + i * 2 * channels, 2);
        std::memcpy(&r, data + i * 2 * channels + (channels == 2 ? 2 : 0), 2);
        samples[i] = (static_cast<float>(l) + static_cast<float>(r)) / 65536.0f;
    }
    rate = sample_rate;
    return true;
}

namespace {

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

void audio_analyse(const std::vector<s16>& s, JsonWriter& json, double rate) {
    const size_t frames = s.size() / 2;
    json.begin_object();
    json.field("sample_rate", rate).field("frames", static_cast<u64>(frames)).field("seconds", static_cast<double>(frames) / rate);
    u64 silent = 0, clipped = 0;
    double sum_l = 0, sum_r = 0;
    size_t first = frames;
    s16 peak = 0;
    for (size_t i = 0; i < frames; ++i) {
        const s16 l = s[2 * i], r = s[2 * i + 1];
        if (l == 0 && r == 0) ++silent;
        else if (first == frames) first = i;
        if (l == -32768 || l == 32704 || r == -32768 || r == 32704) ++clipped;
        sum_l += l, sum_r += r;
        peak = std::max<s16>(peak, std::max<s16>(static_cast<s16>(std::abs(l == -32768 ? 32767 : l)), static_cast<s16>(std::abs(r == -32768 ? 32767 : r))));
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
            const double m = (static_cast<double>(s[2 * i]) + s[2 * i + 1]) / 2.0;
            sq += m * m;
            pk = std::max(pk, static_cast<int>(std::abs(m)));
        }
        const double rms = std::sqrt(sq / static_cast<double>(end - at));
        json.begin_object().field("second", static_cast<u64>(at / second)).field("rms_dbfs", rms > 0 ? 20.0 * std::log10(rms / 32768.0) : -120.0).field("peak", pk).end_object();
    }
    json.end_array();
    // The dominant frequencies: a 8192-point spectrum (Hann window) of the mono mix at the loudest second.
    if (frames >= 8192) {
        size_t best_at = 0;
        double best = -1;
        for (size_t at = 0; at + 8192 <= frames; at += 16384) {
            double sq = 0;
            for (size_t i = at; i < at + 8192; ++i) {
                const double m = (static_cast<double>(s[2 * i]) + s[2 * i + 1]) / 2.0;
                sq += m * m;
            }
            if (sq > best) best = sq, best_at = at;
        }
        std::vector<std::complex<float>> a(8192);
        for (size_t i = 0; i < 8192; ++i) {
            const float w = 0.5f - 0.5f * std::cos(2.0f * 3.14159265f * static_cast<float>(i) / 8191.0f);
            a[i] = ((static_cast<float>(s[2 * (best_at + i)]) + static_cast<float>(s[2 * (best_at + i) + 1])) * 0.5f / 32768.0f) * w;
        }
        fft(a);
        std::vector<std::pair<float, size_t>> bins;
        for (size_t k = 2; k < 4096; ++k) {
            const float mag = std::abs(a[k]);
            if (mag > std::abs(a[k - 1]) && mag >= std::abs(a[k + 1])) bins.emplace_back(mag, k);
        }
        std::sort(bins.rbegin(), bins.rend());
        json.key("dominant_frequencies_hz_at_the_loudest_moment").begin_object().field("at_seconds", static_cast<double>(best_at) / rate).key("peaks").begin_array();
        for (size_t i = 0; i < std::min<size_t>(5, bins.size()); ++i) json.begin_object().field("hz", static_cast<double>(bins[i].second) * rate / 8192.0).field("magnitude", static_cast<double>(bins[i].first)).end_object();
        json.end_array().end_object();
    }
    json.end_object();
}

}  // namespace ndogs
