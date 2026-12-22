#include "install/assets.h"

#include <map>
#include <print>
#include <set>

#include "install/decompress.h"

namespace ndogs {

namespace {

struct IndexEntry {
    u32 id;
    std::string path;
};

std::vector<IndexEntry> read_index(const fs::path& knowledge) {
    const auto bytes = read_file(knowledge / "nitrofs_index.tsv");
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::vector<IndexEntry> list;
    size_t start = text.find('\n') + 1;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view line = text.substr(start, end - start);
        start = end + 1;
        const size_t t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
        if (t1 == std::string_view::npos || t2 == std::string_view::npos) continue;
        list.push_back({static_cast<u32>(std::stoul(std::string(line.substr(0, t1)))), std::string(line.substr(t1 + 1, t2 - t1 - 1))});
    }
    return list;
}

bool ascii_magic(std::span<const u8> data) {
    return data.size() >= 4 && std::all_of(data.begin(), data.begin() + 4, [](u8 c) { return c >= 0x20 && c < 0x7F; });
}

std::string magic_of(std::span<const u8> data) {
    if (data.empty()) return "(empty)";
    if (ascii_magic(data)) return std::string(reinterpret_cast<const char*>(data.data()), 4);
    return "(binary)";
}

std::string extension_of(std::string_view path) {
    const size_t slash = path.rfind('/');
    const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const size_t dot = name.rfind('.');
    return dot == std::string_view::npos ? "(none)" : lower(name.substr(dot + 1));
}

// The files of a NARC archive (empty when it is not one).
std::vector<std::span<const u8>> narc_files(std::span<const u8> data) {
    std::vector<std::span<const u8>> files;
    if (data.size() < 0x1C || std::string_view(reinterpret_cast<const char*>(data.data()), 4) != "NARC") return files;
    u64 at = load<u16>(data, 0x0C);
    const u16 sections = load<u16>(data, 0x0E);
    std::span<const u8> fat, image;
    for (u16 s = 0; s < sections && at + 8 <= data.size(); ++s) {
        const std::string_view magic(reinterpret_cast<const char*>(data.data() + at), 4);
        const u32 size = load<u32>(data, at + 4);
        if (size < 8 || at + size > data.size()) fail("NARC section {} is out of bounds", magic);
        if (magic == "BTAF") fat = data.subspan(at, size);
        if (magic == "GMIF") image = data.subspan(at + 8, size - 8);
        at += size;
    }
    if (fat.empty() || image.data() == nullptr) fail("NARC without its file table or image");
    const u16 count = load<u16>(fat, 8);
    for (u16 i = 0; i < count; ++i) {
        const u32 start = load<u32>(fat, 12 + 8u * i), end = load<u32>(fat, 16 + 8u * i);
        if (end < start || end > image.size()) fail("NARC file {} is out of bounds", i);
        files.push_back(image.subspan(start, end - start));
    }
    return files;
}

constexpr std::string_view kTextureFormat[8] = {"none", "A3I5", "4-colour", "16-colour", "256-colour", "4x4 compressed", "A5I3", "direct colour"};

struct TextureStats {
    std::map<int, u64> count;
    std::map<int, std::map<std::string, u64>> sizes;
    std::set<std::string> files;
    u64 containers = 0, without_textures = 0, unparsed = 0;
};

// Reads the texture dictionary of a NitroSystem BMD0/BTX0 file's TEX0 block.
void texture_census(std::span<const u8> data, const std::string& where, TextureStats& stats) {
    if (data.size() < 0x14) return;
    const std::string_view magic(reinterpret_cast<const char*>(data.data()), 4);
    if (magic != "BMD0" && magic != "BTX0") return;
    ++stats.containers;
    try {
        const u16 blocks = load<u16>(data, 0x0E);
        bool found = false;
        for (u16 b = 0; b < blocks; ++b) {
            const u32 offset = load<u32>(data, 0x10 + 4u * b);
            if (std::string_view(reinterpret_cast<const char*>(data.data() + offset), 4) != "TEX0") continue;
            found = true;
            const auto tex = data.subspan(offset);
            const u32 dict = load<u16>(tex, 0x0E);
            const u8 count = load<u8>(tex, dict + 1);
            const u32 data_header = dict + 0x0C + 4u * count;
            const u16 element = load<u16>(tex, data_header);
            if (count && element != 8) {
                ++stats.unparsed;
                return;
            }
            for (u32 i = 0; i < count; ++i) {
                const u32 params = load<u32>(tex, data_header + 4 + 8 * i);
                const int format = static_cast<int>((params >> 26) & 7);
                const u32 width = 8u << ((params >> 20) & 7), height = 8u << ((params >> 23) & 7);
                stats.count[format]++;
                stats.sizes[format][std::format("{}x{}", width, height)]++;
            }
            if (count) stats.files.insert(where);
        }
        if (!found) ++stats.without_textures;
    } catch (const Failure&) {
        ++stats.unparsed;
    }
}

std::string four(std::span<const u8> data, u64 at) { return std::string(reinterpret_cast<const char*>(slice(data, at, 4).data()), 4); }

}  // namespace

void write_asset_census(const InstallPaths& paths, JsonWriter& summary) {
    const auto index = read_index(paths.knowledge);
    std::println(stderr, "reading {} NitroFS files", index.size());

    struct Count {
        u64 files = 0, bytes = 0, unpacked = 0;
    };
    std::map<std::string, Count> extensions, directories;
    std::map<std::pair<std::string, std::string>, Count> magics;  // (container, magic)
    TextureStats textures;
    u64 total = 0, lz_files = 0, narc_inner = 0;
    std::vector<u8> sdat;
    std::string sdat_path;
    std::string messages = "file\tencoding\tmessages\tentry_size\tsections\tsize\n";

    for (const auto& entry : index) {
        const auto data = read_file(paths.local / "files" / utf8_path(entry.path));
        total += data.size();
        const std::string ext = extension_of(entry.path);
        const size_t slash = entry.path.find('/');
        const size_t slash2 = slash == std::string::npos ? std::string::npos : entry.path.find('/', slash + 1);
        const std::string dir = slash == std::string::npos ? "(root)" : entry.path.substr(0, slash2 == std::string::npos ? slash : slash2);
        auto& e = extensions[ext];
        auto& d = directories[dir];
        e.files++, d.files++;
        e.bytes += data.size(), d.bytes += data.size();

        std::vector<u8> unpacked;
        std::span<const u8> content = data;
        std::string container = "file";
        if (looks_like_lz77(data)) {
            unpacked = lz77_decompress(data);
            content = unpacked;
            container = "lz77";
            ++lz_files;
        }
        e.unpacked += content.size(), d.unpacked += content.size();
        auto& m = magics[{container, magic_of(content)}];
        m.files++, m.bytes += data.size(), m.unpacked += content.size();
        texture_census(content, entry.path, textures);

        std::vector<std::span<const u8>> inner;
        try {
            inner = narc_files(content);
        } catch (const Failure& f) {
            std::println(stderr, "warning: {}: {}", entry.path, f.what());
        }
        for (size_t k = 0; k < inner.size(); ++k) {
            std::vector<u8> inner_unpacked;
            std::span<const u8> f = inner[k];
            std::string inner_container = container == "lz77" ? "lz77 narc" : "narc";
            if (looks_like_lz77(f)) {
                inner_unpacked = lz77_decompress(f);
                f = inner_unpacked;
                inner_container += " lz77";
            }
            auto& im = magics[{inner_container, magic_of(f)}];
            im.files++, im.bytes += inner[k].size(), im.unpacked += f.size();
            ++narc_inner;
            texture_census(f, std::format("{}#{}", entry.path, k), textures);
        }

        if (ascii_magic(content) && four(content, 0) == "SDAT") {
            sdat.assign(content.begin(), content.end());
            sdat_path = entry.path;
        }
        if (content.size() >= 0x20 && std::string_view(reinterpret_cast<const char*>(content.data()), 8) == "MESGbmg1") {
            static constexpr std::string_view kEncoding[] = {"undefined", "CP1252", "UTF-16LE", "Shift-JIS", "UTF-8"};
            const u8 encoding = content[0x10];
            u32 count = 0, element = 0;
            const u32 sections = load<u32>(content, 0x0C);
            u64 at = 0x20;
            for (u32 s = 0; s < sections && at + 8 <= content.size(); ++s) {
                const u32 size = load<u32>(content, at + 4);
                if (four(content, at) == "INF1") {
                    count = load<u16>(content, at + 8);
                    element = load<u16>(content, at + 10);
                }
                if (size == 0) break;
                at += size;
            }
            messages += std::format("{}\t{}\t{}\t{}\t{}\t{}\n", entry.path, encoding < 5 ? kEncoding[encoding] : "unknown", count, element, sections, content.size());
        }
    }

    auto write_counts = [&](const fs::path& file, std::string_view first, const std::map<std::string, Count>& counts) {
        std::vector<std::pair<std::string, Count>> rows(counts.begin(), counts.end());
        std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.bytes > b.second.bytes; });
        std::string out = std::format("{}\tfiles\tbytes\tunpacked_bytes\n", first);
        for (const auto& [k, c] : rows) out += std::format("{}\t{}\t{}\t{}\n", k, c.files, c.bytes, c.unpacked);
        write_text(file, out);
    };
    write_counts(paths.knowledge / "asset_extensions.tsv", "extension", extensions);
    write_counts(paths.knowledge / "asset_directories.tsv", "directory", directories);
    {
        std::vector<std::pair<std::pair<std::string, std::string>, Count>> rows(magics.begin(), magics.end());
        std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.files > b.second.files; });
        std::string out = "container\tmagic\tfiles\tstored_bytes\tunpacked_bytes\n";
        for (const auto& [k, c] : rows) out += std::format("{}\t{}\t{}\t{}\t{}\n", k.first, k.second, c.files, c.bytes, c.unpacked);
        write_text(paths.knowledge / "asset_magics.tsv", out);
    }
    {
        std::string out = "format\tname\ttextures\tsizes\n";
        for (const auto& [format, n] : textures.count) {
            std::string sizes;
            for (const auto& [size, k] : textures.sizes[format]) sizes += std::format("{}{} {}", sizes.empty() ? "" : ", ", size, k);
            out += std::format("{}\t{}\t{}\t{}\n", format, kTextureFormat[format], n, sizes);
        }
        write_text(paths.knowledge / "texture_formats.tsv", out);
    }
    write_text(paths.knowledge / "messages.tsv", messages);

    // The sound archive.
    std::string sound = "kind\tcount\tdetail\n";
    std::map<std::string, u64> sound_counts;
    if (!sdat.empty()) {
        const std::span<const u8> s = sdat;
        const u32 info = load<u32>(s, 0x18);
        const u32 fat = load<u32>(s, 0x20);
        static constexpr std::string_view kRecord[8] = {"sequences", "sequence archives", "banks", "wave archives", "players", "groups", "stream players", "streams"};
        std::vector<std::vector<u16>> file_ids(8);
        for (int r = 0; r < 8; ++r) {
            const u32 list = load<u32>(s, info + 8 + 4u * r);
            const u32 count = load<u32>(s, info + list);
            u32 used = 0;
            for (u32 k = 0; k < count; ++k) {
                const u32 entry = load<u32>(s, info + list + 4 + 4 * k);
                if (!entry) continue;
                ++used;
                if (r == 0 || r == 1 || r == 2 || r == 3 || r == 7) file_ids[r].push_back(load<u16>(s, info + entry));
            }
            sound += std::format("{}\t{}\t{} slots\n", kRecord[r], used, count);
            sound_counts[std::string(kRecord[r])] = used;
        }
        const u32 files = load<u32>(s, fat + 8);
        sound += std::format("files\t{}\tin the archive's file table\n", files);
        auto file_data = [&](u16 id) -> std::span<const u8> {
            if (id >= files) fail("SDAT file id {} is beyond its {} files", id, files);
            const u32 offset = load<u32>(s, fat + 12 + 16u * id), size = load<u32>(s, fat + 16 + 16u * id);
            return slice(s, offset, size);
        };
        static constexpr std::string_view kWave[3] = {"PCM8", "PCM16", "IMA-ADPCM"};
        std::map<int, u64> wave_types;
        std::map<u32, u64> wave_rates;
        u64 waves = 0, looped = 0;
        for (const u16 id : file_ids[3]) {
            const auto swar = file_data(id);
            if (four(swar, 0) != "SWAR" || four(swar, 0x10) != "DATA") fail("wave archive file {} is not a SWAR", id);
            const u32 count = load<u32>(swar, 0x38);
            for (u32 k = 0; k < count; ++k) {
                const u32 at = load<u32>(swar, 0x3C + 4 * k);
                const u8 type = load<u8>(swar, at);
                wave_types[type]++;
                wave_rates[load<u16>(swar, at + 2)]++;
                looped += load<u8>(swar, at + 1) != 0;
                ++waves;
            }
        }
        for (const auto& [type, n] : wave_types) sound += std::format("waves {}\t{}\t\n", type < 3 ? kWave[type] : "unknown", n);
        std::vector<std::pair<u32, u64>> rates(wave_rates.begin(), wave_rates.end());
        std::stable_sort(rates.begin(), rates.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::string rate_text;
        for (size_t k = 0; k < rates.size() && k < 12; ++k) rate_text += std::format("{}{} Hz x{}", k ? ", " : "", rates[k].first, rates[k].second);
        sound += std::format("waves\t{}\t{} looped; rates: {}\n", waves, looped, rate_text);
        sound_counts["waves"] = waves;
        u64 archived_sequences = 0;
        for (const u16 id : file_ids[1]) {
            const auto ssar = file_data(id);
            if (four(ssar, 0) == "SSAR") archived_sequences += load<u32>(ssar, 0x1C);
        }
        sound += std::format("archived sequences\t{}\tsound effects inside the sequence archives\n", archived_sequences);
        sound_counts["archived sequences"] = archived_sequences;
    }
    write_text(paths.knowledge / "sound_archive.tsv", sound);

    summary.key("assets").begin_object();
    summary.field("files", index.size()).field("bytes", total).field("lz77_files", lz_files).field("narc_members", narc_inner);
    summary.field("extensions", extensions.size()).field("distinct_magics", magics.size());
    summary.key("textures").begin_object();
    summary.field("containers", textures.containers).field("files_with_textures", textures.files.size()).field("unparsed", textures.unparsed);
    for (const auto& [format, n] : textures.count) summary.field(kTextureFormat[format], n);
    summary.end_object();
    summary.key("sound").begin_object();
    summary.field("archive", sdat_path);
    for (const auto& [k, n] : sound_counts) summary.field(k, n);
    summary.end_object();
    summary.field("tables", "asset_extensions.tsv, asset_directories.tsv, asset_magics.tsv, texture_formats.tsv, sound_archive.tsv, messages.tsv");
    summary.end_object();
}

}  // namespace ndogs
