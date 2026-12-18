#pragma once
// The input-script format (tests/README-input-script.txt, version 1): buttons, stylus strokes, the lid and waits in video frames, for headless runs (nintendogs-tool run --script) and
// for the melonDS frame harness (tools/melonds-frames), which includes this header and nothing else of the project. So it uses only the standard library and throws
// std::runtime_error, naming the file and the line, for what it rejects.
//
// Time is counted in video frames from 1; an event is applied at the start of its frame (scanline 0, unless `line` says otherwise). The script is read as a list of edits to the
// input state, stably sorted by time; each distinct time then yields one event holding the whole state (buttons, stylus, lid) after the edits made at that time, in the order written.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <charconv>
#include <string_view>
#include <format>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ndogs::input_script {

// Leave room for both the expanded edits and the sorted state changes.
inline constexpr std::size_t kMaxScriptBytes = 16u << 20;
inline constexpr std::size_t kMaxEdits = 2u << 20;

struct Event {
    std::uint64_t frame = 1;
    std::uint32_t line = 0;
    std::uint16_t keys = 0x03FF;   // KEYINPUT bits 0-9 after the event (0: pressed)
    std::uint8_t ext = 0x03;       // EXTKEYIN bits 0-1 (X, Y; 0: pressed)
    bool pen = false;              // the stylus is down
    std::uint8_t pen_x = 0, pen_y = 0;
    bool lid_closed = false;
};

// A microphone event (`clip`, `blow`): applied at the start of its frame, or at scanline `line`.
struct MicEvent {
    std::uint64_t frame = 1;
    std::uint32_t line = 0;
    bool blow = false;
    std::string file;              // clip: the WAV (16-bit PCM, mono or stereo, any rate) played into the microphone from that moment
    float gain = 1.0f;             // clip: a factor on the samples; blow: the level (a fraction of the host's full scale)
    std::uint64_t frames = 0;      // blow: how long
};

struct Script {
    std::string file;
    std::vector<MicEvent> mic_events;                        // sorted by (frame, line)
    std::vector<Event> events;                               // sorted by (frame, line); each holds the whole input state after it
    std::vector<std::pair<std::uint64_t, std::string>> marks;   // `mark NAME`: the frame the cursor was at
    std::uint64_t last_frame = 0;                            // the frame of the last event
};

namespace detail {

// The KEYINPUT bit of each button (GBATEK, DS Keypad Input); X and Y are EXTKEYIN bits 0 and 1.
inline int key_bit(const std::string& name, bool& ext) {
    static const char* const names[10] = {"a", "b", "select", "start", "right", "left", "up", "down", "r", "l"};
    ext = false;
    for (int i = 0; i < 10; ++i)
        if (name == names[i]) return i;
    if (name == "x") { ext = true; return 0; }
    if (name == "y") { ext = true; return 1; }
    return -1;
}

enum class Kind { key, stylus, lid };

struct Edit {
    std::uint64_t frame = 1;
    std::uint32_t line = 0;
    Kind kind = Kind::key;
    bool ext = false;          // key: an EXTKEYIN button
    int bit = 0;               // key: the bit
    bool on = false;           // key: pressed; stylus: down; lid: closed
    int x = 0, y = 0;          // stylus position (kept when `up`)
};

}  // namespace detail

// Parses the text of a script; `name` is used in messages.
inline Script parse(const std::string& text, const std::string& name) {
    using namespace detail;
    if (text.size() > kMaxScriptBytes) throw std::runtime_error(name + ": input script too large");
    Script script;
    script.file = name;
    std::vector<Edit> edits;
    std::uint64_t cursor = 1;
    std::uint32_t line_cursor = 0;
    bool header = false;
    std::istringstream in(text);
    std::string raw;
    int number = 0;
    std::string where;
    auto bad = [&](const std::string& what) { throw std::runtime_error(std::format("{}: {}", where, what)); };
    auto num = [&](const std::string& t, long long lo, long long hi, const char* what) {
        std::string_view field(t);
        const bool hex = field.starts_with("0x");
        if (hex) field.remove_prefix(2);
        long long v = 0;
        const auto [p, ec] = std::from_chars(field.data(), field.data() + field.size(), v, hex ? 16 : 10);
        if (ec != std::errc{} || p != field.data() + field.size() || v < lo || v > hi) bad(std::format("{} '{}' is not a number from {} to {}", what, t, lo, hi));
        return v;
    };
    auto level = [&](const std::string& t) {
        float v = 0;
        const auto [p, ec] = std::from_chars(t.data(), t.data() + t.size(), v);
        if (ec != std::errc{} || p != t.data() + t.size()) bad("invalid microphone level");
        return v;
    };
    auto append = [&](const Edit& e) {
        if (edits.size() == kMaxEdits) bad("too many expanded input events");
        edits.push_back(e);
    };
    auto add_key = [&](const std::string& key, bool down, std::uint64_t frame) {
        Edit e;
        e.frame = frame, e.line = line_cursor, e.kind = Kind::key, e.on = down;
        e.bit = key_bit(key, e.ext);
        if (e.bit < 0) bad(std::format("'{}' is not a button (a b select start right left up down r l x y)", key));
        append(e);
    };
    auto add_stylus = [&](bool down, int x, int y, std::uint64_t frame) {
        Edit e;
        e.frame = frame, e.line = line_cursor, e.kind = Kind::stylus, e.on = down, e.x = x, e.y = y;
        append(e);
    };
    while (std::getline(in, raw)) {
        ++number;
        where = std::format("{}:{}", name, number);
        if (raw.find('\0') != std::string::npos) bad("unexpected null character");
        if (const std::size_t hash = raw.find('#'); hash != std::string::npos) raw.resize(hash);
        std::istringstream words(raw);
        std::vector<std::string> w, raw_words;   // lower-cased words, and the words as written (file names keep their case)
        for (std::string t; words >> t;) {
            if (raw_words.size() == 6) bad("too many arguments");
            raw_words.push_back(t);
            for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            w.push_back(t);
        }
        if (w.empty()) continue;
        if (!header) {
            if (w.size() != 2 || w[0] != "ndogs-input-script" || w[1] != "1") bad("the first line must be 'ndogs-input-script 1'");
            header = true;
            continue;
        }
        const std::string& c = w[0];
        auto need = [&](std::size_t n) {
            if (w.size() != n) bad(std::format("'{}' takes {} argument(s)", c, n - 1));
        };
        if (c == "wait") {
            need(2);
            cursor += static_cast<std::uint64_t>(num(w[1], 0, 1000000, "the frame count"));
        } else if (c == "at") {
            need(2);
            const auto f = static_cast<std::uint64_t>(num(w[1], 1, 100000000, "the frame"));
            if (f < cursor) bad(std::format("'at {}' goes back from frame {}", f, cursor));
            cursor = f;
        } else if (c == "line") {
            need(2);
            line_cursor = static_cast<std::uint32_t>(num(w[1], 0, 262, "the scanline"));
        } else if (c == "key") {
            need(3);
            if (w[1] != "down" && w[1] != "up") bad("'key' is followed by down or up");
            add_key(w[2], w[1] == "down", cursor);
        } else if (c == "press") {
            if (w.size() != 2 && w.size() != 3) bad("'press KEY [frames]'");
            const std::uint64_t n = w.size() == 3 ? static_cast<std::uint64_t>(num(w[2], 1, 100000, "the frame count")) : 3;
            add_key(w[1], true, cursor);
            add_key(w[1], false, cursor + n);
        } else if (c == "touch") {
            if (w.size() < 2) bad("'touch down X Y', 'touch move X Y' or 'touch up'");
            if (w[1] == "up") {
                need(2);
                add_stylus(false, 0, 0, cursor);
            } else if (w[1] == "down" || w[1] == "move") {
                need(4);
                add_stylus(true, static_cast<int>(num(w[2], 0, 255, "X")), static_cast<int>(num(w[3], 0, 191, "Y")), cursor);
            } else {
                bad("'touch' is followed by down, move or up");
            }
        } else if (c == "tap") {
            if (w.size() != 3 && w.size() != 4) bad("'tap X Y [frames]'");
            const int x = static_cast<int>(num(w[1], 0, 255, "X")), y = static_cast<int>(num(w[2], 0, 191, "Y"));
            const std::uint64_t n = w.size() == 4 ? static_cast<std::uint64_t>(num(w[3], 1, 100000, "the frame count")) : 3;
            add_stylus(true, x, y, cursor);
            add_stylus(false, 0, 0, cursor + n);
        } else if (c == "drag") {
            need(6);
            const long long x0 = num(w[1], 0, 255, "X"), y0 = num(w[2], 0, 191, "Y"), x1 = num(w[3], 0, 255, "X"), y1 = num(w[4], 0, 191, "Y");
            const long long n = num(w[5], 1, 100000, "the frame count");
            for (long long i = 0; i <= n; ++i)   // one position a frame: down at the start, the end after n frames, up one frame later
                add_stylus(true, static_cast<int>(x0 + (x1 - x0) * i / n), static_cast<int>(y0 + (y1 - y0) * i / n), cursor + static_cast<std::uint64_t>(i));
            add_stylus(false, 0, 0, cursor + static_cast<std::uint64_t>(n) + 1);
        } else if (c == "lid") {
            need(2);
            if (w[1] != "open" && w[1] != "close") bad("'lid open' or 'lid close'");
            Edit e;
            e.frame = cursor, e.line = line_cursor, e.kind = Kind::lid, e.on = w[1] == "close";
            append(e);
        } else if (c == "mark") {
            need(2);
            script.marks.emplace_back(cursor, w[1]);
        } else if (c == "clip") {
            if (w.size() != 2 && w.size() != 3) bad("'clip FILE.wav [gain]'");
            MicEvent e;
            e.frame = cursor, e.line = line_cursor, e.file = raw_words.size() > 1 ? raw_words[1] : w[1];
            if (w.size() == 3) e.gain = level(w[2]);
            if (!(e.gain > 0.0f && e.gain <= 8.0f)) bad("the gain of a clip is a number above 0 and up to 8");
            script.mic_events.push_back(e);
        } else if (c == "blow") {
            if (w.size() != 2 && w.size() != 3) bad("'blow FRAMES [level]'");
            MicEvent e;
            e.frame = cursor, e.line = line_cursor, e.blow = true;
            e.frames = static_cast<std::uint64_t>(num(w[1], 1, 100000, "the frame count"));
            if (w.size() == 3) e.gain = level(w[2]);
            if (!(e.gain > 0.0f && e.gain <= 1.0f)) bad("the level of a blow is a number above 0 and up to 1");
            script.mic_events.push_back(e);
        } else if (c == "mic" || c == "voice") {
            bad("use 'clip FILE.wav [gain]' to play a recording into the microphone, or 'blow FRAMES [level]'");
        } else {
            bad(std::format("unknown command '{}'", c));
        }
    }
    if (!header) throw std::runtime_error(std::format("{}: empty: the first line must be 'ndogs-input-script 1'", name));
    std::stable_sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return a.frame != b.frame ? a.frame < b.frame : a.line < b.line; });
    Event state;
    int last_x = 0, last_y = 0;
    for (std::size_t i = 0; i < edits.size();) {
        const std::uint64_t frame = edits[i].frame;
        const std::uint32_t line = edits[i].line;
        for (; i < edits.size() && edits[i].frame == frame && edits[i].line == line; ++i) {
            const Edit& e = edits[i];
            switch (e.kind) {
                case Kind::key:
                    if (e.ext) state.ext = static_cast<std::uint8_t>(e.on ? (state.ext & ~(1u << e.bit)) : (state.ext | (1u << e.bit)));
                    else state.keys = static_cast<std::uint16_t>(e.on ? (state.keys & ~(1u << e.bit)) : (state.keys | (1u << e.bit)));
                    break;
                case Kind::stylus:
                    state.pen = e.on;
                    if (e.on) last_x = e.x, last_y = e.y;
                    state.pen_x = static_cast<std::uint8_t>(last_x), state.pen_y = static_cast<std::uint8_t>(last_y);
                    break;
                case Kind::lid: state.lid_closed = e.on; break;
            }
        }
        state.frame = frame, state.line = line;
        script.events.push_back(state);
    }
    std::stable_sort(script.mic_events.begin(), script.mic_events.end(), [](const MicEvent& a, const MicEvent& b) { return a.frame != b.frame ? a.frame < b.frame : a.line < b.line; });
    script.last_frame = script.events.empty() ? 0 : script.events.back().frame;
    if (!script.mic_events.empty()) script.last_frame = std::max(script.last_frame, script.mic_events.back().frame);
    return script;
}

}  // namespace ndogs::input_script
