#pragma once
// The 2D video pipeline's data (DESIGN.txt section 4, step 4): what one frame's rendering reads (FrameInput), the per-line register state both composers
// share, and what they produce. Plain data: the machine (system/video_system.cpp), a raw snapshot (system/replay.cpp) and the known-answer tests all build a
// FrameInput; the CPU reference (video/ppu_reference.cpp) and the GPU composer (graphics/ppu_gpu.cpp) consume it.

#include <array>
#include <cstring>
#include <string>
#include <vector>

#include <memory>

#include "common/bytes.h"
#include "video/gx.h"

namespace ndogs::video {

inline constexpr u32 kWidth = 256, kHeight = 192;

// VRAM banks A-I in one array, in the order and at the offsets of the machine's physical memory (system/hostmem.h, which static-asserts the same values).
inline constexpr u32 kVramBytes = 0xA4000;
inline constexpr u32 kBankOffset[9] = {0x00000, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xA0000};
inline constexpr u32 kBankSize[9] = {0x20000, 0x20000, 0x20000, 0x20000, 0x10000, 0x4000, 0x4000, 0x8000, 0x4000};

// The registers of each 2D engine as the machine stores them: byte i is the register byte at 0x04000000 + i (engine A) or 0x04001000 + i (engine B).
inline constexpr u32 kRegBytes = 0x70;
// Register offsets (GBATEK, DS 2D Engine I/O Map).
enum RegOffset : u32 {
    kDispcnt = 0x00, kBg0cnt = 0x08, kBg0hofs = 0x10, kBg2pa = 0x20, kBg2x = 0x28, kBg2y = 0x2C, kBg3pa = 0x30, kBg3x = 0x38, kBg3y = 0x3C, kWin0h = 0x40, kWin1h = 0x42, kWin0v = 0x44,
    kWin1v = 0x46, kWinin = 0x48, kWinout = 0x4A, kMosaic = 0x4C, kBldcnt = 0x50, kBldalpha = 0x52, kBldy = 0x54, kDisp3dcnt = 0x60, kDispcapcnt = 0x64, kMmemFifo = 0x68, kMasterBright = 0x6C,
};
// Non-2D registers the frame depends on, in the same change log: POWCNT1 and VRAMCNT_A-I.
inline constexpr u32 kLogPowcnt1 = 0x2000, kLogVramcnt = 0x2100;

// One logged register write: `line` is the scanline it happened on (0-262), `offset` as above (+0x1000 for engine B).
struct RegWrite {
    u16 line = 0, offset = 0;
    u8 width = 0, source = 0;  // source: 0 the ARM9, 1 the ARM7, 2 a DMA channel
    u16 reserved = 0;
    u32 value = 0;
};
static_assert(sizeof(RegWrite) == 12);

// The registers of one engine on one scanline, as 32-bit words (the GPU reads the same array). All values are what the engine uses on that line: a register written
// during the previous line is in, one written during this line is not (writes take effect on the next line; see frontend.cpp).
enum LineWord : u32 {
    kLwDispcnt = 0, kLwBgcnt = 1,           // 1-4: BG0CNT-BG3CNT
    kLwBgOfs = 5,                           // 5-8: BGxHOFS | BGxVOFS << 16
    kLwBg2Pab = 9, kLwBg2Pcd = 10, kLwBg2X = 11, kLwBg2Y = 12,   // PA | PB << 16; PC | PD << 16; the reference point the engine uses on this line (signed 28 bits)
    kLwBg3Pab = 13, kLwBg3Pcd = 14, kLwBg3X = 15, kLwBg3Y = 16,
    kLwWin01H = 17, kLwWin01V = 18, kLwWinInOut = 19, kLwMosaic = 20, kLwBld = 21,  // WIN0H | WIN1H << 16; WIN0V | WIN1V << 16; WININ | WINOUT << 16; MOSAIC; BLDCNT | BLDALPHA << 16
    kLwBldy = 22, kLwMasterBright = 23, kLwWinLatch = 24,   // bit 0: window 0's vertical range holds on this line, bit 1: window 1's
    kLwCount = 32,
};
struct LineRegs {
    u32 w[kLwCount] = {};
};

// VRAM as the renderer sees it: regions of the 2D engines' address space made of 16 KiB pages, each page a bank's bytes (offset in the VRAM array) or unmapped.
enum Region : u32 { kBgA, kObjA, kBgB, kObjB, kExtBgA, kExtObjA, kExtBgB, kExtObjB, kTex, kTexPal, kRegionCount };
inline constexpr u32 kPageShift = 14, kPageBytes = 1u << kPageShift;
inline constexpr u32 kRegionPageCount[kRegionCount] = {32, 16, 8, 8, 2, 1, 2, 1, 32, 8};   // BG A 512K, OBJ A 256K, BG B 128K, OBJ B 128K, extended palettes 32K, 8K, 32K, 8K, texture slots 0-3 (512K), texture palette slots 0-5 (96K; two pages of the 128K window are never mapped)
inline constexpr u32 kUnmapped = 0xFFFFFFFFu;
struct VramMap {
    u32 page[kRegionCount][32];
    bool lcdc[4] = {};   // banks A-D allocated to LCDC (MST 0): what display capture and the VRAM display mode need
};
// The BG and OBJ windows are visible at the same offsets to ARM9 and both renderers.
// Some address bits are not decoded for small banks (melonDS GPU.cpp MapVRAM_FG/H/I).
inline void for_each_2d_window(int bank, u32 mst, u32 ofs, auto put) {
    if (bank <= 3) {
        if (mst == 1) put(kBgA, 0x20000 * ofs);
        else if (mst == 2 && bank <= 1) put(kObjA, 0x20000 * (ofs & 1));
        else if (mst == 4 && bank == 2) put(kBgB, 0);
        else if (mst == 4 && bank == 3) put(kObjB, 0);
    } else if (bank == 4) {
        if (mst == 1 || mst == 2) put(mst == 1 ? kBgA : kObjA, 0);
    } else if (bank <= 6) {
        if (mst == 1 || mst == 2) {
            const u32 base = 0x4000 * (ofs & 1) + 0x10000 * (ofs >> 1);
            put(mst == 1 ? kBgA : kObjA, base);
            put(mst == 1 ? kBgA : kObjA, base + 0x8000);
        }
    } else if (bank == 7 && mst == 1) {
        put(kBgB, 0);
        put(kBgB, 0x10000);
    } else if (bank == 8) {
        if (mst == 1)
            for (u32 addr : {0x8000u, 0xC000u, 0x18000u, 0x1C000u}) put(kBgB, addr);
        if (mst == 2)
            for (u32 addr = 0; addr < 0x20000; addr += kPageBytes) put(kObjB, addr);
    }
}

// Resolves VRAMCNT_A-I into the map (GBATEK, DS Memory Control - VRAM). Returns "" or why not: two banks mapped over the same addresses (the hardware ORs them).
std::string build_vram_map(const u8 vramcnt[9], VramMap& map);

// Window Y latches carried between frames: bit 0 window 0, bit 1 window 1, per engine.
struct WindowLatch {
    u8 active[2] = {};
};

// Everything one frame's composition reads. VRAM is what the machine held when the visible lines began; the palette and the OAM may change on a scanline (a CPU store or a
// DMA in a line's blanking), so each is kept as the versions that were current, with the version each scanline uses.
using Block2K = std::array<u8, 0x800>;
struct FrameInput {
    LineRegs line[2][kHeight];
    const u8* borrowed_vram = nullptr;   // kVramBytes kept alive by the machine for the render
    std::vector<u8> vram_own;
    std::vector<Block2K> palette_versions, oam_versions;   // version 0 is the content at line 0; a later version starts on the scanline that first used it
    u8 palette_version[kHeight] = {}, oam_version[kHeight] = {};
    std::vector<VramMap> maps;                     // the VRAM page maps in effect: VRAMCNT may be written during the visible lines, then a later line uses a later map
    u8 map_version[kHeight] = {};
    std::array<u16, kHeight> powcnt1;             // per line: bit 0 the LCDs are on, bit 9 engine B is, bit 15 sends engine A to the upper LCD
    u32 dispcapcnt = 0;                            // DISPCAPCNT at line 0 of the frame
    bool capture = false;                          // bit 31 of it: the capture runs during this frame
    std::shared_ptr<const std::vector<gx::Polygon>> polygons3d;   // the polygon list the last SWAP_BUFFERS handed to the rendering engine (empty or null: nothing is drawn)
    gx::RenderRegisters regs3d;                                   // the 3D registers latched at that VBlank
    std::vector<u16> mmem;                         // the 256x192 words the main memory display FIFO delivered this frame (empty: none)
    std::vector<std::string> problems;             // why the frame cannot be rendered exactly (a feature that stops it)
    FrameInput() {
        powcnt1.fill(0x820F);
        maps.assign(1, VramMap{});
        std::memset(maps[0].page, 0xFF, sizeof maps[0].page);
        palette_versions.assign(1, Block2K{});
        oam_versions.assign(1, Block2K{});
    }
    // The swap is its own inverse. With bit 15 set engine A drives the top LCD, otherwise B does.
    int upper_engine(u32 y) const { return (powcnt1[y] & 0x8000) ? 0 : 1; }
    int screen_for(int engine, u32 y) const { return engine ^ upper_engine(y); }
    const VramMap& map_at(u32 line) const { return maps[map_version[line]]; }
    // Derive the address from this frame's storage so copies and moves cannot alias an old buffer.
    const u8* vram_data() const {
        if (vram_own.empty()) return borrowed_vram;
        return vram_own.size() == kVramBytes ? vram_own.data() : nullptr;
    }
    void own_vram() {
        vram_own.assign(kVramBytes, 0);
        borrowed_vram = nullptr;
    }
};

// What a composer returns for a frame.
struct FrameOutput {
    // 8-bit RGBA (R in the low byte, alpha 0xFF) after master brightness: physical top and bottom LCDs, in that order.
    std::vector<u32> screen[2];
    // Engine A's composed graphics screen before master brightness, 6 bits per channel (r | g << 8 | b << 16): what capture reads as source A.
    std::vector<u32> pre_brightness;
    std::vector<u32> render3d;            // the 3D engine's image (256x192, r | g << 8 | b << 16 | a << 24 with 6-bit colour and 5-bit alpha), empty when the frame does not use it
    std::vector<u8> vram_after_capture;   // the VRAM array after capture (empty when no capture ran)
    std::vector<std::string> problems;    // features the frame uses that the composer does not implement: the frame is not rendered
    u32 sprite_limit_lines[2] = {};       // scanlines on which the OBJ time limit cut sprites off
    u32 flags = 0;                        // data-dependent problems (kFlag*), found while composing
    u64 vram_pages_read[3] = {};          // the reference only: bit i of the 4 KiB pages of the VRAM array the composition read (GPU output leaves it zero)
    FrameOutput() {
        screen[0].assign(kWidth * kHeight, 0);
        screen[1].assign(kWidth * kHeight, 0);
        pre_brightness.assign(kWidth * kHeight, 0);
    }
};

// Problems only the composition can find (the pixels it reads decide): bit i of FrameOutput::flags, with the text to report.
enum Flag : u32 {
    kFlagBitmapObjAlphaA = 1u << 0, kFlagBitmapObjAlphaB = 1u << 1,   /* no longer raised: the bitmap OBJ alpha is modelled */ kFlagExtBgUnmappedA = 1u << 2, kFlagExtBgUnmappedB = 1u << 3, kFlagExtObjUnmappedA = 1u << 4, kFlagExtObjUnmappedB = 1u << 5,
    kFlagLargeBitmapSize = 1u << 6,
};
const char* flag_text(u32 bit);

inline constexpr u32 capture_height(u32 dispcapcnt) {
    const u32 size = (dispcapcnt >> 20) & 3;
    return size == 1 ? 64 : size == 3 ? 192 : 128;
}

// The bytes display capture writes (kBankOffset-based, wrapped within the 128 KiB window of the bank): up to two ranges. Returns their count (0 without a capture).
struct ByteRange {
    u32 offset = 0, size = 0;
};
int capture_ranges(u32 dispcapcnt, ByteRange out[2]);

// ---- colour (GBATEK gives no expansion rule: these two functions are the modelling decision, one place for both composers' constants)
// A palette colour is 15 bits (5 per channel); the engines blend and brighten in 6 bits per channel (GBATEK, DS Video Stuff: master brightness works "for 6-bit R, G, B
// intensities") and the screens show those 6 bits. A 5-bit channel becomes 6 bits by shifting left one (the least significant bit is zero: pure white is 62, not 63).
inline constexpr u32 expand5(u32 c5) { return c5 << 1; }
// DESIGN.txt section 4: 6-bit output widened to 8 bits by bit replication.
inline constexpr u32 widen6(u32 c6) { return (c6 << 2) | (c6 >> 4); }

// The coordinates of a window X range and Y latch rules etc. are in ppu_reference.cpp and frontend.cpp, each cited there.

}  // namespace ndogs::video
