#pragma once
// nintendogs-tool verify / extract: check the player's ROM, then unpack the
// supported build into data/local/ and record what was found in knowledge/.

#include "common/file.h"
#include "common/json.h"
#include "install/rom.h"

namespace ndogs {

struct InstallPaths {
    fs::path game;       // folder holding the .nds file (searched recursively)
    fs::path rom;        // a ROM chosen explicitly (--rom), else empty
    fs::path local;      // data/local
    fs::path knowledge;  // knowledge
};

// The verified ROM, held in memory.
struct VerifiedRom {
    fs::path path;
    std::vector<u8> bytes;
    std::string kind;  // "full" (the 256 Mbit dump) or "trimmed" (cut at the used size)
    std::string sha256, used_sha256;
    u32 crc32 = 0;
    NdsHeader header;
};

// Checks `rom.bytes` and fills in the rest (`path` only names it in the answer): empty when it is the
// supported build, else why not.
std::string rom_mismatch(VerifiedRom& rom);

// Finds and verifies the ROM; fails naming the mismatch when it is not the
// supported build.
VerifiedRom verify_rom(const InstallPaths& paths);

// Both write a structured result into `result` and return the process exit code.
int command_verify(const InstallPaths& paths, JsonWriter& result);
int command_extract(const InstallPaths& paths, JsonWriter& result);

}  // namespace ndogs
