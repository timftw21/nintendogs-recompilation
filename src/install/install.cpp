#include "install/install.h"

#include <print>

#include "common/crc.h"
#include "common/sha256.h"
#include "install/decompress.h"
#include "install/supported.h"
#include "system/hardware_names.h"

namespace ndogs {

namespace {

std::string sha256_hex(std::span<const u8> bytes) { return hex(Sha256::of(bytes)); }

std::string hex32(u32 value) { return std::format("0x{:08x}", value); }

std::vector<fs::path> find_roms(const fs::path& folder) {
    std::vector<fs::path> found;
    if (!fs::is_directory(folder)) return found;
    for (const auto& entry : fs::recursive_directory_iterator(folder, fs::directory_options::skip_permission_denied))
        if (entry.is_regular_file() && lower(display(entry.path().extension())) == ".nds") found.push_back(entry.path());
    std::sort(found.begin(), found.end());
    return found;
}

// Checks one candidate; returns an empty string when it is the supported build,
// else why not.
std::string check(VerifiedRom& rom) {
    if (rom.bytes.size() < 0x200) return std::format("{} is too small to be a DS ROM", display(rom.path.filename()));
    rom.header = parse_header(rom.bytes);
    const NdsHeader& h = rom.header;
    if (h.game_code != kGameCode)
        return std::format("{} is \"{}\" (game code {}), not {} (game code {})", display(rom.path.filename()), h.title, h.game_code, kGameName, kGameCode);
    if (h.rom_version != kRomVersion) return std::format("{} is ROM version {}; only version {} is supported", display(rom.path.filename()), h.rom_version, kRomVersion);
    if (rom.bytes.size() < kUsedSize)
        return std::format("{} is {} bytes, shorter than the game's {} used bytes: the dump is incomplete", display(rom.path.filename()), rom.bytes.size(), kUsedSize);
    if (h.arm9_offset + 8 <= rom.bytes.size()) {
        static constexpr u8 kDecrypted[8] = {0xFF, 0xDE, 0xFF, 0xE7, 0xFF, 0xDE, 0xFF, 0xE7};
        if (!std::equal(kDecrypted, kDecrypted + 8, rom.bytes.begin() + h.arm9_offset))
            return std::format("{} has an encrypted secure area; the supported dump stores it decrypted", display(rom.path.filename()));
    }
    rom.used_sha256 = sha256_hex(std::span(rom.bytes).first(kUsedSize));
    if (rom.used_sha256 != kUsedSha256)
        return std::format("{} is game code {} but its contents differ from the supported dump (SHA-256 of the used area {}, expected {})",
                           display(rom.path.filename()), kGameCode, rom.used_sha256, kUsedSha256);
    const auto tail = std::span(rom.bytes).subspan(kUsedSize);
    if (!std::all_of(tail.begin(), tail.end(), [](u8 b) { return b == 0xFF; }))
        return std::format("{} has data after the game's used area (the padding should be 0xFF)", display(rom.path.filename()));
    rom.sha256 = sha256_hex(rom.bytes);
    rom.crc32 = crc32(rom.bytes);
    if (rom.bytes.size() == kRomSize) {
        if (rom.sha256 != kRomSha256) return std::format("{} does not match the supported dump's SHA-256", display(rom.path.filename()));
        rom.kind = "full";
    } else {
        rom.kind = rom.bytes.size() == kUsedSize ? "trimmed" : "padded";
    }
    if (h.computed_header_crc != h.header_crc) return std::format("{} fails its header CRC", display(rom.path.filename()));
    if (h.computed_logo_crc != h.logo_crc || h.logo_crc != 0xCF56) return std::format("{} fails its logo CRC", display(rom.path.filename()));
    return {};
}

std::string region_name(Cpu cpu, u32 ram) {
    const std::string_view region = memory_region(cpu, ram);
    if (region == "ITCM") return "itcm";
    if (region == "DTCM") return "dtcm";
    if (region == "ARM7 WRAM" || region == "shared WRAM") return "wram";
    if (region == "main RAM") return "main";
    return std::format("autoload_{:08x}", ram);
}

struct ImageRecord {
    Cpu cpu;
    std::string name, kind, file;
    u32 base = 0, size = 0, bss = 0, sinit_start = 0, sinit_end = 0;
    int overlay = -1;
    std::string sha256{};
};

void write_params(JsonWriter& j, const ModuleParams& p) {
    j.key("module_params").begin_object();
    j.field("address", hex32(p.address)).field("words", p.words);
    j.field("autoload_list_start", hex32(p.autoload_list_start)).field("autoload_list_end", hex32(p.autoload_list_end));
    j.field("autoload_start", hex32(p.autoload_start)).field("bss_start", hex32(p.bss_start)).field("bss_end", hex32(p.bss_end));
    j.field("compressed_end", hex32(p.compressed_end));
    if (p.words == 7) {
        j.field("sdk_version", hex32(p.sdk_version));
        j.field("sdk_version_major", p.sdk_version >> 24).field("sdk_version_minor", (p.sdk_version >> 16) & 0xFF).field("sdk_relstep", p.sdk_version & 0xFFFF);
    }
    j.field("nitrocode", p.nitrocode);
    j.end_object();
}

void write_binary(JsonWriter& j, const Binary& b, const NdsHeader& h, const std::vector<ImageRecord>& images) {
    const bool arm9 = b.cpu == Cpu::arm9;
    j.key(cpu_name(b.cpu)).begin_object();
    j.field("rom_offset", hex32(arm9 ? h.arm9_offset : h.arm7_offset)).field("stored_size", b.stored_size);
    j.field("ram", hex32(b.ram)).field("entry", hex32(b.entry));
    j.field("autoload_hook", hex32(arm9 ? h.arm9_autoload_hook : h.arm7_autoload_hook));
    j.field("compressed", b.compressed ? "BLZ" : "no").field("unpacked_size", b.image.size());
    j.field("sha256_unpacked", sha256_hex(b.image));
    if (arm9) j.field("secure_area", b.secure_area_decrypted ? "decrypted" : "encrypted");
    write_params(j, b.params);
    j.key("images").begin_array();
    for (const auto& r : images) {
        if (r.cpu != b.cpu || r.kind == "overlay") continue;
        j.begin_object().field("name", r.name).field("kind", r.kind).field("ram", hex32(r.base)).field("size", r.size).field("bss", r.bss);
        j.field("region", memory_region(r.cpu, r.base)).field("sha256", r.sha256).end_object();
    }
    j.end_array();
    j.end_object();
}

}  // namespace

VerifiedRom verify_rom(const InstallPaths& paths) {
    std::vector<fs::path> candidates;
    if (!paths.rom.empty()) candidates.push_back(paths.rom);
    else candidates = find_roms(paths.game);
    if (candidates.empty())
        fail("no .nds file was found in \"{}\". Put your dump of {} there.", display(paths.game), kGameName);
    std::vector<std::string> reasons;
    for (const auto& path : candidates) {
        VerifiedRom rom;
        rom.path = path;
        rom.bytes = read_file(path);
        const std::string why = check(rom);
        if (why.empty()) return rom;
        reasons.push_back(why);
    }
    std::string message = std::format("no supported ROM was found ({} candidate{}):", candidates.size(), candidates.size() == 1 ? "" : "s");
    for (const auto& r : reasons) message += "\n  " + r;
    throw Failure(message);
}

int command_verify(const InstallPaths& paths, JsonWriter& result) {
    const VerifiedRom rom = verify_rom(paths);
    result.field("ok", true).field("game", kGameName).field("file", display(rom.path)).field("kind", rom.kind);
    result.field("size", rom.bytes.size()).field("sha256", rom.sha256).field("used_sha256", rom.used_sha256);
    result.field("crc32", std::format("{:08x}", rom.crc32));
    std::println(stderr, "verified {} ({} dump)", display(rom.path.filename()), rom.kind);
    return 0;
}

int command_extract(const InstallPaths& paths, JsonWriter& result) {
    const VerifiedRom rom = verify_rom(paths);
    const auto bytes = std::span<const u8>(rom.bytes);
    const NdsHeader& h = rom.header;
    std::println(stderr, "verified {} ({} dump); unpacking", display(rom.path.filename()), rom.kind);

    const fs::path out = paths.local / "rom";
    std::vector<ImageRecord> images;
    auto add_image = [&](ImageRecord r, std::span<const u8> data) {
        r.size = static_cast<u32>(data.size());
        r.sha256 = sha256_hex(data);
        write_file(out / r.file, data);
        images.push_back(std::move(r));
    };

    // Both binaries: the part that stays where it was loaded, then each autoload block at its run address.
    Binary binaries[2] = {load_binary(bytes, h, Cpu::arm9), load_binary(bytes, h, Cpu::arm7)};
    for (const Binary& b : binaries) {
        const std::string cpu(cpu_name(b.cpu));
        const u32 static_size = b.params.autoload_start - b.ram;
        ImageRecord r{.cpu = b.cpu, .name = "static", .kind = "code", .file = cpu + "/static.bin", .base = b.ram};
        r.bss = b.params.bss_end > b.params.bss_start ? b.params.bss_end - b.params.bss_start : 0;
        add_image(r, std::span(b.image).first(static_size));
        for (const Autoload& a : b.autoloads) {
            const std::string name = region_name(b.cpu, a.ram);
            ImageRecord ar{.cpu = b.cpu, .name = name, .kind = name == "dtcm" ? "data" : "code", .file = cpu + "/" + name + ".bin", .base = a.ram, .bss = a.bss};
            add_image(ar, std::span(b.image).subspan(a.source - b.ram, a.size));
        }
        write_file(out / (cpu + "/binary_unpacked.bin"), b.image);
    }

    // Overlays, unpacked.
    const NitroFs nitro = read_nitrofs(bytes, h);
    const auto overlays = overlay_table(bytes, h, Cpu::arm9);
    if (!overlay_table(bytes, h, Cpu::arm7).empty()) fail("the ARM7 has overlays, which the supported build does not");
    std::vector<std::string> overlay_hashes;
    for (const OverlayEntry& o : overlays) {
        if (o.file_id >= nitro.fat.size()) fail("overlay {} names file {}, beyond the FAT", o.id, o.file_id);
        const FileRange range = nitro.fat[o.file_id];
        const auto stored = bytes.subspan(range.start, range.end - range.start);
        std::vector<u8> image;
        if (o.compressed()) {
            if (o.packed_size() != stored.size()) fail("overlay {}'s packed size {} differs from its file's {}", o.id, o.packed_size(), stored.size());
            image = blz_decompress(stored);
        } else {
            image.assign(stored.begin(), stored.end());
        }
        if (image.size() != o.size) fail("overlay {} unpacks to {} bytes, but its table entry says {}", o.id, image.size(), o.size);
        ImageRecord r{.cpu = Cpu::arm9, .name = std::format("overlay_{:02}", o.id), .kind = "overlay", .file = std::format("arm9/overlay_{:02}.bin", o.id),
                      .base = o.ram, .bss = o.bss, .sinit_start = o.sinit_start, .sinit_end = o.sinit_end, .overlay = static_cast<int>(o.id)};
        add_image(r, image);
        overlay_hashes.push_back(images.back().sha256);
    }

    // The image manifest the census and the recompiler read.
    std::string manifest = "cpu\tname\tkind\tbase\tsize\tbss\toverlay\tsinit_start\tsinit_end\tfile\tsha256\n";
    for (const auto& r : images)
        manifest += std::format("{}\t{}\t{}\t{:08x}\t{}\t{}\t{}\t{:08x}\t{:08x}\t{}\t{}\n", cpu_name(r.cpu), r.name, r.kind, r.base, r.size, r.bss, r.overlay,
                                r.sinit_start, r.sinit_end, r.file, r.sha256);
    write_text(out / "images.tsv", manifest);
    write_text(out / "entries.tsv", std::format("cpu\tkind\taddress\narm9\tentry\t{:08x}\narm9\tautoload_hook\t{:08x}\narm7\tentry\t{:08x}\narm7\tautoload_hook\t{:08x}\n",
                                                h.arm9_entry, h.arm9_autoload_hook, h.arm7_entry, h.arm7_autoload_hook));

    // NitroFS files.
    std::string index = "id\tpath\trom_offset\tsize\tsha256\tmagic\n";
    u64 file_bytes = 0;
    std::vector<const NitroFile*> escaped;
    for (const NitroFile& f : nitro.files) {
        const auto data = bytes.subspan(f.range.start, f.range.end - f.range.start);
        write_file(paths.local / "files" / utf8_path(f.path), data);
        std::string magic;
        for (size_t i = 0; i < std::min<size_t>(4, data.size()); ++i) magic += std::format("{:02x}", data[i]);
        index += std::format("{}\t{}\t0x{:07x}\t{}\t{}\t{}\n", f.id, f.path, f.range.start, data.size(), sha256_hex(data), magic);
        file_bytes += data.size();
        if (!f.raw_name.empty()) escaped.push_back(&f);
    }
    write_text(paths.knowledge / "nitrofs_index.tsv", index);
    write_file(out / "banner.bin", bytes.subspan(h.banner_offset, 0x840));
    const Banner banner = read_banner(bytes, h);

    // knowledge/supported_target.json
    JsonWriter j;
    j.begin_object();
    j.field("game", kGameName).field("note", "Generated by nintendogs-tool extract from the verified ROM. Do not edit by hand.");
    j.key("rom").begin_object();
    j.field("file", display(rom.path.filename())).field("kind", rom.kind).field("size", rom.bytes.size());
    j.field("sha256", rom.sha256).field("crc32", std::format("{:08x}", rom.crc32));
    j.field("used_size", kUsedSize).field("used_sha256", rom.used_sha256).field("padding", "0xFF");
    j.field("supported_full_sha256", kRomSha256).field("supported_full_size", kRomSize);
    j.end_object();
    j.key("header").begin_object();
    j.field("title", h.title).field("game_code", h.game_code).field("maker", h.maker);
    j.field("unit_code", h.unit_code).field("seed_select", h.seed_select).field("device_capacity", h.device_capacity);
    j.field("capacity_bytes", u64{128 * 1024} << h.device_capacity).field("region", h.region).field("rom_version", h.rom_version).field("autostart", h.autostart);
    j.field("rom_control_normal", hex32(h.rom_control_normal)).field("rom_control_key1", hex32(h.rom_control_key1));
    j.field("secure_area_crc", std::format("0x{:04x}", h.secure_area_crc)).field("secure_area_crc_note", "covers the encrypted secure area; not checkable without the KEY1 table, so the SHA-256 stands in");
    j.field("secure_area_disable", std::format("0x{:016x}", h.secure_area_disable));
    j.field("used_rom_size", hex32(h.used_rom_size)).field("header_size", hex32(h.header_size));
    j.field("header_crc", std::format("0x{:04x}", h.header_crc)).field("header_crc_ok", h.header_crc == h.computed_header_crc);
    j.field("logo_crc", std::format("0x{:04x}", h.logo_crc)).field("logo_crc_ok", h.logo_crc == h.computed_logo_crc);
    j.field("fnt", std::format("0x{:x}+0x{:x}", h.fnt_offset, h.fnt_size)).field("fat", std::format("0x{:x}+0x{:x}", h.fat_offset, h.fat_size));
    j.field("arm9_overlay_table", std::format("0x{:x}+0x{:x}", h.ovt9_offset, h.ovt9_size)).field("arm7_overlay_table", std::format("0x{:x}+0x{:x}", h.ovt7_offset, h.ovt7_size));
    j.field("banner_offset", hex32(h.banner_offset));
    j.end_object();
    for (const Binary& b : binaries) write_binary(j, b, h, images);
    j.key("arm9_overlays").begin_array();
    for (size_t i = 0; i < overlays.size(); ++i) {
        const OverlayEntry& o = overlays[i];
        j.begin_object().field("id", o.id).field("ram", hex32(o.ram)).field("size", o.size).field("bss", o.bss);
        j.field("sinit_start", hex32(o.sinit_start)).field("sinit_end", hex32(o.sinit_end)).field("static_initialisers", (o.sinit_end - o.sinit_start) / 4);
        j.field("file_id", o.file_id).field("compressed", o.compressed()).field("packed_size", o.packed_size()).field("sha256", overlay_hashes[i]).end_object();
    }
    j.end_array();
    j.key("nitrofs").begin_object();
    j.field("fat_entries", nitro.fat.size()).field("named_files", nitro.files.size()).field("directories", nitro.directories);
    j.field("overlay_files", overlays.size()).field("named_bytes", file_bytes);
    j.key("escaped_names").begin_array();
    for (const NitroFile* f : escaped) j.begin_object().field("id", f->id).field("path", f->path).field("name_bytes", f->raw_name).end_object();
    j.end_array();
    j.end_object();
    j.key("banner").begin_object();
    j.field("version", banner.version).field("crc_ok", banner.crc == banner.computed_crc);
    j.key("titles").begin_array();
    for (const auto& t : banner.titles) j.value(t);
    j.end_array();
    j.end_object();
    j.end_object();
    write_text(paths.knowledge / "supported_target.json", j.text());

    result.field("ok", true).field("file", display(rom.path)).field("kind", rom.kind);
    result.field("images", images.size()).field("overlays", overlays.size()).field("files", nitro.files.size()).field("file_bytes", file_bytes);
    result.field("written", "data/local/rom, data/local/files, knowledge/supported_target.json, knowledge/nitrofs_index.tsv");
    std::println(stderr, "unpacked {} images and {} files", images.size(), nitro.files.size());
    return 0;
}

}  // namespace ndogs
