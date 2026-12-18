#include "system/sound_command.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <print>
#include <unordered_map>

#include "common/file.h"
#include "system/sound_log.h"
#include "audio/spu.h"

namespace ndogs {

namespace {

struct Replay {
    std::vector<u32> outputs;   // by step - 1: left | right << 16
    u64 read_mismatches = 0, capture_mismatches = 0, steps = 0;
    std::string first_mismatch;
    Spu::RuleHits hits;
};

// Serves the words the mixer read in the recorded run, in the recorded order, and checks that the capture units write what the run recorded.
class ReplayMemory final : public SpuMemory {
public:
    explicit ReplayMemory(Replay& r) : r_(r) {}
    void begin_step(u32 step) {
        step_ = step;
        reads_.clear();
        writes_.clear();
        read_at_ = write_at_ = 0;
    }
    void end_step() {
        if (read_at_ == reads_.size() && write_at_ == writes_.size()) return;
        r_.read_mismatches += reads_.size() - read_at_;
        r_.capture_mismatches += writes_.size() - write_at_;
        if (r_.first_mismatch.empty()) r_.first_mismatch = std::format("step {}: replay omitted {} reads and {} capture writes", step_, reads_.size() - read_at_, writes_.size() - write_at_);
    }
    void add_read(const SoundLogRecord& rec) { reads_.push_back(rec); }
    void add_write(const SoundLogRecord& rec) { writes_.push_back(rec); }
    u32 read32(u32 address) override {
        if (read_at_ < reads_.size() && reads_[read_at_].a == address) {
            const u32 v = reads_[read_at_++].b;
            memory_[address] = v;
            return v;
        }
        ++r_.read_mismatches;
        if (r_.first_mismatch.empty()) r_.first_mismatch = std::format("step {}: the mixer read 0x{:08x}, the recorded run read {}", step_, address, read_at_ < reads_.size() ? std::format("0x{:08x}", reads_[read_at_].a) : std::string("nothing more"));
        const auto it = memory_.find(address);
        return it == memory_.end() ? 0 : it->second;
    }
    void write32(u32 address, u32 value) override {
        if (write_at_ < writes_.size() && writes_[write_at_].a == address && writes_[write_at_].b == value) {
            ++write_at_;
        } else {
            ++r_.capture_mismatches;
            if (r_.first_mismatch.empty()) r_.first_mismatch = std::format("step {}: a capture unit wrote 0x{:08x} to 0x{:08x}, not what the recorded run wrote", step_, value, address);
            if (write_at_ < writes_.size()) ++write_at_;
        }
        memory_[address] = value;
    }

private:
    Replay& r_;
    u32 step_ = 0;
    std::vector<SoundLogRecord> reads_, writes_;
    size_t read_at_ = 0, write_at_ = 0;
    std::unordered_map<u32, u32> memory_;
};

Replay replay(const std::vector<SoundLogRecord>& log, const SpuQuirks& quirks) {
    Replay r;
    Spu spu(quirks);
    ReplayMemory memory(r);
    size_t at = 0;
    u32 last_step = 0;
    for (const SoundLogRecord& rec : log)
        if (rec.kind() == kLogOutput) last_step = std::max(last_step, rec.step);
    r.outputs.assign(last_step, 0);
    for (u32 step = 1; step <= last_step; ++step) {
        // The writes before this step, then the words it reads and the words its capture units write.
        memory.begin_step(step);
        for (; at < log.size() && log[at].step <= step; ++at) {
            const SoundLogRecord& rec = log[at];
            switch (rec.kind()) {
                case kLogWrite:
                    spu.write(rec.a, rec.width(), rec.b);
                    break;
                case kLogPower: spu.set_power(rec.b != 0); break;
                case kLogRead: memory.add_read(rec); break;
                case kLogCaptureWrite: memory.add_write(rec); break;
                default: break;
            }
            if (rec.kind() == kLogOutput && rec.step == step) {
                ++at;
                break;
            }
        }
        const SpuOutput o = spu.step(memory);
        memory.end_step();
        r.outputs[step - 1] = o.left | (static_cast<u32>(o.right) << 16);
        ++r.steps;
    }
    r.hits = spu.rule_hits();
    return r;
}

struct Diff {
    u64 differing = 0;
    u32 first = 0;
    u32 ours_first = 0, theirs_first = 0;
};
Diff compare(const std::vector<u32>& a, const std::vector<u32>& b) {
    Diff d;
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i)
        if (a[i] != b[i]) {
            if (!d.differing) d.first = static_cast<u32>(i + 1), d.ours_first = a[i], d.theirs_first = b[i];
            ++d.differing;
        }
    if (!d.differing && a.size() != b.size()) {
        d.first = static_cast<u32>(n + 1);
        if (n < a.size()) d.ours_first = a[n];
        if (n < b.size()) d.theirs_first = b[n];
    }
    d.differing += a.size() > b.size() ? a.size() - b.size() : b.size() - a.size();
    return d;
}

void write_diff(JsonWriter& j, const char* name, const Diff& d, u64 steps) {
    j.key(name).begin_object().field("steps_compared", steps).field("steps_differing", d.differing);
    if (d.differing) j.field("first_step", d.first).field("first_ours", std::format("L{:03x} R{:03x}", d.ours_first & 0xFFFF, d.ours_first >> 16)).field("first_theirs", std::format("L{:03x} R{:03x}", d.theirs_first & 0xFFFF, d.theirs_first >> 16));
    j.end_object();
}

void write_hits(JsonWriter& j, const Spu::RuleHits& h) {
    j.key("rule_events").begin_object().field("capture_samples_rounded_differently", h.capture_rounding).field("one_shot_ends", h.one_shot_ends).field("one_shot_ends_with_hold", h.hold_ends).field("capture_steps_with_addition_or_channel_source", h.capture_mode_steps)
        .field("length_writes_with_bit_21", h.long_lengths).field("reserved_adpcm_indices", h.reserved_adpcm_indices).end_object();
}

// ---- a randomised scenario: our own mixer run on random sample memory, recorded as a log, so that every mode can be replayed through melonDS's SPU too (the game uses few of them)

struct Rng {
    u64 s;
    u32 next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return static_cast<u32>(s >> 16);
    }
    u32 below(u32 n) { return n ? next() % n : 0; }
    bool chance(u32 percent) { return below(100) < percent; }
};

class ScenarioMemory final : public SpuMemory {
public:
    ScenarioMemory(std::vector<SoundLogRecord>& log, Rng& rng) : log_(log), ram_(0x4000) {
        // a smooth wave with noise on top, so that PCM8, PCM16 and ADPCM data are all plausible; ADPCM headers can include reserved indices
        for (u32 i = 0; i < ram_.size(); ++i) ram_[i] = static_cast<u32>(static_cast<s32>(20000.0 * std::sin(static_cast<double>(i) * 0.05) * 65536.0 / 32768.0)) ^ (rng.next() & 0x01010101u);
    }
    u32 step = 0;
    u32 read32(u32 address) override {
        const u32 i = ((address - 0x02000000) >> 2) % ram_.size();
        const u32 v = address >= 0x02000000 && address < 0x03000000 ? ram_[i] : 0;
        log_.push_back({kLogRead, step, address, v});
        return v;
    }
    void write32(u32 address, u32 value) override {
        log_.push_back({kLogCaptureWrite, step, address, value});
        if (address >= 0x02000000 && address < 0x03000000) ram_[((address - 0x02000000) >> 2) % ram_.size()] = value;
    }

private:
    std::vector<SoundLogRecord>& log_;
    std::vector<u32> ram_;
};

constexpr std::pair<const char*, bool SpuQuirks::*> kRules[] = {
    {"capture_floor", &SpuQuirks::floor_capture}, {"late_busy_clear", &SpuQuirks::late_busy_clear}, {"no_hold", &SpuQuirks::ignore_hold},
    {"no_capture_modes", &SpuQuirks::ignore_capture_modes}, {"short_length", &SpuQuirks::short_length}, {"clamp_adpcm_header", &SpuQuirks::clamp_adpcm_header}
};

SpuQuirks melonds_quirks() {
    SpuQuirks q;
    for (const auto& rule : kRules) q.*rule.second = true;
    return q;
}

std::vector<SoundLogRecord> make_scenario(u32 steps, u64 seed, bool melon) {
    Rng rng{seed * 0x9E3779B97F4A7C15ull + 0x1234567ull};
    std::vector<SoundLogRecord> log;
    Spu spu(melon ? melonds_quirks() : SpuQuirks{});
    ScenarioMemory memory(log, rng);
    auto write = [&](u32 step, u32 address, int width, u32 value) {
        log.push_back({kLogWrite | (static_cast<u32>(width) << 8), step, address, value});
        spu.write(address, width, value);
    };
    // Scheduled register writes: (step, address, width, value), made up front and applied in order.
    struct W {
        u32 step, address;
        int width;
        u32 value;
    };
    std::vector<W> plan;
    auto channel = [&](int c, u32 start) {
        const u32 base = 0x04000400 + 16u * static_cast<u32>(c);
        u32 format = rng.below(3);
        if (c >= 8 && c < 14 && rng.chance(50)) format = 3;
        if (c >= 14 && rng.chance(70)) format = 3;
        const u32 words = 4 + rng.below(60), loop_words = rng.chance(40) ? rng.below(30) : 0;
        const u32 ticks = 128 + rng.below(1800);   // timer ticks a sample: 0.25 to 4 mixer steps
        plan.push_back({start, base + 4, 4, 0x02000000 + 4 * rng.below(0x3000)});
        plan.push_back({start, base + 8, 2, 0x10000 - ticks});
        plan.push_back({start, base + 10, 2, loop_words});
        plan.push_back({start, base + 12, 4, words});
        const u32 volume = rng.below(128), pan = rng.below(128), divider = rng.below(4), hold = rng.chance(20) ? 0x8000u : 0u, duty = rng.below(8);
        const u32 repeat = rng.chance(50) ? 1u : 2u;
        u32 cnt = volume | (divider << 8) | hold | (pan << 16) | (duty << 24) | (repeat << 27) | (format << 29);
        plan.push_back({start + 1, base, 4, cnt | 0x80000000u});
        // later: volume and pan rewrites, and restarts
        for (int k = 0; k < 3; ++k)
            if (rng.chance(60)) plan.push_back({start + 50 + rng.below(steps / 2), base, 4, (cnt & ~0x7F007Fu) | rng.below(128) | (rng.below(128) << 16) | (rng.chance(70) ? 0x80000000u : 0u)});
    };
    const u32 control = 0x8000u | rng.below(128) | (rng.below(4) << 8) | (rng.below(4) << 10) | (rng.chance(20) ? 0x1000u : 0u) | (rng.chance(20) ? 0x2000u : 0u);
    plan.push_back({1, 0x04000500, 2, control});
    plan.push_back({1, 0x04000504, 2, rng.chance(80) ? 0x200u : rng.below(0x400)});
    for (int c = 0; c < 16; ++c)
        if (rng.chance(c < 4 ? 80 : 55)) channel(c, 2 + rng.below(steps / 3));
    for (int u = 0; u < 2; ++u) {
        if (!rng.chance(85)) continue;
        const u32 timer_channel = 0x04000400 + 16u * static_cast<u32>(1 + 2 * u);
        const u32 start = 2 + rng.below(steps / 3);
        plan.push_back({start, timer_channel + 8, 2, 0x10000 - (256 + rng.below(1500))});
        plan.push_back({start, 0x04000510 + 8u * static_cast<u32>(u), 4, 0x02000000 + 4 * rng.below(0x3000)});
        plan.push_back({start, 0x04000514 + 8u * static_cast<u32>(u), 4, 1 + rng.below(64)});
        // bit 0 addition, bit 1 channel source, bit 2 one-shot, bit 3 PCM8, bit 7 start
        plan.push_back({start + 1, 0x04000508 + static_cast<u32>(u), 1, 0x80u | rng.below(16)});
        if (rng.chance(40)) plan.push_back({start + 100 + rng.below(steps / 2), 0x04000508 + static_cast<u32>(u), 1, 0x80u | rng.below(16)});
    }
    std::stable_sort(plan.begin(), plan.end(), [](const W& a, const W& b) { return a.step < b.step; });
    size_t at = 0;
    for (u32 step = 1; step <= steps; ++step) {
        for (; at < plan.size() && plan[at].step <= step; ++at) write(step, plan[at].address, plan[at].width, plan[at].value);
        memory.step = step;
        const SpuOutput o = spu.step(memory);
        log.push_back({kLogOutput, step, o.left, o.right});
    }
    return log;
}

// ---- the sequencer's behaviour across emulators: the same game code writes the channel registers; the order, the contents and the timing within a tick are compared

struct ByteWrite {
    u32 address, step, index;   // index: the write it came from
    u8 value;
};

std::vector<ByteWrite> byte_writes(const std::vector<SoundLogRecord>& log, bool theirs) {
    std::vector<ByteWrite> out;
    u32 index = 0;
    for (const SoundLogRecord& r : log) {
        if (r.kind() != (theirs ? kLogWrite : kLogAccess)) continue;
        for (u32 i = 0; i < r.width(); ++i) out.push_back({r.a + i, r.step, index, static_cast<u8>(r.b >> (8 * i))});
        ++index;
    }
    return out;
}

struct Burst {
    size_t first, count;   // into the byte writes
    u32 start_step, end_step;
};

// A burst: writes at most `gap` steps apart (one sequencer tick's register writes).
std::vector<Burst> bursts_of(const std::vector<ByteWrite>& w, u32 gap) {
    std::vector<Burst> out;
    for (size_t i = 0; i < w.size(); ++i) {
        if (out.empty() || w[i].step > out.back().end_step + gap) out.push_back({i, 0, w[i].step, w[i].step});
        ++out.back().count;
        out.back().end_step = w[i].step;
    }
    return out;
}

void write_percentiles(JsonWriter& j, const char* name, std::vector<s64> v) {
    std::sort(v.begin(), v.end());
    j.key(name).begin_object().field("n", static_cast<u64>(v.size()));
    if (!v.empty()) j.field("min", v.front()).field("p50", v[v.size() / 2]).field("p99", v[std::min(v.size() - 1, v.size() * 99 / 100)]).field("max", v.back());
    j.end_object();
}

// A channel start as the sequencer made it: the SOUNDxCNT store with the start bit, with the timer, loop start and length the channel had been given (the sample address is a heap address and
// differs between emulators, so it is left out).
struct Note {
    u32 step, channel, cnt, timer, loop, length;
    bool operator==(const Note& o) const { return channel == o.channel && cnt == o.cnt && timer == o.timer && loop == o.loop && length == o.length; }
};

std::vector<Note> notes_of(const std::vector<SoundLogRecord>& log, bool theirs, u64 up_to_step) {
    std::vector<Note> notes;
    u32 timer[16] = {}, loop[16] = {}, length[16] = {}, cnt[16] = {};
    for (const SoundLogRecord& r : log) {
        if (r.kind() != (theirs ? kLogWrite : kLogAccess) || r.step > up_to_step || r.a < 0x04000400 || r.a >= 0x04000500) continue;
        const u32 channel = (r.a >> 4) & 15, offset = r.a & 15, w = r.width();
        auto part = [&](u32 reg_offset, u32 reg_width, u32& into) {
            if (offset <= reg_offset && offset + w >= reg_offset + reg_width) into = (r.b >> (8 * (reg_offset - offset))) & (reg_width == 4 ? 0xFFFFFFFFu : 0xFFFFu);
        };
        part(8, 2, timer[channel]), part(10, 2, loop[channel]), part(12, 4, length[channel]);
        if (offset < 4) {   // SOUNDxCNT: the program writes it in pieces (the SDK stores the word, then sets the start bit with a byte store)
            const bool was_started = (cnt[channel] & 0x80000000u) != 0;
            for (u32 i = 0; i < w && offset + i < 4; ++i) cnt[channel] = (cnt[channel] & ~(0xFFu << (8 * (offset + i)))) | (((r.b >> (8 * i)) & 0xFF) << (8 * (offset + i)));
            if (!was_started && (cnt[channel] & 0x80000000u)) notes.push_back({r.step, channel, cnt[channel], timer[channel], loop[channel], length[channel]});
        }
    }
    return notes;
}

bool sequencer_comparison(JsonWriter& j, const std::vector<SoundLogRecord>& ours_log, const std::vector<SoundLogRecord>& theirs_log, u64 up_to_step) {
    auto limit = [&](std::vector<ByteWrite> w) {
        while (!w.empty() && w.back().step > up_to_step) w.pop_back();
        return w;
    };
    const std::vector<ByteWrite> a = limit(byte_writes(ours_log, false)), b = limit(byte_writes(theirs_log, true));
    const std::vector<Burst> ba = bursts_of(a, 32), bb = bursts_of(b, 32);
    j.key("sequencer_register_writes").begin_object();
    j.field("ours_bytes", static_cast<u64>(a.size())).field("melonds_bytes", static_cast<u64>(b.size())).field("compared_up_to_step", up_to_step).field("bursts_ours", static_cast<u64>(ba.size())).field("bursts_melonds", static_cast<u64>(bb.size()));
    // Timing inside a sequencer tick: how many mixer steps (30.5 us) a burst of register writes spans.
    std::vector<s64> ours_len, theirs_len;
    for (const Burst& x : ba) ours_len.push_back(x.end_step - x.start_step);
    for (const Burst& y : bb) theirs_len.push_back(y.end_step - y.start_step);
    write_percentiles(j, "burst_length_ours_in_steps", ours_len);
    write_percentiles(j, "burst_length_melonds_in_steps", theirs_len);
    // The notes, channel by channel.
    const std::vector<Note> na = notes_of(ours_log, false, up_to_step), nb = notes_of(theirs_log, true, up_to_step);
    j.field("channel_starts_ours", static_cast<u64>(na.size())).field("channel_starts_melonds", static_cast<u64>(nb.size()));
    j.key("channel_starts_by_channel").begin_array();
    u64 matched_total = 0;
    std::vector<s64> offsets;
    std::vector<std::string> unmatched_examples;
    for (u32 channel = 0; channel < 16; ++channel) {
        std::vector<Note> x, y;
        for (const Note& n : na) if (n.channel == channel) x.push_back(n);
        for (const Note& n : nb) if (n.channel == channel) y.push_back(n);
        u64 matched = 0;
        for (size_t i = 0, k = 0; i < x.size() && k < y.size();) {
            if (x[i] == y[k]) {
                ++matched;
                offsets.push_back(static_cast<s64>(y[k].step) - static_cast<s64>(x[i].step));
                ++i, ++k;
                continue;
            }
            bool found = false;
            for (size_t d = 1; d <= 16 && !found; ++d) {
                if (i + d < x.size() && x[i + d] == y[k]) i += d, found = true;
                else if (k + d < y.size() && x[i] == y[k + d]) k += d, found = true;
            }
            if (!found) {
                if (unmatched_examples.size() < 4) unmatched_examples.push_back(std::format("channel {}: ours cnt {:08x} timer {:04x} loop {} len {} at step {}; melonDS cnt {:08x} timer {:04x} loop {} len {} at step {}", channel, x[i].cnt, x[i].timer, x[i].loop, x[i].length, x[i].step, y[k].cnt, y[k].timer, y[k].loop, y[k].length, y[k].step));
                ++i, ++k;
            }
        }
        matched_total += matched;
        j.begin_object().field("channel", channel).field("ours", static_cast<u64>(x.size())).field("melonds", static_cast<u64>(y.size())).field("equal_in_order", matched).end_object();
    }
    j.end_array();
    j.field("channel_starts_equal_in_order_total", matched_total);
    write_percentiles(j, "melonds_step_minus_ours_at_equal_starts", offsets);
    // The channel the SDK picks depends on which notes are still sounding, so the two runs are also compared without it: every start with a counterpart (the same SOUNDxCNT but for the channel,
    // timer, loop start and length) within a few steps of where the median offset puts it.
    if (!offsets.empty()) {
        std::sort(offsets.begin(), offsets.end());
        const s64 median = offsets[offsets.size() / 2];
        std::vector<bool> used(nb.size(), false);
        u64 with_counterpart = 0, near_exact = 0;
        std::vector<std::string> alone;
        for (const Note& n : na) {
            bool found = false;
            for (size_t k = 0; k < nb.size() && !found; ++k) {
                if (used[k] || nb[k].cnt != n.cnt || nb[k].timer != n.timer || nb[k].loop != n.loop || nb[k].length != n.length) continue;
                const s64 d = static_cast<s64>(nb[k].step) - static_cast<s64>(n.step) - median;
                if (d >= -4 && d <= 4) used[k] = found = true, ++with_counterpart, near_exact += d == 0;
            }
            if (!found && alone.size() < 3) alone.push_back(std::format("channel {} cnt {:08x} timer {:04x} loop {} len {} at step {}", n.channel, n.cnt, n.timer, n.loop, n.length, n.step));
        }
        j.field("median_offset_steps_melonds_after_ours", median).field("starts_with_a_counterpart_within_4_steps_any_channel", with_counterpart).field("of_which_at_exactly_the_median_offset", near_exact);
        j.key("starts_of_ours_without_a_counterpart_examples").begin_array();
        for (const std::string& e : alone) j.value(e);
        j.end_array();
    }
    j.key("first_starts_that_differ").begin_array();
    for (const std::string& e : unmatched_examples) j.value(e);
    j.end_array();
    j.end_object();
    return true;
}

}  // namespace

int command_sound(const InstallPaths& paths, const SoundOptions& o, JsonWriter& result) {
    if (!o.check && !o.scenario_steps) fail("sound needs --check or --scenario n");
    const fs::path log_file = o.log.empty() ? paths.local / "sound" / "ours.log" : utf8_path(o.log);
    if (o.scenario_steps) {
        write_sound_log(log_file, make_scenario(o.scenario_steps, o.seed, o.melonds_rules), o.melonds_rules ? kSoundLogMelonRules : 0);
        result.field("scenario_log", display(log_file)).field("steps", o.scenario_steps).field("seed", o.seed);
        if (!o.check) return 0;
    }
    u32 log_flags = 0;
    const std::vector<SoundLogRecord> log = read_sound_log(log_file, &log_flags);
    const bool recorded_with_melon_rules = (log_flags & kSoundLogMelonRules) != 0;
    u64 writes = 0, reads = 0, capture_writes = 0, outputs = 0;
    for (const SoundLogRecord& r : log) {
        if (r.step != outputs + 1) fail("sound log record out of order at step {}", r.step);
        writes += r.kind() == kLogWrite, reads += r.kind() == kLogRead, capture_writes += r.kind() == kLogCaptureWrite, outputs += r.kind() == kLogOutput;
    }
    if (!outputs || log.back().kind() == kLogRead || log.back().kind() == kLogCaptureWrite) fail("sound log has no complete final mixer step");
    result.key("log").begin_object().field("file", display(log_file)).field("register_writes", writes).field("words_read_by_the_mixer", reads).field("words_written_by_capture", capture_writes).field("steps", outputs).end_object();
    bool ok = true;
    // 1. The log is complete and the mixer deterministic: replaying it with the rules the run used reproduces the recorded outputs, with no memory request or capture write differing.
    std::vector<u32> recorded(outputs, 0);
    for (const SoundLogRecord& r : log)
        if (r.kind() == kLogOutput && r.step >= 1 && r.step <= outputs) recorded[r.step - 1] = r.a | (r.b << 16);
    result.field("recorded_with", recorded_with_melon_rules ? "melonDS's rules" : "GBATEK's rules");
    const Replay standard = replay(log, {});
    const Replay melon = replay(log, melonds_quirks());
    const Replay& same = recorded_with_melon_rules ? melon : standard;
    const Diff self = compare(same.outputs, recorded);
    write_diff(result, "replay_against_the_recorded_run", self, same.steps);
    result.field("replay_memory_requests_not_as_recorded", same.read_mismatches).field("replay_capture_writes_not_as_recorded", same.capture_mismatches);
    ok = ok && self.differing == 0 && same.read_mismatches == 0 && same.capture_mismatches == 0;
    if (!same.first_mismatch.empty()) result.field("first_replay_mismatch", same.first_mismatch);
    // 2. Against melonDS: its SPU driven by the same register writes at the same steps, reading the same words.
    const Diff rules = compare(standard.outputs, melon.outputs);
    write_diff(result, "ours_gbatek_rules_against_ours_with_melonds_rules", rules, same.steps);
    write_hits(result, standard.hits);
    if (!o.theirs.empty()) {
        const std::vector<u8> bytes = read_file(utf8_path(o.theirs));
        if (bytes.empty() || bytes.size() % sizeof(u32)) fail("empty or partial stereo sample in reference output");
        std::vector<u32> theirs(bytes.size() / 4);
        std::memcpy(theirs.data(), bytes.data(), theirs.size() * 4);
        const Diff to_compat = compare(melon.outputs, theirs);
        const Diff to_gbatek = compare(standard.outputs, theirs);
        write_diff(result, "melonds_rules_against_melonds_spu", to_compat, theirs.size());
        write_diff(result, "gbatek_rules_against_melonds_spu", to_gbatek, theirs.size());
        // Every sample that differs from melonDS under GBATEK's rules must be a step where our two rule sets differ too.
        u64 unexplained = std::max(theirs.size(), standard.outputs.size()) - std::min(theirs.size(), standard.outputs.size());
        for (size_t i = 0; i < theirs.size() && i < same.outputs.size(); ++i)
            if (standard.outputs[i] != theirs[i] && melon.outputs[i] == standard.outputs[i]) ++unexplained;
        result.field("gbatek_differences_not_explained_by_a_rule", unexplained);
        // Which rule explains how much: GBATEK's rules with one rule changed to melonDS's, against melonDS's SPU.
        result.key("differences_left_when_one_rule_follows_melonds").begin_object();
        for (const auto& [name, member] : kRules) {
            SpuQuirks q;
            q.*member = true;
            const Replay one = replay(log, q);
            result.field(name, compare(one.outputs, theirs).differing);
        }
        result.end_object();
        ok = ok && to_compat.differing == 0 && unexplained == 0;
    }
    // The control: a check that cannot fail proves nothing. Our outputs against themselves one step late differ wherever the sound is moving.
    if (same.outputs.size() > 2) {
        std::vector<u32> shifted(same.outputs.begin() + 1, same.outputs.end());
        const Diff control = compare(std::vector<u32>(same.outputs.begin(), same.outputs.end() - 1), shifted);
        result.field("control_outputs_against_themselves_one_step_late_differ_in", control.differing);
        ok = ok && (control.differing > 0 || outputs < 1000);
    }
    if (!o.their_writes.empty()) {
        const std::vector<SoundLogRecord> theirs = read_sound_log(utf8_path(o.their_writes));
        // The comparison covers the steps both emulators ran.
        u32 their_last = 0;
        for (const SoundLogRecord& r : theirs) their_last = std::max(their_last, r.step);
        u64 limit = std::min<u64>(outputs, their_last);
        if (o.frames) limit = std::min<u64>(limit, o.frames * 560190 / 1024);
        sequencer_comparison(result, log, theirs, limit);
    }
    result.field("ok", ok);
    std::println(stderr, "sound --check: {} steps replayed; against the recorded run {} differing; melonDS rules vs GBATEK rules {} differing{}", same.steps, self.differing, rules.differing, o.theirs.empty() ? "" : "; compared with melonDS's SPU");
    return ok ? 0 : 1;
}

}  // namespace ndogs
