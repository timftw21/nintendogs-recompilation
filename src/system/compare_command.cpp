#include "system/compare_command.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <sstream>

#include "common/file.h"
#include "common/frame_list.h"
#include "common/json_read.h"
#include "graphics/png.h"

namespace ndogs {

namespace {

constexpr u32 kW = 256, kH = 192;
using Image = std::vector<u32>;   // RGBA8, R in the low byte

struct Mask {
    int screen = 0;   // 0 top, 1 bottom
    int x = 0, y = 0, w = 0, h = 0;
    std::string why;
};

struct Hashes {
    std::string top, bottom;
    bool operator==(const Hashes&) const = default;
};
using HashTable = std::map<u64, Hashes>;

std::string hash_image(const Image& image) {   // FNV-1a over the RGB bytes: what run --frame-hashes and tools/melonds-frames write
    u64 h = 0xCBF29CE484222325ull;
    for (u32 p : image)
        for (int shift : {0, 8, 16}) h = (h ^ ((p >> shift) & 0xFF)) * 0x100000001B3ull;
    return std::format("{:016x}", h);
}

bool load_screen(const fs::path& file, Image& image) {
    u32 w = 0, h = 0;
    if (!read_png(file, w, h, image)) return false;
    if (w != kW || h != kH) fail("{}: {}x{}, a screen is {}x{}", display(file), w, h, kW, kH);
    return true;
}

HashTable load_hashes(const fs::path& file) {
    HashTable table;
    if (!fs::exists(file)) return table;
    const std::vector<u8> bytes = read_file(file);
    std::istringstream in(std::string(bytes.begin(), bytes.end()));
    std::string line;
    std::getline(in, line);
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string frame, top, bottom;
        if (words >> frame >> top >> bottom) table[std::strtoull(frame.c_str(), nullptr, 10)] = {top, bottom};
    }
    return table;
}

struct ScreenDiff {
    u32 total = kW * kH, masked = 0, differing = 0, max_delta = 0;
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
    Image picture;   // ours dimmed, differences red, masked pixels blue
};

ScreenDiff diff_screens(const Image& ours, const Image& reference, const std::vector<Mask>& masks, int screen, int tolerance) {
    ScreenDiff d;
    d.picture.resize(kW * kH);
    for (u32 y = 0; y < kH; ++y)
        for (u32 x = 0; x < kW; ++x) {
            const u32 i = y * kW + x;
            bool masked = false;
            for (const Mask& m : masks)
                if (m.screen == screen && static_cast<int>(x) >= m.x && static_cast<int>(x) < m.x + m.w && static_cast<int>(y) >= m.y && static_cast<int>(y) < m.y + m.h) masked = true;
            u32 delta = 0;
            for (int shift : {0, 8, 16}) {
                const int a = static_cast<int>((ours[i] >> shift) & 0xFF), b = static_cast<int>((reference[i] >> shift) & 0xFF);
                delta = std::max<u32>(delta, static_cast<u32>(std::abs(a - b)));
            }
            const u32 r = ours[i] & 0xFF, g = (ours[i] >> 8) & 0xFF, b = (ours[i] >> 16) & 0xFF;
            const u32 luma = (r + g + b) / 3 / 3 + 24;
            if (masked) {
                ++d.masked;
                d.picture[i] = 0xFF000000u | (std::min<u32>(255, luma + 96) << 16) | (luma << 8) | luma;
            } else if (delta > static_cast<u32>(tolerance)) {
                ++d.differing;
                d.max_delta = std::max(d.max_delta, delta);
                d.x0 = std::min(d.x0, static_cast<int>(x)), d.y0 = std::min(d.y0, static_cast<int>(y));
                d.x1 = std::max(d.x1, static_cast<int>(x)), d.y1 = std::max(d.y1, static_cast<int>(y));
                d.picture[i] = 0xFF0000FFu;
            } else {
                d.picture[i] = 0xFF000000u | (luma << 16) | (luma << 8) | luma;
            }
        }
    return d;
}

// ours | reference | difference, top screen above bottom screen.
void write_triptych(const fs::path& file, const Image* ours[2], const Image* ref[2], const ScreenDiff diff[2]) {
    const u32 gap = 4, w = 3 * kW + 2 * gap, h = 2 * kH + gap;
    if (static_cast<u64>(w) * h * 4 >= (1ull << 30)) fail("contact sheet exceeds the 1 GiB memory limit");
    Image sheet(static_cast<size_t>(w) * h, 0xFF606060u);
    auto blit = [&](const Image& src, u32 ox, u32 oy) {
        for (u32 y = 0; y < kH; ++y)
            for (u32 x = 0; x < kW; ++x) sheet[(oy + y) * w + ox + x] = src[y * kW + x];
    };
    for (int s = 0; s < 2; ++s) {
        const u32 oy = s * (kH + gap);
        blit(*ours[s], 0, oy), blit(*ref[s], kW + gap, oy), blit(diff[s].picture, 2 * (kW + gap), oy);
    }
    write_png(file, w, h, sheet.data());
}

void write_diff_json(JsonWriter& j, const ScreenDiff& d, const char* name, const std::string& image) {
    j.begin_object().field("screen", name).field("pixels", d.total).field("masked", d.masked).field("differing", d.differing).field("max_channel_delta", d.max_delta);
    if (d.differing) j.key("bounding_box").begin_array().value(d.x0).value(d.y0).value(d.x1).value(d.y1).end_array();
    if (!image.empty()) j.field("image", image);
    j.end_object();
}

struct Scene {
    std::string id, scene, directory, script;
    u64 frame = 0, lo = 1, hi = 0;
    int tolerance = 0, sequence = 4;
    long offset = 0;   // the offset (ours minus the reference) the scene is expected near, to break ties between identical frames
    std::vector<Mask> masks;
};

std::vector<Scene> read_scenes(const fs::path& refs) {
    const std::vector<u8> bytes = read_file(refs);
    const JsonValue doc = parse_json(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    std::vector<Scene> scenes;
    std::set<std::string> ids;
    auto integer = [](double n, int lo, int hi) {
        if (!(n >= lo && n <= hi && std::trunc(n) == n)) fail("invalid integer {} in reference catalogue", n);
        return static_cast<int>(n);
    };
    for (const JsonValue& e : doc.list("references")) {
        Scene s;
        s.id = e.str("id"), s.scene = e.str("scene");
        if (s.id.empty() || s.id.find_first_of("/\\:") != std::string::npos || !ids.insert(s.id).second)
            fail("invalid or duplicate reference id '{}'", s.id);
        const JsonValue* inputs = e.find("inputs");
        if (inputs) s.script = inputs->str("script");
        const JsonValue* ref = e.find("reference");
        if (!ref) fail("{}: reference '{}' has no \"reference\" (the frame and the directory of the melonDS images)", display(refs), s.id);
        s.frame = integer(ref->num("frame"), 1, INT32_MAX), s.directory = ref->str("directory");
        if (!s.frame || s.directory.empty()) fail("{}: reference '{}': \"reference\" needs a frame and a directory", display(refs), s.id);
        if (const JsonValue* ours = e.find("ours")) {
            const auto& w = ours->list("search");
            if (!w.empty()) {
                if (w.size() != 2) fail("invalid search window for '{}'", s.id);
                s.lo = integer(w[0].number, 1, INT32_MAX);
                s.hi = integer(w[1].number, static_cast<int>(s.lo), INT32_MAX);
            }
            s.offset = integer(ours->num("offset"), INT32_MIN, INT32_MAX);
            s.sequence = integer(ours->num("sequence", 4), 0, INT32_MAX / 2);
        }
        s.tolerance = integer(e.num("tolerance"), 0, 255);
        for (const JsonValue& m : e.list("masks")) {
            Mask k;
            if (m.str("screen") != "top" && m.str("screen") != "bottom") fail("unknown mask screen for '{}'", s.id);
            k.screen = m.str("screen") == "bottom" ? 1 : 0;
            k.x = integer(m.num("x"), 0, kW - 1), k.y = integer(m.num("y"), 0, kH - 1);
            k.w = integer(m.num("w"), 1, kW - k.x), k.h = integer(m.num("h"), 1, kH - k.y);
            k.why = m.str("why");
            s.masks.push_back(k);
        }
        scenes.push_back(std::move(s));
    }
    return scenes;
}

std::string frame_file(u64 frame, const char* screen) { return std::format("frame_{:06}_{}.png", frame, screen); }

int compare_pair(const CompareOptions& o, const fs::path& out, JsonWriter& result) {
    if (o.tolerance < 0 || o.tolerance > 255) fail("--tolerance must be between 0 and 255");
    Image a, b;
    if (!load_screen(utf8_path(o.images[0]), a)) fail("cannot read {}", o.images[0]);
    if (!load_screen(utf8_path(o.images[1]), b)) fail("cannot read {}", o.images[1]);
    std::vector<Mask> masks;
    if (!o.rect.empty()) {
        // Only the rectangle counts: the four strips around it are masked.
        int x = 0, y = 0, w = 0, h = 0;
        std::istringstream values(o.rect);
        char a1, a2, a3;
        if (!(values >> x >> a1 >> y >> a2 >> w >> a3 >> h) || values.peek() != EOF || a1 != ',' || a2 != ',' || a3 != ',' ||
            w <= 0 || h <= 0 || x < 0 || y < 0 || x > static_cast<int>(kW) - w || y > static_cast<int>(kH) - h)
            fail_usage("--rect wants x,y,w,h inside 256x192, not '{}'", o.rect);
        const int W = static_cast<int>(kW), H = static_cast<int>(kH);
        masks.push_back({0, 0, 0, W, y, "outside --rect"});
        masks.push_back({0, 0, y + h, W, H - (y + h), "outside --rect"});
        masks.push_back({0, 0, y, x, h, "outside --rect"});
        masks.push_back({0, x + w, y, W - (x + w), h, "outside --rect"});
    }
    ScreenDiff d = diff_screens(a, b, masks, 0, o.tolerance);
    fs::create_directories(out);
    const fs::path file = out / "diff.png";
    write_png(file, kW, kH, d.picture.data());
    result.key("comparison");
    write_diff_json(result, d, "image", display(file));
    result.field("tolerance", o.tolerance).field("match", d.differing == 0);
    return d.differing == 0 ? 0 : 1;
}

int compare_catalogue(const InstallPaths& paths, const CompareOptions& o, const fs::path& out, JsonWriter& result) {
    const fs::path refs = o.refs.empty() ? paths.knowledge / "references.json" : utf8_path(o.refs);
    if (o.ours.empty()) fail("compare --refs needs --ours (the directory of our run's frames.tsv and screenshots)");
    const fs::path ours_dir = utf8_path(o.ours);
    const HashTable ours = load_hashes(ours_dir / "frames.tsv");
    if (ours.empty()) fail("{}: no frames.tsv: run with --frame-hashes {}", display(ours_dir), display(ours_dir / "frames.tsv"));
    std::set<std::string> only;
    for (size_t at = 0; at < o.scenes.size();) {
        size_t end = o.scenes.find(',', at);
        if (end == std::string::npos) end = o.scenes.size();
        only.insert(o.scenes.substr(at, end - at));
        at = end + 1;
    }
    fs::create_directories(out);
    std::set<std::string> missing = only;
    int worst = 0;
    u32 matched = 0, total = 0;
    result.field("catalogue", display(refs)).field("ours", display(ours_dir)).key("scenes").begin_array();
    for (const Scene& s : read_scenes(refs)) {
        if (!only.empty() && !only.contains(s.id)) continue;
        if (!o.script.empty() && s.script != o.script) continue;
        missing.erase(s.id);
        ++total;
        result.begin_object().field("id", s.id).field("scene", s.scene);
        const fs::path ref_dir = utf8_path(s.directory);
        Image ref_img[2];
        if (!load_screen(ref_dir / frame_file(s.frame, "top"), ref_img[0]) || !load_screen(ref_dir / frame_file(s.frame, "bottom"), ref_img[1])) {
            result.field("status", "reference image missing").field("reference_frame", s.frame).end_object();
            worst = 1;
            continue;
        }
        const Hashes want{hash_image(ref_img[0]), hash_image(ref_img[1])};
        const HashTable ref_table = load_hashes(ref_dir / "frames.tsv");
        const u64 hi = s.hi ? s.hi : ours.rbegin()->first;
        // The frames of our run whose two screens equal the reference's, then the one whose neighbours agree best: a steady scene matches over a run of frames, an animated one in one place.
        struct Candidate { u64 frame; int agree; };
        std::vector<Candidate> candidates;
        for (auto it = ours.lower_bound(s.lo); it != ours.end() && it->first <= hi; ++it) {
            const u64 f = it->first;
            if (!(it->second == want)) continue;
            int agree = 0;
            for (int k = -s.sequence; k <= s.sequence; ++k) {
                const auto a = ours.find(f + static_cast<u64>(static_cast<long>(k))), b = ref_table.find(s.frame + static_cast<u64>(static_cast<long>(k)));
                if (a != ours.end() && b != ref_table.end() && a->second == b->second) ++agree;
            }
            candidates.push_back({f, agree});
        }
        u64 chosen = 0;
        std::string how;
        if (!candidates.empty()) {
            std::stable_sort(candidates.begin(), candidates.end(), [&](const Candidate& a, const Candidate& b) {
                if (a.agree != b.agree) return a.agree > b.agree;
                const s64 target = static_cast<s64>(s.frame) + s.offset;
                const s64 da = std::abs(static_cast<s64>(a.frame) - target), db = std::abs(static_cast<s64>(b.frame) - target);
                return da != db ? da < db : a.frame < b.frame;
            });
            chosen = candidates.front().frame;
            how = "identical frame";
            result.field("alignment", "identical frame hashes").field("candidates", candidates.size()).field("neighbours_agreeing", candidates.front().agree).field("neighbours_compared", 2 * s.sequence + 1);
        } else {
            // No frame of ours equals it: the nearest by pixels among the images we have in the window.
            u32 best = ~0u;
            for (auto it = ours.lower_bound(s.lo); it != ours.end() && it->first <= hi; ++it) {
                const u64 f = it->first;
                Image t, b;
                if (!load_screen(ours_dir / frame_file(f, "top"), t) || !load_screen(ours_dir / frame_file(f, "bottom"), b)) continue;
                if (!(it->second == Hashes{hash_image(t), hash_image(b)})) continue;
                const u32 n = diff_screens(t, ref_img[0], s.masks, 0, s.tolerance).differing + diff_screens(b, ref_img[1], s.masks, 1, s.tolerance).differing;
                if (n < best) best = n, chosen = f;
            }
            if (!chosen) {
                result.field("status", "no matching pair of screenshots and frame hashes in this window").field("window", std::format("{}-{}", s.lo, hi)).end_object();
                worst = 1;
                continue;
            }
            how = "nearest by pixels";
            result.field("alignment", "no identical frame; the nearest by differing pixels");
        }
        Image mine[2];
        if (!load_screen(ours_dir / frame_file(chosen, "top"), mine[0]) || !load_screen(ours_dir / frame_file(chosen, "bottom"), mine[1])) {
            result.field("status", "our image missing").field("our_frame", chosen).end_object();
            worst = 1;
            continue;
        }
        if (!(ours.at(chosen) == Hashes{hash_image(mine[0]), hash_image(mine[1])})) {
            result.field("status", "screenshots disagree with frames.tsv").field("our_frame", chosen).end_object();
            worst = 1;
            continue;
        }
        ScreenDiff diff[2] = {diff_screens(mine[0], ref_img[0], s.masks, 0, s.tolerance), diff_screens(mine[1], ref_img[1], s.masks, 1, s.tolerance)};
        const bool match = diff[0].differing == 0 && diff[1].differing == 0;
        const fs::path sheet = out / (s.id + ".png");
        const Image* mi[2] = {&mine[0], &mine[1]};
        const Image* ri[2] = {&ref_img[0], &ref_img[1]};
        write_triptych(sheet, mi, ri, diff);
        result.field("status", match ? "match" : "differs").field("reference_frame", s.frame).field("our_frame", chosen).field("offset", static_cast<long>(chosen) - static_cast<long>(s.frame));
        result.key("screens").begin_array();
        write_diff_json(result, diff[0], "top", match ? "" : display(sheet));
        write_diff_json(result, diff[1], "bottom", match ? "" : display(sheet));
        result.end_array().field("triptych", display(sheet)).end_object();
        if (match) ++matched;
        else worst = 1;
    }
    result.end_array().field("scenes_compared", total).field("scenes_matching", matched);
    if (!missing.empty()) fail("no matching reference scene '{}'", *missing.begin());
    if (!total) fail("no reference scenes selected");
    return worst;
}

int contact_sheet(const CompareOptions& o, JsonWriter& result) {
    if (o.frames.empty() || o.out.empty()) fail("compare --sheet needs --frames and --out");
    const fs::path dir = utf8_path(o.sheet);
    const std::set<u64> frames = parse_frame_list(o.frames, "--frames");
    if (frames.empty() || frames.size() > (1ull << 30) / (kW * kH * 8)) fail("empty or oversized contact sheet");
    const u32 cols = std::min(static_cast<u32>(frames.size()), static_cast<u32>(std::max(1, o.cols))), rows = static_cast<u32>((frames.size() + cols - 1) / cols), gap = 4;
    const u32 w = cols * (kW + gap) - gap, h = rows * (2 * kH + gap + gap) - gap;
    Image sheet(static_cast<size_t>(w) * h, 0xFF303030u);
    u32 n = 0, missing = 0;
    for (u64 f : frames) {
        const u32 ox = (n % cols) * (kW + gap), oy = (n / cols) * (2 * kH + 2 * gap);
        ++n;
        for (int s = 0; s < 2; ++s) {
            Image img;
            if (!load_screen(dir / frame_file(f, s ? "bottom" : "top"), img)) {
                ++missing;
                continue;
            }
            for (u32 y = 0; y < kH; ++y)
                for (u32 x = 0; x < kW; ++x) sheet[(oy + static_cast<u32>(s) * kH + y) * w + ox + x] = img[y * kW + x];
        }
    }
    write_png(utf8_path(o.out), w, h, sheet.data());
    result.field("sheet", o.out).field("frames", frames.size()).field("images_missing", missing);
    return missing ? 1 : 0;
}

}  // namespace

std::set<u64> reference_windows(const fs::path& refs, const std::string& script) {
    std::set<u64> frames;
    for (const Scene& s : read_scenes(refs)) {
        if (!script.empty() && s.script != script) continue;
        if (!s.hi) fail("{}: reference '{}' has no \"ours\": {{\"search\": [first, last]}} window", display(refs), s.id);
        for (u64 f = s.lo; f <= s.hi; ++f) frames.insert(f);
    }
    if (frames.empty()) fail("no reference scenes selected");
    return frames;
}

int command_compare(const InstallPaths& paths, const CompareOptions& o, JsonWriter& result) {
    const fs::path out = o.out.empty() ? paths.local / "compare" : utf8_path(o.out);
    if (o.reference_frames) {
        const fs::path refs = o.refs.empty() ? paths.knowledge / "references.json" : utf8_path(o.refs);
        std::set<u64> frames;
        for (const Scene& s : read_scenes(refs))
            if (o.script.empty() || s.script == o.script) frames.insert(s.frame);
        std::string text;
        if (frames.empty()) fail("no reference scenes selected");
        for (u64 f : frames) text += (text.empty() ? "" : ",") + std::to_string(f);
        fs::create_directories(out);
        write_text(out / "reference_frames.txt", text);
        result.field("catalogue", display(refs)).field("reference_frames", frames.size()).field("file", display(out / "reference_frames.txt"));
        return 0;
    }
    if (!o.sheet.empty()) return contact_sheet(o, result);
    if (o.images.size() == 2) return compare_pair(o, out, result);
    if (!o.images.empty()) fail("compare takes two images, or --refs with --ours, or --sheet");
    return compare_catalogue(paths, o, out, result);
}

}  // namespace ndogs
