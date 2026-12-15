#include "recompiler/images.h"

#include <charconv>

#include "common/sha256.h"

namespace ndogs {

namespace {

std::vector<std::string_view> split_tabs(std::string_view line) {
    std::vector<std::string_view> fields;
    for (size_t start = 0;;) {
        const size_t tab = line.find('\t', start);
        fields.push_back(line.substr(start, tab == std::string_view::npos ? std::string_view::npos : tab - start));
        if (tab == std::string_view::npos) break;
        start = tab + 1;
    }
    return fields;
}

template <class T>
T number(std::string_view text, int base, std::string_view what) {
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (error != std::errc{} || end != text.data() + text.size()) fail("images.tsv: bad {} \"{}\"", what, text);
    return value;
}

}  // namespace

int ImageSet::find(Cpu cpu, u32 address, int from, bool* overlay_region) const {
    if (overlay_region) *overlay_region = false;
    for (size_t i = 0; i < images.size(); ++i) {
        const Image& image = images[i];
        if (image.cpu != cpu || image.overlay >= 0 || !image.contains(address)) continue;
        return static_cast<int>(i);
    }
    if (cpu == Cpu::arm9 && address >= overlay_base && address < overlay_end) {
        if (from >= 0 && images[from].overlay >= 0 && images[from].contains(address)) return from;
        if (overlay_region) *overlay_region = true;
    }
    return -1;
}

ImageSet load_images(const fs::path& local) {
    const fs::path root = local / "rom";
    const auto manifest = read_file(root / "images.tsv");
    const std::string_view text(reinterpret_cast<const char*>(manifest.data()), manifest.size());
    ImageSet set;
    bool header = true;
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view line = text.substr(start, end - start);
        start = end + 1;
        if (line.empty()) continue;
        if (header) {
            header = false;
            continue;
        }
        const auto f = split_tabs(line);
        if (f.size() != 11) fail("images.tsv: expected 11 fields, found {}", f.size());
        Image image;
        if (f[0] == "arm9") image.cpu = Cpu::arm9;
        else if (f[0] == "arm7") image.cpu = Cpu::arm7;
        else fail("images.tsv: unknown CPU {}", f[0]);
        image.name = f[1];
        image.kind = f[2];
        image.base = number<u32>(f[3], 16, "base");
        image.size = number<u32>(f[4], 10, "size");
        image.bss = number<u32>(f[5], 10, "bss");
        image.overlay = number<int>(f[6], 10, "overlay");
        image.sinit_start = number<u32>(f[7], 16, "sinit start");
        image.sinit_end = number<u32>(f[8], 16, "sinit end");
        image.file = f[9];
        image.sha256 = f[10];
        image.bytes = read_file(root / utf8_path(image.file));
        if (image.bytes.size() != image.size) fail("{} is {} bytes; the manifest says {}. Run extract again.", image.file, image.bytes.size(), image.size);
        if (hex(Sha256::of(image.bytes)) != image.sha256) fail("{} does not match its SHA-256. Run extract again.", image.file);
        if (image.overlay >= 0) {
            if (set.overlay_base == 0 || image.base < set.overlay_base) set.overlay_base = image.base;
            set.overlay_end = std::max(set.overlay_end, image.base + image.size + image.bss);
        }
        set.images.push_back(std::move(image));
    }
    if (set.images.empty()) fail("no images in {}. Run extract first.", display(root / "images.tsv"));
    return set;
}

}  // namespace ndogs
