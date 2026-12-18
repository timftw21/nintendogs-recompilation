#include <algorithm>

#include "video/types.h"

namespace ndogs::video {

const char* flag_text(u32 bit) {
    switch (bit) {
        case kFlagBitmapObjAlphaA: return "engine A: a bitmap OBJ with an alpha value other than 15 (attr2 bits 12-15): GBATEK does not give the blend rule";
        case kFlagBitmapObjAlphaB: return "engine B: a bitmap OBJ with an alpha value other than 15 (attr2 bits 12-15): GBATEK does not give the blend rule";
        case kFlagExtBgUnmappedA: return "engine A: a BG reads an extended palette slot with no VRAM bank mapped there (GBATEK does not say what that reads)";
        case kFlagExtBgUnmappedB: return "engine B: a BG reads an extended palette slot with no VRAM bank mapped there (GBATEK does not say what that reads)";
        case kFlagExtObjUnmappedA: return "engine A: OBJs read extended palettes with no VRAM bank mapped there (GBATEK does not say what that reads)";
        case kFlagExtObjUnmappedB: return "engine B: OBJs read extended palettes with no VRAM bank mapped there (GBATEK does not say what that reads)";
        case kFlagLargeBitmapSize: return "engine A: a large screen bitmap BG with size 2 or 3, which GBATEK does not define";
    }
    return "an unknown composition problem";
}

int capture_ranges(u32 dispcapcnt, ByteRange out[2]) {
    if (!(dispcapcnt & 0x80000000u)) return 0;
    const u32 bank = (dispcapcnt >> 16) & 3, offset = ((dispcapcnt >> 18) & 3) * 0x8000, size = (dispcapcnt >> 20) & 3;
    const u32 width = size == 0 ? 128 : 256, height = capture_height(dispcapcnt);
    const u32 bytes = width * height * 2;
    // GBATEK, DS Video Capture: the write address wraps within the bank's 128 KiB (the offset field 0-3 times 0x8000 plus the pixels written).
    const u32 first = std::min(bytes, 0x20000u - offset);
    out[0] = {kBankOffset[bank] + offset, first};
    if (first == bytes) return 1;
    out[1] = {kBankOffset[bank], bytes - first};
    return 2;
}

}  // namespace ndogs::video
