#pragma once
// The NDS cartridge image: header, the two CPU binaries with their module
// parameters and autoload blocks, the ARM9 overlay table, NitroFS and the
// banner. Everything here reads the ROM as a byte span and checks bounds.

#include "common/bytes.h"

namespace ndogs {

enum class Cpu : u8 { arm9, arm7 };
std::string_view cpu_name(Cpu cpu);

struct NdsHeader {
    std::string title, game_code, maker;
    u8 unit_code = 0, seed_select = 0, device_capacity = 0, region = 0, rom_version = 0, autostart = 0;
    u32 arm9_offset = 0, arm9_entry = 0, arm9_ram = 0, arm9_size = 0;
    u32 arm7_offset = 0, arm7_entry = 0, arm7_ram = 0, arm7_size = 0;
    u32 fnt_offset = 0, fnt_size = 0, fat_offset = 0, fat_size = 0;
    u32 ovt9_offset = 0, ovt9_size = 0, ovt7_offset = 0, ovt7_size = 0;
    u32 rom_control_normal = 0, rom_control_key1 = 0;
    u32 banner_offset = 0;
    u16 secure_area_crc = 0, secure_transfer_timeout = 0;
    u32 arm9_autoload_hook = 0, arm7_autoload_hook = 0;
    u64 secure_area_disable = 0;
    u32 used_rom_size = 0, header_size = 0;
    u16 logo_crc = 0, header_crc = 0;
    u16 computed_logo_crc = 0, computed_header_crc = 0;
};

NdsHeader parse_header(std::span<const u8> rom);

// The SDK's _start_ModuleParams block (seven words; the ARM9's is followed by
// the "nitrocode" magic and found from the footer after the binary).
struct ModuleParams {
    u32 address = 0;  // where the block sits in RAM
    u32 autoload_list_start = 0, autoload_list_end = 0, autoload_start = 0;
    u32 bss_start = 0, bss_end = 0, compressed_end = 0, sdk_version = 0;
    bool nitrocode = false;  // followed by the "nitrocode" words
    u32 words = 7;           // the ARM7 component's block has six: no SDK version
};

struct Autoload {
    u32 ram = 0, size = 0, bss = 0;
    u32 source = 0;  // RAM address of its bytes inside the loaded binary
};

// One CPU's program as the firmware loads it, unpacked.
struct Binary {
    Cpu cpu = Cpu::arm9;
    u32 ram = 0, entry = 0;
    u32 stored_size = 0;          // bytes in the ROM
    bool compressed = false;      // BLZ up to params.compressed_end
    std::vector<u8> image;        // the binary at `ram`, unpacked
    ModuleParams params;
    std::vector<Autoload> autoloads;
    bool secure_area_decrypted = false;  // ARM9 only: starts with E7FFDEFF E7FFDEFF
};

Binary load_binary(std::span<const u8> rom, const NdsHeader& header, Cpu cpu);

struct OverlayEntry {
    u32 id = 0, ram = 0, size = 0, bss = 0, sinit_start = 0, sinit_end = 0, file_id = 0;
    u32 flags = 0;  // stored-size word: low 24 bits packed size, bit 24 compressed
    bool compressed() const { return (flags >> 24) & 1; }
    u32 packed_size() const { return flags & 0xFFFFFF; }
};

std::vector<OverlayEntry> overlay_table(std::span<const u8> rom, const NdsHeader& header, Cpu cpu);

struct FileRange {
    u32 start = 0, end = 0;
};

struct NitroFile {
    u32 id = 0;
    std::string path;        // directories joined by '/'; bytes outside printable ASCII as %XX
    std::string raw_name;    // the name's bytes as stored, hex, when escaping changed it
    FileRange range;
};

struct NitroFs {
    std::vector<FileRange> fat;    // every FAT entry, overlays included
    std::vector<NitroFile> files;  // named files, by id
    u32 directories = 0;
};

NitroFs read_nitrofs(std::span<const u8> rom, const NdsHeader& header);

struct Banner {
    u16 version = 0;
    std::vector<std::string> titles;  // Japanese, English, French, German, Italian, Spanish (UTF-8)
    u16 crc = 0, computed_crc = 0;
};

Banner read_banner(std::span<const u8> rom, const NdsHeader& header);

}  // namespace ndogs
