#pragma once
// The extracted program images (data/local/rom/images.tsv): each CPU's static
// part, its autoload blocks at their run addresses and the ARM9 overlays.

#include <optional>

#include "common/file.h"
#include "install/rom.h"
#include "recompiler/arm_decode.h"

namespace ndogs {

struct Image {
    Cpu cpu = Cpu::arm9;
    std::string name, kind;  // kind: code, data or overlay
    u32 base = 0, size = 0, bss = 0;
    int overlay = -1;
    u32 sinit_start = 0, sinit_end = 0;
    std::string file, sha256;
    std::vector<u8> bytes;

    bool code() const { return kind != "data"; }
    bool contains(u32 address) const { return address >= base && address - base < size; }
    std::string label() const { return std::format("{}.{}", cpu_name(cpu), name); }
    Isa isa() const { return cpu == Cpu::arm9 ? Isa::v5te : Isa::v4t; }
};

struct ImageSet {
    std::vector<Image> images;

    // The image holding `address` for code running in image `from` (-1: none).
    // An address in the overlay region resolves only from inside that overlay;
    // `overlay_region` reports the ambiguous case.
    int find(Cpu cpu, u32 address, int from, bool* overlay_region = nullptr) const;
    std::optional<u32> load_word(int from, u32 address) const;
    // The ARM9 overlay region (all overlays share it).
    u32 overlay_base = 0, overlay_end = 0;
};

// Reads the manifest and every image, checking each against its SHA-256.
ImageSet load_images(const fs::path& local);

}  // namespace ndogs
