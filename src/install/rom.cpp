#include "install/rom.h"

#include "common/crc.h"
#include "install/decompress.h"

namespace ndogs {

namespace {

// "nitrocode" as two words: stored 21 06 C0 DE, then DE C0 06 21.
constexpr u32 kNitrocodeFirst = 0xDEC00621;
constexpr u32 kNitrocodeSecond = 0x2106C0DE;

std::string ascii_field(std::span<const u8> rom, u64 offset, u64 size) {
    std::string text(c_string(slice(rom, offset, size)));
    for (char& c : text)
        if (static_cast<u8>(c) < 0x20 || static_cast<u8>(c) > 0x7E) c = '?';
    return text;
}

void append_utf8(std::string& out, u32 cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | cp >> 6);
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | cp >> 12);
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | cp >> 18);
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

std::string utf16_field(std::span<const u8> bytes) {
    std::string out;
    for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
        u32 unit = load<u16>(bytes, i);
        if (unit == 0) break;
        if (unit >= 0xD800 && unit < 0xDC00 && i + 3 < bytes.size()) {
            const u32 low = load<u16>(bytes, i + 2);
            if (low >= 0xDC00 && low < 0xE000) {
                unit = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            } else unit = 0xFFFD;
        } else if (unit >= 0xD800 && unit < 0xE000) unit = 0xFFFD;
        append_utf8(out, unit);
    }
    return out;
}

ModuleParams read_params(std::span<const u8> image, u32 ram, u32 offset) {
    ModuleParams p;
    p.address = ram + offset;
    p.autoload_list_start = load<u32>(image, offset + 0);
    p.autoload_list_end = load<u32>(image, offset + 4);
    p.autoload_start = load<u32>(image, offset + 8);
    p.bss_start = load<u32>(image, offset + 12);
    p.bss_end = load<u32>(image, offset + 16);
    p.compressed_end = load<u32>(image, offset + 20);
    p.sdk_version = load<u32>(image, offset + 24);
    p.nitrocode = offset + 36 <= image.size() && load<u32>(image, offset + 28) == kNitrocodeFirst && load<u32>(image, offset + 32) == kNitrocodeSecond;
    return p;
}

bool plausible_params(const ModuleParams& p, u32 ram, size_t size) {
    const u32 end = ram + static_cast<u32>(size);
    if (p.autoload_list_start < ram || p.autoload_list_end > end || p.autoload_list_start > p.autoload_list_end) return false;
    const u32 list = p.autoload_list_end - p.autoload_list_start;
    if (list == 0 || list % 12 != 0 || list > 12 * 16) return false;
    if (p.autoload_start < ram || p.autoload_start > end) return false;
    return p.bss_start <= p.bss_end;
}

std::vector<Autoload> read_autoloads(std::span<const u8> image, u32 ram, const ModuleParams& p) {
    std::vector<Autoload> list;
    u32 source = p.autoload_start;
    for (u32 at = p.autoload_list_start; at < p.autoload_list_end; at += 12) {
        Autoload a;
        a.ram = load<u32>(image, at - ram);
        a.size = load<u32>(image, at - ram + 4);
        a.bss = load<u32>(image, at - ram + 8);
        a.source = source;
        if (source < ram || source - ram + static_cast<u64>(a.size) > image.size())
            fail("autoload block for 0x{:08x} ({} bytes) lies outside the binary", a.ram, a.size);
        source += a.size;
        list.push_back(a);
    }
    return list;
}

}  // namespace

std::string_view cpu_name(Cpu cpu) { return cpu == Cpu::arm9 ? "arm9" : "arm7"; }

NdsHeader parse_header(std::span<const u8> rom) {
    if (rom.size() < 0x200) fail("the file is too small to be a DS ROM ({} bytes)", rom.size());
    NdsHeader h;
    h.title = ascii_field(rom, 0, 12);
    h.game_code = ascii_field(rom, 12, 4);
    h.maker = ascii_field(rom, 16, 2);
    h.unit_code = rom[0x12];
    h.seed_select = rom[0x13];
    h.device_capacity = rom[0x14];
    h.region = rom[0x1D];
    h.rom_version = rom[0x1E];
    h.autostart = rom[0x1F];
    h.arm9_offset = load<u32>(rom, 0x20);
    h.arm9_entry = load<u32>(rom, 0x24);
    h.arm9_ram = load<u32>(rom, 0x28);
    h.arm9_size = load<u32>(rom, 0x2C);
    h.arm7_offset = load<u32>(rom, 0x30);
    h.arm7_entry = load<u32>(rom, 0x34);
    h.arm7_ram = load<u32>(rom, 0x38);
    h.arm7_size = load<u32>(rom, 0x3C);
    h.fnt_offset = load<u32>(rom, 0x40);
    h.fnt_size = load<u32>(rom, 0x44);
    h.fat_offset = load<u32>(rom, 0x48);
    h.fat_size = load<u32>(rom, 0x4C);
    h.ovt9_offset = load<u32>(rom, 0x50);
    h.ovt9_size = load<u32>(rom, 0x54);
    h.ovt7_offset = load<u32>(rom, 0x58);
    h.ovt7_size = load<u32>(rom, 0x5C);
    h.rom_control_normal = load<u32>(rom, 0x60);
    h.rom_control_key1 = load<u32>(rom, 0x64);
    h.banner_offset = load<u32>(rom, 0x68);
    h.secure_area_crc = load<u16>(rom, 0x6C);
    h.secure_transfer_timeout = load<u16>(rom, 0x6E);
    h.arm9_autoload_hook = load<u32>(rom, 0x70);
    h.arm7_autoload_hook = load<u32>(rom, 0x74);
    h.secure_area_disable = load<u64>(rom, 0x78);
    h.used_rom_size = load<u32>(rom, 0x80);
    h.header_size = load<u32>(rom, 0x84);
    h.logo_crc = load<u16>(rom, 0x15C);
    h.header_crc = load<u16>(rom, 0x15E);
    h.computed_logo_crc = crc16(slice(rom, 0xC0, 0x9C));
    h.computed_header_crc = crc16(slice(rom, 0, 0x15E));
    return h;
}

Binary load_binary(std::span<const u8> rom, const NdsHeader& header, Cpu cpu) {
    Binary b;
    b.cpu = cpu;
    const u32 offset = cpu == Cpu::arm9 ? header.arm9_offset : header.arm7_offset;
    b.ram = cpu == Cpu::arm9 ? header.arm9_ram : header.arm7_ram;
    b.entry = cpu == Cpu::arm9 ? header.arm9_entry : header.arm7_entry;
    b.stored_size = cpu == Cpu::arm9 ? header.arm9_size : header.arm7_size;
    const auto stored = slice(rom, offset, b.stored_size);

    if (cpu == Cpu::arm9) {
        static constexpr u8 kDecrypted[8] = {0xFF, 0xDE, 0xFF, 0xE7, 0xFF, 0xDE, 0xFF, 0xE7};
        b.secure_area_decrypted = stored.size() >= 8 && std::equal(kDecrypted, kDecrypted + 8, stored.begin());
        // The SDK's footer after the ARM9 binary: nitrocode, then the offset of the module parameters.
        const auto footer = slice(rom, u64{offset} + b.stored_size, 12);
        if (load<u32>(footer, 0) != kNitrocodeFirst) fail("the ARM9 binary has no SDK footer, so its module parameters cannot be found");
        const u32 params_offset = load<u32>(footer, 4);
        b.params = read_params(stored, b.ram, params_offset);
        if (!b.params.nitrocode) fail("the ARM9 module parameters at +0x{:x} are not followed by the nitrocode magic", params_offset);
        if (b.params.compressed_end) {
            if (b.params.compressed_end <= b.ram || b.params.compressed_end - b.ram > stored.size())
                fail("the ARM9 compressed end 0x{:08x} lies outside the binary", b.params.compressed_end);
            const size_t packed = b.params.compressed_end - b.ram;
            b.image = blz_decompress(stored.first(packed));
            b.image.insert(b.image.end(), stored.begin() + static_cast<ptrdiff_t>(packed), stored.end());
            b.compressed = true;
        } else {
            b.image.assign(stored.begin(), stored.end());
        }
    } else {
        // The ARM7 component's module parameters carry no nitrocode: find the one
        // block whose autoload list is consistent.
        b.image.assign(stored.begin(), stored.end());
        std::vector<u32> found;
        for (u32 at = 0; at + 28 <= b.image.size(); at += 4) {
            const ModuleParams p = read_params(b.image, b.ram, at);
            if (!plausible_params(p, b.ram, b.image.size()) || p.compressed_end != 0) continue;
            try {
                const auto list = read_autoloads(b.image, b.ram, p);
                if (list.empty() || list.back().source + list.back().size != p.autoload_list_start) continue;
            } catch (const Failure&) {
                continue;
            }
            found.push_back(at);
        }
        if (found.size() != 1) fail("found {} candidate ARM7 module parameter blocks; expected exactly one", found.size());
        b.params = read_params(b.image, b.ram, found[0]);
        b.params.words = 6;  // the seventh word is already code
        b.params.sdk_version = 0;
    }
    if (!plausible_params(b.params, b.ram, b.image.size()))
        fail("the {} module parameters at 0x{:08x} are inconsistent", cpu_name(cpu), b.params.address);
    b.autoloads = read_autoloads(b.image, b.ram, b.params);
    return b;
}

std::vector<OverlayEntry> overlay_table(std::span<const u8> rom, const NdsHeader& header, Cpu cpu) {
    const u32 offset = cpu == Cpu::arm9 ? header.ovt9_offset : header.ovt7_offset;
    const u32 size = cpu == Cpu::arm9 ? header.ovt9_size : header.ovt7_size;
    if (size % 32) fail("the {} overlay table size {} is not a multiple of 32", cpu_name(cpu), size);
    std::vector<OverlayEntry> table;
    const auto bytes = slice(rom, offset, size);
    for (u32 at = 0; at < size; at += 32) {
        OverlayEntry e;
        e.id = load<u32>(bytes, at);
        e.ram = load<u32>(bytes, at + 4);
        e.size = load<u32>(bytes, at + 8);
        e.bss = load<u32>(bytes, at + 12);
        e.sinit_start = load<u32>(bytes, at + 16);
        e.sinit_end = load<u32>(bytes, at + 20);
        e.file_id = load<u32>(bytes, at + 24);
        e.flags = load<u32>(bytes, at + 28);
        table.push_back(e);
    }
    return table;
}

NitroFs read_nitrofs(std::span<const u8> rom, const NdsHeader& header) {
    NitroFs fs;
    if (header.fat_size % 8) fail("the FAT size {} is not a multiple of 8", header.fat_size);
    const auto fat = slice(rom, header.fat_offset, header.fat_size);
    for (u32 at = 0; at < header.fat_size; at += 8) {
        FileRange r{load<u32>(fat, at), load<u32>(fat, at + 4)};
        if (r.end < r.start || r.end > rom.size()) fail("FAT entry {} (0x{:x}-0x{:x}) lies outside the ROM", at / 8, r.start, r.end);
        fs.fat.push_back(r);
    }
    const auto fnt = slice(rom, header.fnt_offset, header.fnt_size);
    fs.directories = load<u16>(fnt, 6);
    if (fs.directories == 0 || fs.directories > 4096) fail("the FNT declares {} directories", fs.directories);

    std::vector<bool> visited(fs.directories);
    auto walk = [&](auto&& self, u32 dir, const std::string& prefix, int depth) -> void {
        const u32 index = dir & 0xFFF;
        if (index >= fs.directories || visited[index] || depth > 64) fail("the FNT directory 0x{:x} is invalid or repeated", dir);
        visited[index] = true;
        const u32 table = load<u32>(fnt, u64{index} * 8);
        u32 file = load<u16>(fnt, u64{index} * 8 + 4);
        u64 at = table;
        for (;;) {
            const u8 kind = load<u8>(fnt, at++);
            if (kind == 0) break;
            if (kind == 0x80) fail("the FNT has a reserved entry type at 0x{:x}", at - 1);
            const u32 length = kind & 0x7F;
            const auto name = slice(fnt, at, length);
            at += length;
            std::string escaped;
            bool changed = false;
            for (const u8 c : name) {
                if (c < 0x20 || c > 0x7E || std::string_view("<>:\"/\\|?*%").find(static_cast<char>(c)) != std::string_view::npos) {
                    escaped += std::format("%{:02X}", c);
                    changed = true;
                } else escaped += static_cast<char>(c);
            }
            if (kind & 0x80) {
                const u16 sub = load<u16>(fnt, at);
                at += 2;
                self(self, sub, prefix + escaped + "/", depth + 1);
            } else {
                if (file >= fs.fat.size()) fail("the FNT names file {}, beyond the FAT's {}", file, fs.fat.size());
                NitroFile f;
                f.id = file;
                f.path = prefix + escaped;
                if (changed) f.raw_name = hex(name);
                f.range = fs.fat[file];
                fs.files.push_back(std::move(f));
                ++file;
            }
        }
    };
    walk(walk, 0xF000, "", 0);
    std::sort(fs.files.begin(), fs.files.end(), [](const NitroFile& a, const NitroFile& b) { return a.id < b.id; });
    return fs;
}

Banner read_banner(std::span<const u8> rom, const NdsHeader& header) {
    Banner b;
    if (!header.banner_offset) return b;
    const auto bytes = slice(rom, header.banner_offset, 0x840);
    b.version = load<u16>(bytes, 0);
    b.crc = load<u16>(bytes, 2);
    b.computed_crc = crc16(bytes.subspan(0x20, 0x820));
    for (int i = 0; i < 6; ++i) b.titles.push_back(utf16_field(bytes.subspan(0x240 + 0x100 * i, 0x100)));
    return b;
}

}  // namespace ndogs
