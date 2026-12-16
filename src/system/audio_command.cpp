#include "system/audio_command.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <print>

#include "common/file.h"
#include "system/audio_wav.h"
#include "system/mic.h"

namespace ndogs {

namespace {

constexpr double kPi = std::numbers::pi;
constexpr u32 kClipRate = 16000;

// A two-pole resonator with unity gain at DC (a formant).
struct Resonator {
    double a1 = 0, a2 = 0, b0 = 1, y1 = 0, y2 = 0;
    Resonator(double hz, double bandwidth, double rate) {
        const double r = std::exp(-kPi * bandwidth / rate);
        a1 = 2.0 * r * std::cos(2.0 * kPi * hz / rate);
        a2 = -r * r;
        b0 = 1.0 - a1 - a2;
    }
    double step(double x) {
        const double y = b0 * x + a1 * y1 + a2 * y2;
        y2 = y1, y1 = y;
        return y;
    }
};

struct Segment {
    double seconds;
    double f1, f2, f3;   // a vowel's formants (Hz); all zero: a noise burst
    double noise_hz;     // a burst's centre frequency
    double level;
};

struct Word {
    double f0_start, f0_end;
    std::vector<Segment> segments;
};

// Three made-up words: two syllables each, a different pitch, different vowels and a different consonant between them.
Word word_of(const std::string& kind) {
    if (kind == "a") return {135, 110, {{0.24, 450, 900, 2500, 0, 1.0}, {0.07, 0, 0, 0, 4200, 0.30}, {0.30, 530, 1850, 2500, 0, 0.9}}};   // "ro-ve" (a low voice)
    if (kind == "b") return {230, 260, {{0.16, 730, 1090, 2440, 0, 1.0}, {0.05, 0, 0, 0, 2500, 0.45}, {0.26, 270, 2290, 3010, 0, 0.8}}};   // "ka-ti" (a high voice, short)
    return {170, 150, {{0.20, 300, 870, 2240, 0, 0.9}, {0.06, 0, 0, 0, 5500, 0.35}, {0.20, 660, 1720, 2410, 0, 1.0}, {0.07, 0, 0, 0, 3300, 0.30}, {0.18, 400, 800, 2600, 0, 0.8}}};   // a third
}

std::vector<float> synthesise(const AudioOptions& o) {
    std::vector<float> out;
    const double peak = o.level > 0 ? o.level : 0.0;
    if (o.kind == "a" || o.kind == "b" || o.kind == "c") {
        const Word word = word_of(o.kind);
        double total = 0;
        for (const Segment& s : word.segments) total += s.seconds;
        const double lead = 0.12, tail = 0.15;
        const size_t n = static_cast<size_t>((lead + total + tail) * kClipRate);
        out.assign(n, 0.0f);
        double phase = 0, t = lead;
        size_t at = static_cast<size_t>(lead * kClipRate);
        const u32 seed = static_cast<u32>(o.seed);
        for (const Segment& s : word.segments) {
            const size_t len = static_cast<size_t>(s.seconds * kClipRate);
            const bool voiced = s.f1 > 0;
            Resonator r1(voiced ? s.f1 : s.noise_hz, voiced ? 80 : 900, kClipRate), r2(voiced ? s.f2 : s.noise_hz * 1.3, voiced ? 110 : 1200, kClipRate), r3(voiced ? s.f3 : s.noise_hz * 0.8, voiced ? 160 : 1500, kClipRate);
            for (size_t i = 0; i < len && at + i < n; ++i, t += 1.0 / kClipRate) {
                const double progress = (t - lead) / total;
                const double f0 = word.f0_start + (word.f0_end - word.f0_start) * progress + 6.0 * std::sin(2.0 * kPi * 5.0 * t);   // intonation and a little vibrato
                double x;
                if (voiced) {
                    phase += f0 / kClipRate;
                    if (phase >= 1.0) phase -= 1.0;
                    const double glottal = phase < 0.4 ? std::sin(kPi * phase / 0.4) : 0.0;   // a half-sine pulse, then closed
                    x = glottal + 0.02 * mic_noise(seed, at + i);
                } else {
                    x = mic_noise(seed + 17, at + i);
                }
                const double y = r3.step(r2.step(r1.step(x)));
                const double edge = std::min({1.0, static_cast<double>(i) / (0.012 * kClipRate), static_cast<double>(len - i) / (0.012 * kClipRate)});
                out[at + i] = static_cast<float>(y * s.level * edge);
            }
            at += len;
        }
        double biggest = 1e-9;
        for (float v : out) biggest = std::max(biggest, static_cast<double>(std::fabs(v)));
        const double scale = (peak > 0 ? peak : 0.5) / biggest;
        for (float& v : out) v = static_cast<float>(v * scale);
        return out;
    }
    const double seconds = o.seconds > 0 ? o.seconds : 1.0;
    const size_t n = static_cast<size_t>(seconds * kClipRate);
    out.assign(n, 0.0f);
    if (o.kind == "tone") {
        const double level = peak > 0 ? peak : 0.5;
        for (size_t i = 0; i < n; ++i) {
            const double edge = std::min({1.0, static_cast<double>(i) / (0.01 * kClipRate), static_cast<double>(n - i) / (0.01 * kClipRate)});
            out[i] = static_cast<float>(level * edge * std::sin(2.0 * kPi * o.hz * static_cast<double>(i) / kClipRate));
        }
    } else if (o.kind == "noise") {
        const double level = peak > 0 ? peak : 0.3;
        for (size_t i = 0; i < n; ++i) out[i] = static_cast<float>(level * mic_noise(static_cast<u32>(o.seed), i));
    } else if (o.kind == "blow") {
        // Breath on a microphone: noise held at 1,500 values a second and joined linearly (the same shaping the machine's blow action uses), with attack and decay.
        const double level = peak > 0 ? peak : 0.5;
        for (size_t i = 0; i < n; ++i) {
            const double s = static_cast<double>(i) / kClipRate, at = s * 1500.0;
            const u64 k = static_cast<u64>(at);
            const float frac = static_cast<float>(at - static_cast<double>(k));
            const float v = mic_noise(static_cast<u32>(o.seed), k) * (1.0f - frac) + mic_noise(static_cast<u32>(o.seed), k + 1) * frac;
            out[i] = static_cast<float>(level * v * std::max(0.0, std::min({1.0, s / 0.025, (seconds - s) / 0.04})));
        }
    } else {
        fail("--kind is a, b, c, tone, noise or blow, not '{}'", o.kind);
    }
    return out;
}

}  // namespace

int command_audio(const InstallPaths& paths, const AudioOptions& o, const RunOptions& run_options, JsonWriter& result) {
    if (!o.make_clip.empty()) {
        const std::vector<float> clip = synthesise(o);
        std::vector<s16> pcm(clip.size());
        for (size_t i = 0; i < clip.size(); ++i) pcm[i] = static_cast<s16>(std::lround(std::clamp(clip[i], -1.0f, 1.0f) * 32767.0f));
        const fs::path file = utf8_path(o.make_clip);
        if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path());
        write_wav(file, pcm, 1, kClipRate);
        float peak = 0;
        double sq = 0;
        for (float v : clip) peak = std::max(peak, std::fabs(v)), sq += static_cast<double>(v) * v;
        result.field("clip", display(file)).field("kind", o.kind).field("samples", static_cast<u64>(clip.size())).field("rate", kClipRate).field("seconds", static_cast<double>(clip.size()) / kClipRate)
            .field("peak", static_cast<double>(peak)).field("rms_dbfs", sq > 0 ? 10.0 * std::log10(sq / static_cast<double>(clip.size())) : -120.0);
        return 0;
    }
    if (!o.analyse.empty()) {
        std::vector<float> mono;
        u32 rate = 0;
        if (!read_wav_mono(utf8_path(o.analyse), mono, rate)) fail("{} is not a 16-bit PCM WAV", o.analyse);
        std::vector<s16> stereo(mono.size() * 2);
        for (size_t i = 0; i < mono.size(); ++i) stereo[2 * i] = stereo[2 * i + 1] = static_cast<s16>(std::lround(std::clamp(mono[i] * 2.0f, -1.0f, 1.0f) * 32767.0f));   // read_wav_mono halves the sum of the channels
        result.field("file", o.analyse).field("rate_in_file", rate);
        JsonWriter a;
        audio_analyse(stereo, a, rate);
        result.key("analysis").json(a.text());
        return 0;
    }
    // Render: the run's mixer output, and with --mic what the game read from the microphone.
    RunOptions r = run_options;
    const fs::path out = o.out.empty() ? paths.local / "audio" / "render.wav" : utf8_path(o.out);
    std::filesystem::create_directories(out.parent_path());
    r.audio_wav = out.string();
    if (o.mic) r.mic_wav = (out.parent_path() / (out.stem().string() + ".mic.wav")).string();
    const int code = command_run(paths, r, result);
    return code;
}

}  // namespace ndogs
