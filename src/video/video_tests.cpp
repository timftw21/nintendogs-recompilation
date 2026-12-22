// Known-answer tests of the 2D pipeline (video_tests.h). Expected values come from GBATEK's description of each rule and are worked out in the comments.

#include "video/video_tests.h"

#include <cstdio>
#include <format>
#include <functional>

#include "video/compare.h"
#include "video/frontend.h"
#include "video/ppu_reference.h"
#include "video/raster_tests.h"

namespace ndogs::video {

namespace {

// 15-bit colours.
constexpr u16 kRed = 0x001F, kGreen = 0x03E0, kBlue = 0x7C00, kYellow = 0x03FF;

// What the screen shows for a 5-bit-per-channel colour, worked out from the rules: 5 bits become 6 by shifting left one (the modelling decision), 6 become 8 by bit replication
// (DESIGN.txt section 4). 31 -> 62 -> 251, 16 -> 32 -> 130, 8 -> 16 -> 65, 0 -> 0.
constexpr u32 ch8(u32 v6) { return (v6 << 2) | (v6 >> 4); }
constexpr u32 px5(u32 r, u32 g, u32 b) { return 0xFF000000u | ch8(r * 2) | (ch8(g * 2) << 8) | (ch8(b * 2) << 16); }
constexpr u32 px6(u32 r, u32 g, u32 b) { return 0xFF000000u | ch8(r) | (ch8(g) << 8) | (ch8(b) << 16); }
constexpr u32 kPxRed = px5(31, 0, 0), kPxGreen = px5(0, 31, 0), kPxBlue = px5(0, 0, 31), kPxYellow = px5(31, 31, 0), kPxWhite = px5(31, 31, 31), kPxBlack = px5(0, 0, 0);
static_assert(kPxRed == 0xFF0000FBu && kPxWhite == 0xFFFBFBFBu, "62 widens to 251");

struct Checks {
    std::string failures;
    void eq(const std::string& what, u32 got, u32 want) {
        if (got != want) failures += std::format("{}: got 0x{:08x}, want 0x{:08x}; ", what, got, want);
    }
    void yes(const std::string& what, bool ok) {
        if (!ok) failures += what + "; ";
    }
};

struct Fixture {
    FrameInput in;
    u8 vramcnt[9] = {0x81, 0x82, 0x84, 0x84, 0, 0, 0, 0, 0};   // A: BG of engine A, B: OBJ of engine A, C: BG of engine B, D: OBJ of engine B (GBATEK, DS Memory Control - VRAM)

    Fixture() {
        in.own_vram();
        remap();
        for (int e = 0; e < 2; ++e) {
            for (u32 y = 0; y < kHeight; ++y) in.line[e][y].w[kLwDispcnt] = 0x10000;   // display mode 1 (the graphics screen), nothing enabled
            for (u32 i = 0; i < 128; ++i) oam(e, i, 0x200, 0, 0);                        // every OBJ disabled (attribute 0 bit 9 without bit 8)
        }
    }
    void remap() {
        const std::string error = build_vram_map(vramcnt, in.maps[0]);
        if (!error.empty()) std::fprintf(stderr, "fixture: %s\n", error.c_str());
    }
    u8* vram() { return in.vram_own.data(); }
    // Writes through the page map of the engine's region (offsets as the engine addresses them).
    u8* rg(Region r, u32 off) {
        const u32 page = in.maps[0].page[r][off >> kPageShift];
        return page == kUnmapped ? nullptr : vram() + page + (off & (kPageBytes - 1));
    }
    u8* bg(int e) { return rg(e == 0 ? kBgA : kBgB, 0); }
    u8* obj(int e) { return rg(e == 0 ? kObjA : kObjB, 0); }
    void put16(Region r, u32 off, u32 v) {
        u8* p = rg(r, off);
        p[0] = static_cast<u8>(v);
        p[1] = static_cast<u8>(v >> 8);
    }
    void put8(Region r, u32 off, u32 v) { *rg(r, off) = static_cast<u8>(v); }
    void bgpal(int e, u32 index, u16 c) {
        u8* p = in.palette_versions[0].data() + e * 0x400 + index * 2;
        p[0] = static_cast<u8>(c), p[1] = static_cast<u8>(c >> 8);
    }
    void objpal(int e, u32 index, u16 c) {
        u8* p = in.palette_versions[0].data() + e * 0x400 + 0x200 + index * 2;
        p[0] = static_cast<u8>(c), p[1] = static_cast<u8>(c >> 8);
    }
    void oam(int e, u32 i, u32 a0, u32 a1, u32 a2, u32 a3 = 0) {
        u8* p = in.oam_versions[0].data() + e * 0x400 + i * 8;
        const u32 v[4] = {a0, a1, a2, a3};
        for (int k = 0; k < 4; ++k) p[2 * k] = static_cast<u8>(v[k]), p[2 * k + 1] = static_cast<u8>(v[k] >> 8);
    }
    // All scanlines of an engine.
    void all(int e, u32 w, u32 v) {
        for (u32 y = 0; y < kHeight; ++y) in.line[e][y].w[w] = v;
    }
    void lines(int e, u32 w, u32 y0, u32 y1, u32 v) {
        for (u32 y = y0; y < y1; ++y) in.line[e][y].w[w] = v;
    }
    void dispcnt(int e, u32 v) { all(e, kLwDispcnt, v); }
    // The matrix and reference point of BG2 or BG3 for a frame with no writes: the engine's reference point advances by PB and PD every line.
    void affine(int e, int n, s32 pa, s32 pb, s32 pc, s32 pd, s32 x0, s32 y0) {
        for (u32 y = 0; y < kHeight; ++y) {
            LineRegs& l = in.line[e][y];
            l.w[n == 2 ? kLwBg2Pab : kLwBg3Pab] = static_cast<u16>(pa) | (static_cast<u32>(static_cast<u16>(pb)) << 16);
            l.w[n == 2 ? kLwBg2Pcd : kLwBg3Pcd] = static_cast<u16>(pc) | (static_cast<u32>(static_cast<u16>(pd)) << 16);
            l.w[n == 2 ? kLwBg2X : kLwBg3X] = static_cast<u32>(x0 + pb * static_cast<s32>(y));
            l.w[n == 2 ? kLwBg2Y : kLwBg3Y] = static_cast<u32>(y0 + pd * static_cast<s32>(y));
        }
    }
    // A tile of 8x8 pixels: eight rows of eight characters, each a palette index in hexadecimal.
    void tile4(Region r, u32 char_base, u32 tile, std::initializer_list<const char*> rows) {
        u32 y = 0;
        for (const char* row : rows) {
            for (u32 x = 0; x < 8; x += 2) {
                const u32 lo = hex(row[x]), hi = hex(row[x + 1]);
                put8(r, char_base + tile * 32 + y * 4 + x / 2, lo | (hi << 4));
            }
            ++y;
        }
    }
    void tile8(Region r, u32 char_base, u32 tile, std::initializer_list<const char*> rows) {
        u32 y = 0;
        for (const char* row : rows) {
            for (u32 x = 0; x < 8; ++x) put8(r, char_base + tile * 64 + y * 8 + x, hex(row[x]));
            ++y;
        }
    }
    static u32 hex(char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; }
    // A tile all of one palette index.
    void solid4(Region r, u32 char_base, u32 tile, u32 index) {
        for (u32 i = 0; i < 32; ++i) put8(r, char_base + tile * 32 + i, index | (index << 4));
    }
    void solid8(Region r, u32 char_base, u32 tile, u32 index) {
        for (u32 i = 0; i < 64; ++i) put8(r, char_base + tile * 64 + i, index);
    }
};

struct Case {
    std::string name;
    std::function<void(Fixture&)> setup;
    std::function<void(const Fixture&, const FrameOutput&, Checks&)> verify;
};

u32 px(const FrameOutput& o, int e, u32 x, u32 y) { return o.screen[e][y * kWidth + x]; }
const char* at(u32 x, u32 y) {
    static char text[8][24];
    static int n = 0;
    char* t = text[n++ & 7];
    std::snprintf(t, 24, "(%u,%u)", x, y);
    return t;
}
#define EXPECT_PX(o, e, x, y, want) c.eq(std::format("{} screen pixel {}", (e) == 0 ? "top" : "bottom", at(x, y)), px(o, e, x, y), want)

// DISPCNT: bits 8-11 enable BG0-3, bit 12 OBJ, bit 13-14 WIN0/1, bit 15 OBJ window; bits 16-17 display mode (1 = graphics).
constexpr u32 kGraphics = 0x10000, kBg0 = 0x100, kBg1 = 0x200, kBg2 = 0x400, kBg3 = 0x800, kObjOn = 0x1000;

// ---- backgrounds (GBATEK, DS Video BG Modes / Control; GBA LCD Video Controller BG text mode)

std::vector<Case> background_cases() {
    std::vector<Case> v;
    // Text BG, 16 colours: the map entry's tile number, flips and palette bank, tile 1 of char base 0 with a pixel at (0,0) = index 1 and at (7,1) = index 2.
    auto basic_tiles = [](Fixture& f) {
        f.bgpal(0, 0, kYellow);
        f.bgpal(0, 1, kRed);
        f.bgpal(0, 2, kGreen);
        f.bgpal(0, 17, kBlue);   // palette bank 1, index 1
        f.tile4(kBgA, 0, 1, {"10000000", "00000002", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
        f.put16(kBgA, 0x800 + 0, 1);                // map (0,0): tile 1
        f.put16(kBgA, 0x800 + 2, 0x400 | 1);        // (1,0): horizontal flip
        f.put16(kBgA, 0x800 + 4, 0x800 | 1);        // (2,0): vertical flip
        f.put16(kBgA, 0x800 + 6, (1 << 12) | 1);    // (3,0): palette bank 1
    };
    v.push_back({"text BG 4bpp: tile, flips, palette bank",
                 [=](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0);
                     f.all(0, kLwBgcnt, 1 << 8);   // char base 0, screen base 1 (0x800)
                     basic_tiles(f);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 0, 0, kPxRed);
                     EXPECT_PX(o, 0, 7, 1, kPxGreen);
                     EXPECT_PX(o, 0, 1, 0, kPxYellow);   // transparent pixel: the backdrop
                     EXPECT_PX(o, 0, 15, 0, kPxRed);     // horizontally flipped tile at x 8-15: source pixel 0 lands on x 15
                     EXPECT_PX(o, 0, 8, 1, kPxGreen);    // source (7,1) lands on (8,1)
                     EXPECT_PX(o, 0, 8, 0, kPxYellow);
                     EXPECT_PX(o, 0, 16, 7, kPxRed);     // vertically flipped: source row 0 lands on row 7
                     EXPECT_PX(o, 0, 16, 0, kPxYellow);
                     EXPECT_PX(o, 0, 24, 0, kPxBlue);    // palette bank 1: colour 16 + 1
                 }});
    v.push_back({"text BG: scroll offsets move the map",
                 [=](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0);
                     f.all(0, kLwBgcnt, 1 << 8);
                     basic_tiles(f);
                     f.all(0, kLwBgOfs, 4u | (1u << 16));   // BG0HOFS 4, BG0VOFS 1
                     f.lines(0, kLwBgOfs, 100, 102, 250u | (253u << 16));
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 3, 0, kPxGreen);    // screen (3,0) shows map (7,1)
                     EXPECT_PX(o, 0, 0, 0, kPxYellow);   // map (4,1) is empty
                     // HOFS 250, VOFS 253 on lines 100-101: screen (6,100) shows map (0, 97): tile row 12, empty.
                     EXPECT_PX(o, 0, 6, 100, kPxYellow);
                 }});
    v.push_back({"text BG: scroll wraps from the last row and column to the first",
                 [=](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0);
                     f.all(0, kLwBgcnt, 1 << 8);
                     basic_tiles(f);
                     f.all(0, kLwBgOfs, 250u | (253u << 16));
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     // Screen (6,3): map x = (6 + 250) mod 256 = 0, map y = (3 + 253) mod 256 = 0 -> tile 1 pixel (0,0) = red.
                     EXPECT_PX(o, 0, 6, 3, kPxRed);
                     // Screen (13,4): map (7, 1) = index 2 = green.
                     EXPECT_PX(o, 0, 13, 4, kPxGreen);
                 }});
    // The four screen sizes: the map is made of 256x256 blocks of 32x32 entries, 0x800 bytes each, in the order of GBATEK's picture (size 1: two side by side, 2: two stacked, 3: 2x2).
    for (u32 size = 1; size <= 3; ++size) {
        v.push_back({std::format("text BG: screen size {} reaches into its second block", size),
                     [=](Fixture& f) {
                         f.dispcnt(0, kGraphics | kBg0);
                         f.all(0, kLwBgcnt, (1 << 8) | (size << 14));
                         f.bgpal(0, 0, kYellow);
                         f.bgpal(0, 1, kRed);
                         f.tile4(kBgA, 0, 1, {"10000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                         const u32 block = size == 3 ? 3 : 1;
                         f.put16(kBgA, 0x800 + block * 0x800, 1);
                         f.all(0, kLwBgOfs, size == 1 ? 256u : size == 2 ? (256u << 16) : (256u | (256u << 16)));
                     },
                     [](const Fixture&, const FrameOutput& o, Checks& c) {
                         EXPECT_PX(o, 0, 0, 0, kPxRed);
                         EXPECT_PX(o, 0, 8, 0, kPxYellow);
                     }});
    }
    v.push_back({"text BG 8bpp: indices are palette entries, the map's palette bits are ignored",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0);
                     f.all(0, kLwBgcnt, (1 << 8) | 0x80);
                     f.bgpal(0, 0, kYellow);
                     f.bgpal(0, 1, kRed);
                     f.bgpal(0, 2, kGreen);
                     f.tile8(kBgA, 0, 1, {"10000000", "00000002", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.put16(kBgA, 0x800, (3 << 12) | 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 0, 0, kPxRed);
                     EXPECT_PX(o, 0, 7, 1, kPxGreen);
                 }});
    v.push_back({"text BG: DISPCNT bits 24-29 add 64K steps to the char and screen bases of engine A",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0 | (1u << 24) | (1u << 27));   // char base +0x10000, screen base +0x10000
                     f.all(0, kLwBgcnt, 0);                                      // BG0CNT char base 0, screen base 0
                     f.bgpal(0, 0, kYellow);
                     f.bgpal(0, 1, kRed);
                     f.tile4(kBgA, 0x10000, 1, {"10000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.put16(kBgA, 0x10000, 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 0, 0, kPxRed); }});
    v.push_back({"text BG of engine B: bank C maps there, DISPCNT bits 24-29 do not apply",
                 [](Fixture& f) {
                     f.dispcnt(1, kGraphics | kBg0 | (1u << 24) | (1u << 27));
                     f.all(1, kLwBgcnt, 1 << 8);
                     f.bgpal(1, 0, kBlue);
                     f.bgpal(1, 1, kGreen);
                     f.tile4(kBgB, 0, 1, {"10000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.put16(kBgB, 0x800, 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 1, 0, 0, kPxGreen);
                     EXPECT_PX(o, 1, 9, 0, kPxBlue);   // the backdrop is engine B's own palette entry 0
                 }});
    // Extended palettes (GBATEK, DS Video Extended Palettes): BG palettes of 16 x 256 colours per slot, slot = BG number (BG0 and BG1 may take 2 and 3 with BGxCNT bit 13).
    v.push_back({"text BG 8bpp with an extended palette: slot 0, palette number 2 from the map entry",
                 [](Fixture& f) {
                     f.vramcnt[4] = 0x84;   // bank E: extended BG palette of engine A
                     f.remap();
                     f.dispcnt(0, kGraphics | kBg0 | (1u << 30));
                     f.all(0, kLwBgcnt, (1 << 8) | 0x80);
                     f.bgpal(0, 0, kYellow);
                     f.tile8(kBgA, 0, 1, {"10000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.put16(kBgA, 0x800, (2 << 12) | 1);
                     f.put16(kExtBgA, (2 * 256 + 1) * 2, kGreen);
                     f.put16(kExtBgA, 2 * 0x2000 + (2 * 256 + 1) * 2, kBlue);   // slot 2, for the next case
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 0, 0, kPxGreen); }});
    v.push_back({"text BG 8bpp with an extended palette: BGxCNT bit 13 moves BG0 to slot 2",
                 [](Fixture& f) {
                     f.vramcnt[4] = 0x84;
                     f.remap();
                     f.dispcnt(0, kGraphics | kBg0 | (1u << 30));
                     f.all(0, kLwBgcnt, (1 << 8) | 0x80 | 0x2000);
                     f.bgpal(0, 0, kYellow);
                     f.tile8(kBgA, 0, 1, {"10000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.put16(kBgA, 0x800, (2 << 12) | 1);
                     f.put16(kExtBgA, (2 * 256 + 1) * 2, kGreen);
                     f.put16(kExtBgA, 2 * 0x2000 + (2 * 256 + 1) * 2, kBlue);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 0, 0, kPxBlue); }});
    v.push_back({"text BG with extended palettes and no bank mapped is flagged, not drawn from zeros silently",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0 | (1u << 30));
                     f.all(0, kLwBgcnt, (1 << 8) | 0x80);
                     f.tile8(kBgA, 0, 1, {"10000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.put16(kBgA, 0x800, 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { c.yes("the unmapped extended palette read is flagged", (o.flags & kFlagExtBgUnmappedA) != 0); }});
    // Mosaic (GBATEK, GBA LCD I/O Mosaic Function): MOSAIC bits 0-3 horizontal and 4-7 vertical size minus 1, BGxCNT bit 6 enables; a block takes its upper-left pixel.
    v.push_back({"text BG with mosaic: 4x2 blocks take their upper-left pixel",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0);
                     f.all(0, kLwBgcnt, (1 << 8) | 0x40);
                     f.all(0, kLwMosaic, 3u | (1u << 4));   // horizontal size 4, vertical size 2
                     f.bgpal(0, 0, kYellow);
                     f.bgpal(0, 1, kRed);
                     f.bgpal(0, 2, kGreen);
                     f.bgpal(0, 3, kBlue);
                     f.tile4(kBgA, 0, 1, {"12120000", "30000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.put16(kBgA, 0x800, 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     // Row 0: pixels 0-3 take pixel 0 (index 1, red); pixels 4-7 take pixel 4 (index 0): backdrop. Row 1 repeats row 0 (the block is two lines tall).
                     for (u32 x = 0; x < 4; ++x) {
                         EXPECT_PX(o, 0, x, 0, kPxRed);
                         EXPECT_PX(o, 0, x, 1, kPxRed);
                     }
                     EXPECT_PX(o, 0, 4, 0, kPxYellow);
                     // Row 2 starts the next block of lines: row 2 of the tile is empty.
                     EXPECT_PX(o, 0, 0, 2, kPxYellow);
                 }});
    // Affine BG (BG2 in mode 2: 8-bit map entries): texel = reference point + (PA, PC) * x, in 1/256 texel steps; the reference point advances by (PB, PD) every line.
    auto affine_tiles = [](Fixture& f, u32 cnt_extra) {
        f.dispcnt(0, kGraphics | kBg2 | 2);   // BG mode 2: BG2 and BG3 are affine
        f.all(0, kLwBgcnt + 2, (1 << 8) | cnt_extra);   // screen base 1 (0x800), char base 0, 128x128
        f.bgpal(0, 0, kYellow);
        f.bgpal(0, 1, kRed);
        f.bgpal(0, 2, kGreen);
        f.tile8(kBgA, 0, 1, {"10100000", "00000000", "00000000", "20000000", "00000000", "00000000", "00000000", "00000000"});
        f.put8(kBgA, 0x800, 1);   // map (0,0): tile 1
    };
    v.push_back({"affine BG: identity matrix, transparent outside the 128x128 map",
                 [=](Fixture& f) {
                     affine_tiles(f, 0);
                     f.affine(0, 2, 0x100, 0, 0, 0x100, 0, 0);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 0, 0, kPxRed);
                     EXPECT_PX(o, 0, 1, 0, kPxYellow);
                     EXPECT_PX(o, 0, 2, 0, kPxRed);
                     EXPECT_PX(o, 0, 0, 3, kPxGreen);
                     EXPECT_PX(o, 0, 130, 0, kPxYellow);   // beyond the map: transparent without the wrap bit
                 }});
    v.push_back({"affine BG: the area-overflow bit wraps the map around",
                 [=](Fixture& f) {
                     affine_tiles(f, 0x2000);
                     f.affine(0, 2, 0x100, 0, 0, 0x100, 0, 0);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 128, 0, kPxRed);   // texel 128 wraps to 0
                     EXPECT_PX(o, 0, 130, 0, kPxRed);
                     EXPECT_PX(o, 0, 128, 128, kPxRed);
                 }});
    v.push_back({"affine BG: PA = PD = 0x80 magnifies two times",
                 [=](Fixture& f) {
                     affine_tiles(f, 0);
                     f.affine(0, 2, 0x80, 0, 0, 0x80, 0, 0);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 0, 0, kPxRed);
                     EXPECT_PX(o, 0, 1, 0, kPxRed);
                     EXPECT_PX(o, 0, 2, 0, kPxYellow);   // texel 1 is empty
                     EXPECT_PX(o, 0, 4, 0, kPxRed);      // texel 2
                     EXPECT_PX(o, 0, 5, 1, kPxRed);      // line 1 is still texel row 0
                     EXPECT_PX(o, 0, 0, 6, kPxGreen);    // texel row 3 holds the green pixel: lines 6 and 7
                     EXPECT_PX(o, 0, 1, 7, kPxGreen);
                 }});
    v.push_back({"affine BG: a transposing matrix (PA = PD = 0, PB = PC = 0x100) swaps x and y",
                 [=](Fixture& f) {
                     affine_tiles(f, 0);
                     f.affine(0, 2, 0, 0x100, 0x100, 0, 0, 0);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     // Screen (x,y) shows texel (y,x): the green texel (0,3) is at screen (3,0), the red texels (0,0) and (2,0) at screen (0,0) and (0,2).
                     EXPECT_PX(o, 0, 3, 0, kPxGreen);
                     EXPECT_PX(o, 0, 0, 0, kPxRed);
                     EXPECT_PX(o, 0, 0, 2, kPxRed);
                     EXPECT_PX(o, 0, 2, 0, kPxYellow);
                 }});
    v.push_back({"affine BG: a reference point left of the map is transparent, or wraps with the overflow bit",
                 [=](Fixture& f) {
                     affine_tiles(f, 0x2000);
                     f.put8(kBgA, 0x800 + 15, 1);   // map (15,0): tile 1 at texels 120-127
                     f.affine(0, 2, 0x100, 0, 0, 0x100, -8 * 256, 0);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     // Screen x 0 shows texel -8, which wraps to 120: tile 1's pixel (0,0) is red; x 2 shows texel 122 = tile pixel 2: red.
                     EXPECT_PX(o, 0, 0, 0, kPxRed);
                     EXPECT_PX(o, 0, 2, 0, kPxRed);
                     EXPECT_PX(o, 0, 1, 0, kPxYellow);
                 }});
    // Extended BG, 16-bit map entries (mode 3, BG3): flips and a palette number, 256-colour tiles.
    v.push_back({"extended BG with 16-bit map entries: tile, flips",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg3 | 3);
                     f.all(0, kLwBgcnt + 3, 1 << 8);   // bit 7 clear: tiled; 128x128; screen base 0x800
                     f.bgpal(0, 0, kYellow);
                     f.bgpal(0, 1, kRed);
                     f.bgpal(0, 2, kGreen);
                     f.tile8(kBgA, 0, 1, {"10000002", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.put16(kBgA, 0x800, 1);
                     f.put16(kBgA, 0x802, 0x400 | 1);   // horizontally flipped
                     f.put16(kBgA, 0x820, 0x800 | 1);   // map row 1, vertically flipped (a 128 pixel wide map has 16 entries = 32 bytes a row)
                     f.affine(0, 3, 0x100, 0, 0, 0x100, 0, 0);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 0, 0, kPxRed);
                     EXPECT_PX(o, 0, 7, 0, kPxGreen);
                     EXPECT_PX(o, 0, 8, 0, kPxGreen);    // flipped: source pixel 7 lands on x 8
                     EXPECT_PX(o, 0, 15, 0, kPxRed);
                     EXPECT_PX(o, 0, 0, 15, kPxRed);     // map row 1, vertical flip: source row 0 lands on row 7 of the tile (line 8 + 7)
                     EXPECT_PX(o, 0, 0, 8, kPxYellow);
                 }});
    // Extended BG, 256-colour bitmap (mode 5, BG2: BGxCNT bit 7 set, bit 2 clear).
    v.push_back({"extended BG 256-colour bitmap: base from BGxCNT bits 8-12 in 16K steps, DISPCNT's screen base does not apply",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg2 | 5 | (1u << 27));
                     f.all(0, kLwBgcnt + 2, 0x80 | (1 << 14) | (1 << 8));   // bitmap, 256x256, base 1 = 0x4000
                     f.bgpal(0, 0, kYellow);
                     f.bgpal(0, 3, kBlue);
                     f.put8(kBgA, 0x4000 + 5 * 256 + 10, 3);
                     f.affine(0, 2, 0x100, 0, 0, 0x100, 0, 0);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 10, 5, kPxBlue);
                     EXPECT_PX(o, 0, 11, 5, kPxYellow);
                     EXPECT_PX(o, 0, 10, 4, kPxYellow);
                 }});
    // Extended BG, direct-colour bitmap: 15-bit colour, bit 15 set to be visible.
    for (u32 size = 0; size < 4; ++size) {
        v.push_back({std::format("extended BG direct-colour bitmap, size {}: bit 15 is the visibility flag", size),
                     [=](Fixture& f) {
                         static const u32 widths[4] = {128, 256, 512, 512};
                         f.dispcnt(0, kGraphics | kBg2 | 5);
                         f.all(0, kLwBgcnt + 2, 0x84 | (size << 14) | (1 << 8));
                         f.bgpal(0, 0, kYellow);
                         const u32 w = widths[size];
                         f.put16(kBgA, 0x4000 + (2 * w + 3) * 2, 0x8000 | kRed);
                         f.put16(kBgA, 0x4000 + (2 * w + 4) * 2, kGreen);   // bit 15 clear: transparent
                         f.put16(kBgA, 0x4000 + (2 * w + 5) * 2, 0x8000 | kBlue);
                         f.affine(0, 2, 0x100, 0, 0, 0x100, 0, 0);
                     },
                     [](const Fixture&, const FrameOutput& o, Checks& c) {
                         EXPECT_PX(o, 0, 3, 2, kPxRed);
                         EXPECT_PX(o, 0, 4, 2, kPxYellow);
                         EXPECT_PX(o, 0, 5, 2, kPxBlue);
                     }});
    }
    // Large screen bitmap (mode 6, BG2): 512x1024 or 1024x512, 256 colours, base at VRAM 0 whatever BGxCNT says.
    for (u32 size = 0; size < 2; ++size) {
        v.push_back({std::format("large BG bitmap, size {}: {}", size, size == 0 ? "512x1024" : "1024x512"),
                     [=](Fixture& f) {
                         f.vramcnt[0] = 0x81, f.vramcnt[1] = 0x89, f.vramcnt[2] = 0x91, f.vramcnt[3] = 0x99;   // A-D one after the other as engine A's BG: 512K
                         f.remap();
                         f.dispcnt(0, kGraphics | kBg2 | 6);
                         f.all(0, kLwBgcnt + 2, (size << 14) | (5 << 8));
                         f.bgpal(0, 0, kYellow);
                         f.bgpal(0, 3, kBlue);
                         const u32 w = size == 0 ? 512 : 1024;
                         const u32 tx = size == 0 ? 7 : 700, ty = size == 0 ? 600 : 3;
                         f.put8(kBgA, ty * w + tx, 3);
                         f.affine(0, 2, 0x100, 0, 0, 0x100, static_cast<s32>(tx - 7) * 256, static_cast<s32>(ty) * 256);
                     },
                     [](const Fixture&, const FrameOutput& o, Checks& c) {
                         EXPECT_PX(o, 0, 7, 0, kPxBlue);
                         EXPECT_PX(o, 0, 8, 0, kPxYellow);
                         EXPECT_PX(o, 0, 7, 1, kPxYellow);
                     }});
    }
    return v;
}


// ---- sprites (GBATEK, GBA LCD OBJ Attributes, DS Video OBJs)
// Attribute 0: Y 0-7, rotation/scaling 8, double size (with 8) or disable (without) 9, mode 10-11 (0 normal, 1 semi-transparent, 2 OBJ window, 3 bitmap), mosaic 12, 256 colours 13,
// shape 14-15. Attribute 1: X 0-8, rotation group 9-13 (or horizontal flip 12, vertical flip 13), size 14-15. Attribute 2: tile 0-9, priority 10-11, palette 12-15.

constexpr u32 kObj1d = 0x10;   // DISPCNT bit 4: tile OBJ mapping 1D

std::vector<Case> sprite_cases() {
    std::vector<Case> v;
    auto base = [](Fixture& f, u32 extra) {
        f.dispcnt(0, kGraphics | kObjOn | extra);
        f.bgpal(0, 0, kYellow);
        f.objpal(0, 1, kRed);
        f.objpal(0, 2, kGreen);
        f.objpal(0, 3, kBlue);
    };
    for (u32 variant = 0; variant < 3; ++variant) {
        const char* names[3] = {"normal", "horizontal flip", "vertical flip"};
        v.push_back({std::format("sprite 8x8 4bpp, 1D mapping, {}", names[variant]),
                     [=](Fixture& f) {
                         base(f, kObj1d);
                         f.tile4(kObjA, 0, 2, {"12000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                         f.oam(0, 0, 10, 20 | (variant == 1 ? 0x1000 : 0) | (variant == 2 ? 0x2000 : 0), 2);
                     },
                     [=](const Fixture&, const FrameOutput& o, Checks& c) {
                         if (variant == 0) {
                             EXPECT_PX(o, 0, 20, 10, kPxRed);
                             EXPECT_PX(o, 0, 21, 10, kPxGreen);
                             EXPECT_PX(o, 0, 22, 10, kPxYellow);
                             EXPECT_PX(o, 0, 20, 11, kPxYellow);
                             EXPECT_PX(o, 0, 19, 10, kPxYellow);
                         } else if (variant == 1) {
                             EXPECT_PX(o, 0, 27, 10, kPxRed);
                             EXPECT_PX(o, 0, 26, 10, kPxGreen);
                             EXPECT_PX(o, 0, 20, 10, kPxYellow);
                         } else {
                             EXPECT_PX(o, 0, 20, 17, kPxRed);
                             EXPECT_PX(o, 0, 21, 17, kPxGreen);
                             EXPECT_PX(o, 0, 20, 10, kPxYellow);
                         }
                     }});
    }
    v.push_back({"sprite 16x16 4bpp, 2D mapping: the tile row stride is 32 tiles",
                 [=](Fixture& f) {
                     base(f, 0);
                     f.tile4(kObjA, 0, 33, {"30000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});   // tile (1,1) of a sprite at tile 0: 0x400 + 0x20 = tile 33
                     f.oam(0, 0, 40, 30 | (1 << 14), 0);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 38, 48, kPxBlue);
                     EXPECT_PX(o, 0, 30, 40, kPxYellow);
                 }});
    v.push_back({"sprite 16x8 8bpp, 2D mapping: 64-byte tiles",
                 [=](Fixture& f) {
                     base(f, 0);
                     f.objpal(0, 5, kGreen);
                     f.tile8(kObjA, 0, 1, {"05000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});   // tile (1,0) at 0x40
                     f.oam(0, 0, 5 | 0x2000 | (1 << 14), 60, 0);   // 256 colours, horizontal shape, size 0: 16x8
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 69, 5, kPxGreen);
                     EXPECT_PX(o, 0, 68, 5, kPxYellow);
                 }});
    v.push_back({"sprite 16x16 8bpp, 1D mapping: tile number times 32 plus 64-byte tiles in row order",
                 [=](Fixture& f) {
                     base(f, kObj1d);
                     f.objpal(0, 6, kBlue);
                     f.tile8(kObjA, 0, 5, {"00000006", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});   // tile (1,1): 4 * 32 + (1 * 2 + 1) * 64 = 0x140
                     f.oam(0, 0, 100 | 0x2000, 80 | (1 << 14), 4);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 80 + 15, 108, kPxBlue); }});
    v.push_back({"sprite tile boundary: DISPCNT bits 20-21 = 1 makes 1D tile numbers 64 bytes apart",
                 [=](Fixture& f) {
                     base(f, kObj1d | (1u << 20));
                     f.tile4(kObjA, 0, 4, {"20000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});   // tile number 2 * 64 = 128 = tile 4 of 32 bytes
                     f.oam(0, 0, 10, 20, 2);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 20, 10, kPxGreen); }});
    v.push_back({"sprite partly left of the screen: X is a signed 9-bit number",
                 [=](Fixture& f) {
                     base(f, kObj1d);
                     f.solid4(kObjA, 0, 1, 1);
                     f.oam(0, 0, 20, 508, 1);   // -4
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     for (u32 x = 0; x < 4; ++x) EXPECT_PX(o, 0, x, 20, kPxRed);
                     EXPECT_PX(o, 0, 4, 20, kPxYellow);
                 }});
    v.push_back({"sprite near the bottom of the 256 line space wraps to the top (DS)",
                 [=](Fixture& f) {
                     base(f, kObj1d);
                     f.tile4(kObjA, 0, 1, {"11111111", "11111111", "11111111", "11111111", "22222222", "22222222", "22222222", "22222222"});
                     f.oam(0, 0, 252, 50, 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 50, 0, kPxGreen);    // line 0 is the sprite's row 4 (252 + 4 = 256)
                     EXPECT_PX(o, 0, 50, 3, kPxGreen);
                     EXPECT_PX(o, 0, 50, 4, kPxYellow);
                 }});
    // Priorities: lower BGxCNT priority number is in front; at equal priority the OBJ is in front of the BG; among OBJs the lower priority number wins, then the lower OAM index.
    auto layers = [](Fixture& f, u32 bg_priority, u32 obj_priority) {
        f.dispcnt(0, kGraphics | kBg0 | kObjOn | kObj1d);
        f.all(0, kLwBgcnt, bg_priority | (1 << 8));
        f.bgpal(0, 0, kYellow);
        f.bgpal(0, 1, kRed);
        f.objpal(0, 2, kGreen);
        f.solid4(kBgA, 0, 0, 1);   // BG0: every map entry is tile 0: a red screen
        f.solid4(kObjA, 0, 1, 2);
        f.oam(0, 0, 10, 20, 1 | (obj_priority << 10));
    };
    v.push_back({"priority: BG0 priority 0 hides an OBJ of priority 1",
                 [=](Fixture& f) { layers(f, 0, 1); },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 22, 12, kPxRed); }});
    v.push_back({"priority: an OBJ of priority 0 is in front of BG0 of priority 1",
                 [=](Fixture& f) { layers(f, 1, 0); },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 22, 12, kPxGreen);
                     EXPECT_PX(o, 0, 30, 12, kPxRed);
                 }});
    v.push_back({"priority: at equal priority the OBJ is in front of the BG",
                 [=](Fixture& f) { layers(f, 2, 2); },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 22, 12, kPxGreen); }});
    for (u32 swapped = 0; swapped < 2; ++swapped) {
        v.push_back({swapped ? "OBJ order: a lower priority number beats a lower OAM index" : "OBJ order: at equal priority the lower OAM index is in front",
                     [=](Fixture& f) {
                         f.dispcnt(0, kGraphics | kObjOn | kObj1d);
                         f.bgpal(0, 0, kYellow);
                         f.objpal(0, 1, kRed);
                         f.objpal(0, 2, kGreen);
                         f.solid4(kObjA, 0, 2, 1);
                         f.solid4(kObjA, 0, 3, 2);
                         f.oam(0, 0, 10, 20, 2 | ((swapped ? 1u : 0u) << 10));
                         f.oam(0, 1, 10, 20, 3);
                     },
                     [=](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 22, 12, swapped ? kPxGreen : kPxRed); }});
    }
    // Rotation/scaling OBJs: the matrix is stored in attribute 3 of OAM entries 4g .. 4g+3 (PA, PB, PC, PD) for rotation group g.
    auto matrix = [](Fixture& f, int g, s32 pa, s32 pb, s32 pc, s32 pd) {
        const s32 m[4] = {pa, pb, pc, pd};
        for (int k = 0; k < 4; ++k) f.oam(0, g * 4 + k, 0x200, 0, 0, static_cast<u16>(m[k]));
    };
    v.push_back({"affine sprite: identity matrix draws the sprite as it is",
                 [=](Fixture& f) {
                     base(f, kObj1d);
                     matrix(f, 0, 0x100, 0, 0, 0x100);
                     f.tile4(kObjA, 0, 8, {"12000000", "30000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.oam(0, 4, 30 | 0x100, 40, 8);   // rotation/scaling, group 0
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 40, 30, kPxRed);
                     EXPECT_PX(o, 0, 41, 30, kPxGreen);
                     EXPECT_PX(o, 0, 40, 31, kPxBlue);
                     EXPECT_PX(o, 0, 42, 30, kPxYellow);
                 }});
    v.push_back({"affine sprite with double size: the box is twice as large and the image sits in its middle",
                 [=](Fixture& f) {
                     base(f, kObj1d);
                     matrix(f, 0, 0x100, 0, 0, 0x100);
                     f.tile4(kObjA, 0, 8, {"12000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.oam(0, 4, 30 | 0x300, 40, 8);   // rotation/scaling and double size
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 44, 34, kPxRed);      // image pixel (0,0) at box (4,4)
                     EXPECT_PX(o, 0, 45, 34, kPxGreen);
                     EXPECT_PX(o, 0, 40, 30, kPxYellow);   // the corner of the box is empty
                 }});
    v.push_back({"affine sprite magnified two times (PA = PD = 0x80) in a double-size box",
                 [=](Fixture& f) {
                     base(f, kObj1d);
                     matrix(f, 0, 0x80, 0, 0, 0x80);
                     f.tile4(kObjA, 0, 8, {"12000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.oam(0, 4, 30 | 0x300, 40, 8);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     // Box column k shows texel ((0x80 * (k - 8)) >> 8) + 4: columns 0 and 1 are texel 0, columns 2 and 3 texel 1.
                     EXPECT_PX(o, 0, 40, 30, kPxRed);
                     EXPECT_PX(o, 0, 41, 30, kPxRed);
                     EXPECT_PX(o, 0, 42, 30, kPxGreen);
                     EXPECT_PX(o, 0, 43, 30, kPxGreen);
                     EXPECT_PX(o, 0, 44, 30, kPxYellow);
                 }});
    v.push_back({"affine sprite rotated a quarter turn (PA = PD = 0, PB = 0x100, PC = -0x100)",
                 [=](Fixture& f) {
                     base(f, kObj1d);
                     matrix(f, 0, 0, 0x100, -0x100, 0);
                     f.tile4(kObjA, 0, 8, {"00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "10000000"});   // texel (0,7)
                     f.oam(0, 4, 30 | 0x100, 40, 8);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     // Box (col, row) shows texel (u, v) = (row, 8 - col): texel (0,7) is at row 0, column 1.
                     EXPECT_PX(o, 0, 41, 30, kPxRed);
                     EXPECT_PX(o, 0, 40, 30, kPxYellow);
                 }});
    // Bitmap OBJs: 15-bit colour, bit 15 set to be visible; 1D mapping address = tile * 128 (or 256) + pixel * 2; 2D mapping from a 128 (or 256) pixel wide bitmap.
    v.push_back({"bitmap sprite, 1D mapping",
                 [=](Fixture& f) {
                     base(f, 0x40);
                     f.put16(kObjA, 128 + (1 * 8 + 2) * 2, 0x8000 | kRed);
                     f.put16(kObjA, 128 + (1 * 8 + 3) * 2, kGreen);   // alpha bit clear: transparent
                     f.oam(0, 0, 30 | (3 << 10), 40, 1 | (15 << 12));
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 42, 31, kPxRed);
                     EXPECT_PX(o, 0, 43, 31, kPxYellow);
                 }});
    v.push_back({"bitmap sprite, 1D mapping with the 256-pixel boundary (DISPCNT bit 22)",
                 [=](Fixture& f) {
                     base(f, 0x40 | 0x400000);
                     f.put16(kObjA, 256 + 2 * 2, 0x8000 | kBlue);
                     f.oam(0, 0, 30 | (3 << 10), 40, 1 | (15 << 12));
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 42, 30, kPxBlue); }});
    v.push_back({"bitmap sprite, 2D mapping from a 128 pixel wide bitmap",
                 [=](Fixture& f) {
                     base(f, 0);
                     // Tile 17: x part 17 & 15 = 1, y part 17 & ~15 = 16: 1 * 0x10 + 16 * 0x80; pixel (1,2) of an 8x8 sprite: (2 * 128 + 1) * 2.
                     f.put16(kObjA, 0x10 + 0x800 + (2 * 128 + 1) * 2, 0x8000 | kRed);
                     f.oam(0, 0, 30 | (3 << 10), 40, 17 | (15 << 12));
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 41, 32, kPxRed); }});
    // Bitmap sprite alpha (melonDS's rule, open until hardware): alpha 0 hides the sprite; otherwise it blends with a second-target layer below with EVA = alpha + 1, EVB = 16 - EVA,
    // whatever BLDALPHA says; with no second target below it is drawn as it is.
    v.push_back({"bitmap sprite with alpha 0 is not drawn",
                 [=](Fixture& f) {
                     base(f, 0x40);
                     f.put16(kObjA, 128 + (1 * 8 + 2) * 2, 0x8000 | kRed);
                     f.oam(0, 0, 30 | (3 << 10), 40, 1 | (0 << 12));
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 42, 31, kPxYellow); }});
    v.push_back({"bitmap sprite with alpha 7 over a second-target backdrop blends 8/16 whatever BLDALPHA says",
                 [=](Fixture& f) {
                     base(f, 0x40);
                     f.put16(kObjA, 128 + (1 * 8 + 2) * 2, 0x8000 | kRed);
                     f.oam(0, 0, 30 | (3 << 10), 40, 1 | (7 << 12));
                     f.all(0, kLwBld, 0x2000u | (3u << 16) | (13u << 24));   // BLDCNT: the backdrop is a second target; BLDALPHA 3/13 is not used
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 42, 31, px6(62, 31, 0)); }});   // red (62,0,0) and yellow (62,62,0), half each
    v.push_back({"bitmap sprite with alpha 15 over a second-target backdrop is opaque (EVA 16, EVB 0)",
                 [=](Fixture& f) {
                     base(f, 0x40);
                     f.put16(kObjA, 128 + (1 * 8 + 2) * 2, 0x8000 | kRed);
                     f.oam(0, 0, 30 | (3 << 10), 40, 1 | (15 << 12));
                     f.all(0, kLwBld, 0x2000u | (4u << 16) | (12u << 24));
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 42, 31, kPxRed); }});
    v.push_back({"sprite with extended palettes: 8bpp, palette number 2 from attribute 2",
                 [=](Fixture& f) {
                     f.vramcnt[5] = 0x85;   // bank F: extended OBJ palette of engine A
                     f.remap();
                     base(f, kObj1d | 0x80000000u);
                     f.tile8(kObjA, 0, 1, {"50000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.put16(kExtObjA, (2 * 256 + 5) * 2, kBlue);
                     f.oam(0, 0, 10 | 0x2000, 20, 2 | (2 << 12));   // 8bpp, tile number 2 * 32 = 64 = 8bpp tile 1
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 20, 10, kPxBlue); }});
    v.push_back({"sprites of engine B come from bank D",
                 [=](Fixture& f) {
                     f.dispcnt(1, kGraphics | kObjOn | kObj1d);
                     f.bgpal(1, 0, kYellow);
                     f.objpal(1, 1, kRed);
                     f.solid4(kObjB, 0, 1, 1);
                     f.oam(1, 0, 10, 20, 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 1, 22, 12, kPxRed);
                     EXPECT_PX(o, 0, 22, 12, kPxBlack);   // engine A shows its own (black) backdrop
                 }});
    v.push_back({"sprite mosaic: screen-aligned 2x2 blocks take their upper-left pixel",
                 [=](Fixture& f) {
                     base(f, kObj1d);
                     f.all(0, kLwMosaic, (1u << 8) | (1u << 12));   // OBJ mosaic 2x2
                     f.tile4(kObjA, 0, 1, {"12121212", "33333333", "00000000", "00000000", "00000000", "00000000", "00000000", "00000000"});
                     f.oam(0, 0, 10 | 0x1000, 20, 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 21, 10, kPxRed);   // pixel 1 (index 2) takes pixel 0 (index 1)
                     EXPECT_PX(o, 0, 21, 11, kPxRed);   // line 11 repeats line 10
                 }});
    // NITRO Programming Manual, table 5-8. The final visible sprite is cut when the line runs out of cycles.
    for (u32 free_bit = 0; free_bit < 2; ++free_bit) {
        v.push_back({free_bit ? "sprite time limit: 1530 cycles a line with DISPCNT bit 23" : "sprite time limit: 2124 cycles a line",
                     [=](Fixture& f) {
                         base(f, kObj1d | (free_bit ? 0x800000u : 0u));
                         for (u32 t = 16; t < 32; ++t) f.solid4(kObjA, 0, t, 1);   // the 32x32 sprite's 16 tiles
                         const u32 budget = free_bit ? 1530 : 2124, full = budget / 32;
                         // Sprites 0 .. full-1 are 32x32 and empty (tile 0: nothing drawn but every pixel costs a cycle); the next draws, cut after `partial` pixels; the one after is not drawn.
                         for (u32 i = 0; i < full; ++i) f.oam(0, i, 0 | (0 << 14), 0 | (2 << 14), 0);   // square, size 2: 32x32 at (0,0), tile 0 (empty)
                         f.oam(0, full, 0, 100 | (2 << 14), 16);   // solid, at x = 100 (size 2 = 32 wide, shape 0 = square)
                         f.oam(0, full + 1, 0, 150 | (2 << 14), 16);
                     },
                     [=](const Fixture&, const FrameOutput& o, Checks& c) {
                         const u32 budget = free_bit ? 1530 : 2124, partial = budget % 32;
                         EXPECT_PX(o, 0, 100, 5, kPxRed);
                         EXPECT_PX(o, 0, 100 + partial - 1, 5, kPxRed);
                         EXPECT_PX(o, 0, 100 + partial, 5, kPxYellow);   // cut: the backdrop shows
                         EXPECT_PX(o, 0, 150, 5, kPxYellow);             // the next sprite is not drawn at all
                         EXPECT_PX(o, 0, 100, 40, kPxYellow);            // below the sprites (lines 32 on): outside every sprite
                         c.eq("lines cut by the limit", o.sprite_limit_lines[0], 32);
                     }});
    }
    return v;
}

// ---- windows, effects, display modes (GBATEK, GBA LCD I/O Window Feature, Color Special Effects; DS Video Stuff, Master Brightness)

// BG0 a red screen (priority 0), BG1 a green screen (priority 1), backdrop yellow: the pixel on screen tells which layers the window left on.
void layers_rg(Fixture& f, u32 extra_dispcnt) {
    f.dispcnt(0, kGraphics | kBg0 | kBg1 | extra_dispcnt);
    f.all(0, kLwBgcnt + 0, 0 | (1 << 8));
    f.all(0, kLwBgcnt + 1, 1 | (1 << 2) | (2 << 8));   // priority 1, char base 1 (0x4000), screen base 2
    f.bgpal(0, 0, kYellow);
    f.bgpal(0, 1, kRed);
    f.bgpal(0, 2, kGreen);
    f.solid4(kBgA, 0, 0, 1);
    f.solid4(kBgA, 0x4000, 0, 2);
}

std::vector<Case> window_cases() {
    std::vector<Case> v;
    // WINxH: X1 in bits 8-15, X2 in bits 0-7; WININ: window 0 bits 0-5, window 1 bits 8-13 (BG0-3, OBJ, effects); WINOUT: outside 0-5, the OBJ window 8-13.
    auto win0 = [](Fixture& f, u32 x1, u32 x2) {
        layers_rg(f, 0x2000);
        f.all(0, kLwWin01H, (x1 << 8) | x2);
        f.all(0, kLwWinLatch, 1);
        f.all(0, kLwWinInOut, 0x01u | (0x02u << 16));   // inside window 0: BG0; outside: BG1
    };
    v.push_back({"window 0: inside shows what WININ enables, outside what WINOUT enables, X2 excluded",
                 [=](Fixture& f) { win0(f, 10, 20); },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 9, 50, kPxGreen);
                     EXPECT_PX(o, 0, 10, 50, kPxRed);
                     EXPECT_PX(o, 0, 19, 50, kPxRed);
                     EXPECT_PX(o, 0, 20, 50, kPxGreen);
                 }});
    v.push_back({"window 0 with X1 > X2 wraps around the edge of the screen",
                 [=](Fixture& f) { win0(f, 200, 50); },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 210, 50, kPxRed);
                     EXPECT_PX(o, 0, 30, 50, kPxRed);
                     EXPECT_PX(o, 0, 100, 50, kPxGreen);
                 }});
    v.push_back({"window 0 with X2 = 0 reaches the right edge",
                 [=](Fixture& f) { win0(f, 240, 0); },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 255, 50, kPxRed);
                     EXPECT_PX(o, 0, 240, 50, kPxRed);
                     EXPECT_PX(o, 0, 239, 50, kPxGreen);
                 }});
    v.push_back({"window 0 with X1 = X2 = 0 is not displayed",
                 [=](Fixture& f) { win0(f, 0, 0); },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 0, 50, kPxGreen);
                     EXPECT_PX(o, 0, 100, 50, kPxGreen);
                 }});
    v.push_back({"window 0 is on only the scanlines its vertical range covers",
                 [=](Fixture& f) {
                     win0(f, 10, 20);
                     f.all(0, kLwWinLatch, 0);
                     f.lines(0, kLwWinLatch, 20, 40, 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 15, 10, kPxGreen);
                     EXPECT_PX(o, 0, 15, 20, kPxRed);
                     EXPECT_PX(o, 0, 15, 39, kPxRed);
                     EXPECT_PX(o, 0, 15, 40, kPxGreen);
                 }});
    v.push_back({"window 0 is in front of window 1; outside both, WINOUT decides",
                 [=](Fixture& f) {
                     layers_rg(f, 0x6000);
                     f.all(0, kLwWin01H, (10u << 8) | 20u | ((15u << 8 | 30u) << 16));
                     f.all(0, kLwWinLatch, 3);
                     f.all(0, kLwWinInOut, 0x01u | (0x02u << 8) | (0x00u << 16));   // window 0: BG0, window 1: BG1, outside: nothing
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 5, 50, kPxYellow);    // outside both: no layer, the backdrop
                     EXPECT_PX(o, 0, 12, 50, kPxRed);      // window 0 only
                     EXPECT_PX(o, 0, 17, 50, kPxRed);      // both: window 0 wins
                     EXPECT_PX(o, 0, 25, 50, kPxGreen);    // window 1 only
                 }});
    v.push_back({"OBJ window: the opaque pixels of a mode 2 sprite are the window and are not drawn",
                 [=](Fixture& f) {
                     layers_rg(f, 0x8000 | kObjOn | kObj1d);
                     f.all(0, kLwWinInOut, (0x02u << 16) | (0x01u << 24));   // outside: BG1; the OBJ window (WINOUT bits 8-15): BG0
                     f.objpal(0, 3, kBlue);
                     f.solid4(kObjA, 0, 1, 3);
                     f.oam(0, 0, 10 | (2 << 10), 20, 1);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 22, 12, kPxRed);    // inside the OBJ window: BG0, and not the blue sprite
                     EXPECT_PX(o, 0, 28, 12, kPxGreen);  // just outside it
                     EXPECT_PX(o, 0, 19, 12, kPxGreen);
                 }});
    v.push_back({"windows can switch the colour effects off (WININ bit 5)",
                 [=](Fixture& f) {
                     layers_rg(f, 0x2000);
                     f.all(0, kLwBld, (1u << 6) | 1u | (2u << 8) | ((8u | (8u << 8)) << 16));   // alpha blending, first target BG0, second target BG1, 8/16 and 8/16
                     f.all(0, kLwWin01H, (10u << 8) | 20u);
                     f.all(0, kLwWinLatch, 1);
                     f.all(0, kLwWinInOut, 0x03u | (0x3Fu << 16));   // inside: BG0 and BG1 without effects; outside everything with them
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 15, 50, kPxRed);                      // no blend inside
                     EXPECT_PX(o, 0, 5, 50, px6(31, 31, 0));               // blended outside: red (62,0,0) and green (0,62,0), half each
                 }});
    return v;
}

// A red bar over the columns [x0, x1) of every line of the 3D image, on a blue clear plane of the given alpha: the polygon as the geometry engine hands it over.
void bar3d(Fixture& f, s32 x0, s32 x1, u32 clear_alpha) {
    gx::Polygon p;
    p.attr = 31u << 16, p.nverts = 4, p.vtop = 0, p.vbot = 2, p.ybot = 192, p.xtop = x0, p.xbot = x1, p.facing_view = true;
    const s32 corner[4][2] = {{x0, 0}, {x0, 192}, {x1, 192}, {x1, 0}};
    for (int i = 0; i < 4; ++i) p.v[i].x = corner[i][0], p.v[i].y = corner[i][1], p.v[i].hx = corner[i][0] * 16, p.v[i].hy = corner[i][1] * 16, p.v[i].r = 511, p.v[i].w = 0x1000;
    f.in.polygons3d = std::make_shared<const std::vector<gx::Polygon>>(1, p);
    f.in.regs3d.clear1 = kBlue | (clear_alpha << 16);
}
// BG0HOFS, the bar's first column in the 3D image and on the screen, and the screen's columns [first, last] that show the image.
struct Scroll3D {
    u32 hofs, bar, bar_at, first, last;
};
constexpr Scroll3D kScroll3D[] = {{64, 100, 36, 0, 191}, {320, 10, 202, 192, 255}, {511, 100, 101, 1, 255}};

std::vector<Case> effect_cases() {
    std::vector<Case> v;
    // BLDCNT: bits 0-5 first targets (BG0-3, OBJ, backdrop), 6-7 effect (1 alpha, 2 brighter, 3 darker), 8-13 second targets; BLDALPHA: EVA 0-4, EVB 8-12; BLDY: EVY.
    auto setup = [](Fixture& f, u32 bldcnt, u32 eva, u32 evb, u32 evy) {
        f.dispcnt(0, kGraphics | kBg0 | kBg1);
        f.all(0, kLwBgcnt + 0, 0 | (1 << 8));
        f.all(0, kLwBgcnt + 1, 1 | (1 << 2) | (2 << 8));
        f.bgpal(0, 0, kYellow);
        f.bgpal(0, 1, kRed);
        f.bgpal(0, 2, kBlue);
        f.solid4(kBgA, 0, 0, 1);
        f.solid4(kBgA, 0x4000, 0, 2);
        f.all(0, kLwBld, bldcnt | ((eva | (evb << 8)) << 16));
        f.all(0, kLwBldy, evy);
    };
    struct Alpha {
        const char* name;
        u32 bldcnt, eva, evb;
        u32 want;
    };
    const Alpha alphas[] = {
        {"alpha blending 8/16 + 8/16 of red over blue", (1 << 6) | 1 | (2 << 8), 8, 8, px6(31, 0, 31)},                  // (62 * 8 + 0) >> 4 = 31 for red; blue likewise
        {"alpha blending clamps the sum at the maximum", (1 << 6) | 1 | (2 << 8), 16, 16, px6(62, 0, 62)},               // (62 * 16) >> 4 = 62
        {"alpha blending: a factor above 16 counts as 16", (1 << 6) | 1 | (2 << 8), 31, 0, px6(62, 0, 0)},
        {"alpha blending needs the top pixel to be a first target", (1 << 6) | 2 | (2 << 8), 8, 8, kPxRed},
        {"alpha blending needs the pixel below to be a second target", (1 << 6) | 1 | (4 << 8), 8, 8, kPxRed},
        {"no effect when BLDCNT selects none", 1 | (2 << 8), 8, 8, kPxRed},
    };
    for (const Alpha& a : alphas) {
        v.push_back({a.name, [=](Fixture& f) { setup(f, a.bldcnt, a.eva, a.evb, 0); }, [=](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 100, 100, a.want); }});
    }
    v.push_back({"alpha blending with the backdrop as the second target",
                 [=](Fixture& f) {
                     setup(f, (1 << 6) | 1 | (0x20 << 8), 8, 8, 0);
                     f.dispcnt(0, kGraphics | kBg0);   // BG1 off: below BG0 is the backdrop (yellow = 62,62,0)
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 100, 100, px6(62, 31, 0)); }});   // red (62,0,0) and yellow (62,62,0), half each
    struct Bright {
        const char* name;
        u32 effect, evy, want;
    };
    const Bright brights[] = {
        {"brightness increase by 8/16: I + ((63 - I) * 8 + 8) / 16 on 6-bit intensities (melonDS bias 8)", 2, 8, px6(63, 32, 32)},   // 62 + ((1 * 8 + 8) >> 4) = 63; 0 + ((63 * 8 + 8) >> 4) = 32
        {"brightness increase by 16/16 reaches white", 2, 16, px6(63, 63, 63)},
        {"brightness decrease by 8/16: I - I * 8 / 16", 3, 8, px6(31, 0, 0)},
        {"brightness decrease by 16/16 reaches black", 3, 16, px6(0, 0, 0)},
        {"brightness factors above 16 count as 16", 3, 31, px6(0, 0, 0)},
    };
    for (const Bright& b : brights)
        v.push_back({b.name, [=](Fixture& f) { setup(f, (b.effect << 6) | 1, 0, 0, b.evy); }, [=](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 100, 100, b.want); }});
    v.push_back({"brightness effect on the backdrop as the first target",
                 [=](Fixture& f) {
                     setup(f, (3 << 6) | 0x20, 0, 0, 8);
                     f.dispcnt(0, kGraphics);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 100, 100, px6(31, 31, 0)); }});
    // Semi-transparent OBJs (mode 1): always the first target and always alpha blending, with BLDALPHA's factors, when the pixel below is a second target.
    for (u32 second = 0; second < 2; ++second) {
        v.push_back({second ? "semi-transparent sprite blends over a second target even with window effects disabled" : "semi-transparent sprite can be darkened when the layer behind it is not a second target",
                     [=](Fixture& f) {
                         f.dispcnt(0, kGraphics | kBg0 | kObjOn | kObj1d);
                         f.all(0, kLwBgcnt, 1 << 8);
                         f.bgpal(0, 0, kYellow);
                         f.bgpal(0, 1, kRed);
                         f.objpal(0, 2, kGreen);
                         f.solid4(kBgA, 0, 0, 1);
                         f.solid4(kObjA, 0, 1, 2);
                         f.oam(0, 0, 10 | (1 << 10), 20, 1);
                         if (second) {
                             f.dispcnt(0, kGraphics | kBg0 | kObjOn | kObj1d | (1u << 13));
                             f.all(0, kLwWinInOut, 0x11u << 16);   // outside window 0: BG0 and OBJ, effects off
                         }
                         f.all(0, kLwBld, (second ? 1u << 8 : 0xD0u) | (8u | (8u << 8)) << 16);
                         f.all(0, kLwBldy, 8);
                     },
                     [=](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 22, 12, second ? px6(31, 31, 0) : px6(0, 31, 0)); }});   // green (0,62,0) and red (62,0,0), half each
    }
    // Master brightness (GBATEK, DS Video Stuff): bits 0-4 factor (above 16 counts as 16), bits 14-15 mode 1 brighter, 2 darker; applies to display modes 1-3.
    struct Master {
        const char* name;
        u32 value;
        u32 want;
        u16 backdrop;
    };
    const Master masters[] = {
        {"master brightness up by 16/16 turns black white", (1u << 14) | 16, 0xFFFFFFFFu, 0},
        {"master brightness down by 8/16 halves red: 62 - 62 * 8 / 16 = 31", (2u << 14) | 8, px6(31, 0, 0), kRed},
        {"master brightness up by 8/16 on yellow: blue 0 + 63 * 8 / 16 = 31, red stays at 62", (1u << 14) | 8, px6(62, 62, 31), kYellow},
        {"master brightness factor 17 counts as 16 (down: black)", (2u << 14) | 17, kPxBlack, kRed},
        {"master brightness mode 0 does nothing", 16, kPxRed, kRed},
        {"master brightness mode 3 does nothing", (3u << 14) | 16, kPxRed, kRed},
    };
    for (const Master& m : masters)
        v.push_back({m.name,
                     [=](Fixture& f) {
                         f.bgpal(0, 0, m.backdrop);
                         f.all(0, kLwMasterBright, m.value);
                     },
                     [=](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 5, 5, m.want); }});
    // Display modes (DISPCNT bits 16-17).
    v.push_back({"display mode 0 stays white with master brightness down",
                 [](Fixture& f) {
                     f.dispcnt(0, 0);
                     f.bgpal(0, 0, kRed);
                     f.all(0, kLwMasterBright, (2u << 14) | 8);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 5, 5, 0xFFFFFFFFu); }});
    v.push_back({"engine B powers up and the two LCDs swap by scanline",
                 [](Fixture& f) {
                     f.in.powcnt1.fill(0x800F);
                     f.in.powcnt1[6] = 0x020F;
                     f.in.powcnt1[7] = 0x820F;
                     f.bgpal(0, 0, kBlue);
                     f.bgpal(1, 0, kRed);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 1, 5, 5, 0xFFFFFFFFu);
                     EXPECT_PX(o, 0, 5, 6, kPxRed);
                     EXPECT_PX(o, 1, 5, 6, kPxBlue);
                     EXPECT_PX(o, 0, 5, 7, kPxBlue);
                     EXPECT_PX(o, 1, 5, 7, kPxRed);
                 }});
    v.push_back({"forced blank (DISPCNT bit 7) shows white",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | 0x80);
                     f.bgpal(0, 0, kRed);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 5, 5, 0xFFFFFFFFu); }});
    // Unlike display mode 0 the blanked screen is a graphics screen, white (63) instead of its layers: the master brightness applies to it.
    v.push_back({"forced blank hides every layer and is darkened by the master brightness",
                 [](Fixture& f) {
                     for (int e = 0; e < 2; ++e) {
                         f.dispcnt(e, kGraphics | 0x80 | kBg0 | kObjOn | kObj1d);
                         f.all(e, kLwBgcnt, 1 << 8);
                         f.bgpal(e, 1, kRed);
                         f.objpal(e, 2, kGreen);
                         f.solid4(e == 0 ? kBgA : kBgB, 0, 0, 1);
                         f.solid4(e == 0 ? kObjA : kObjB, 0, 1, 2);
                         f.oam(e, 0, 10, 20, 1);
                         f.lines(e, kLwMasterBright, 8, 16, (2u << 14) | 8);
                         f.lines(e, kLwMasterBright, 16, kHeight, (2u << 14) | 16);
                     }
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     for (int e = 0; e < 2; ++e) {
                         EXPECT_PX(o, e, 22, 5, 0xFFFFFFFFu);
                         EXPECT_PX(o, e, 22, 12, px6(31, 31, 31));   // 63 - (63 * 8 + 15 >> 4)
                         EXPECT_PX(o, e, 22, 17, kPxBlack);
                     }
                 }});
    v.push_back({"both LCDs are black on the lines where POWCNT1 bit 0 is clear",
                 [](Fixture& f) {
                     for (u32 y = 6; y < 9; ++y) f.in.powcnt1[y] = 0x820E;
                     f.in.powcnt1[8] = 0x000E;                                // engine B off too, and the screens the other way round
                     f.bgpal(0, 0, kBlue);
                     f.bgpal(1, 0, kRed);
                     f.lines(0, kLwDispcnt, 7, 8, 0);                         // display mode 0 is white, but not on a dark LCD
                     f.all(0, kLwMasterBright, (1u << 14) | 16);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 5, 5, 0xFFFFFFFFu);
                     EXPECT_PX(o, 1, 5, 5, kPxRed);
                     for (u32 y = 6; y < 9; ++y) {
                         EXPECT_PX(o, 0, 5, y, kPxBlack);
                         EXPECT_PX(o, 1, 5, y, kPxBlack);
                     }
                     EXPECT_PX(o, 0, 5, 9, 0xFFFFFFFFu);
                     EXPECT_PX(o, 1, 5, 9, kPxRed);
                 }});
    for (u32 bank = 0; bank < 4; ++bank) {
        v.push_back({std::format("display mode 2 shows bank {} as a 256x192 direct-colour bitmap", "ABCD"[bank]),
                     [=](Fixture& f) {
                         for (u32 b = 0; b < 4; ++b) f.vramcnt[b] = 0x80;   // every bank A-D allocated to the LCDC
                         f.remap();
                         f.dispcnt(0, (2u << 16) | (bank << 18));
                         u8* p = f.vram() + kBankOffset[bank];
                         p[0] = kRed & 0xFF, p[1] = kRed >> 8;
                         const u32 at = (2 * 256 + 5) * 2;
                         p[at] = kBlue & 0xFF, p[at + 1] = kBlue >> 8;
                     },
                     [](const Fixture&, const FrameOutput& o, Checks& c) {
                         EXPECT_PX(o, 0, 0, 0, kPxRed);
                         EXPECT_PX(o, 0, 5, 2, kPxBlue);
                         EXPECT_PX(o, 0, 1, 0, kPxBlack);
                     }});
    }
    v.push_back({"display mode 2 on a bank that is not allocated to the LCDC is refused",
                 [](Fixture& f) { f.dispcnt(0, 2u << 16); },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { c.yes("a problem is reported", !o.problems.empty()); }});
    v.push_back({"display mode 3 shows the main memory FIFO's 256x192 words",
                 [](Fixture& f) {
                     f.dispcnt(0, 3u << 16);
                     f.in.mmem.assign(256 * 192, 0);
                     f.in.mmem[0] = kRed;
                     f.in.mmem[2 * 256 + 5] = kGreen;
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 0, 0, kPxRed);
                     EXPECT_PX(o, 0, 5, 2, kPxGreen);
                 }});
    v.push_back({"display mode 3 with no FIFO data is refused",
                 [](Fixture& f) { f.dispcnt(0, 3u << 16); },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { c.yes("a problem is reported", !o.problems.empty()); }});
    // The 3D layer (GBATEK, DS 3D Final Output): BG0 of engine A with DISPCNT bit 3. With no polygons the 3D image is the clear plane: the clear colour (CLEAR_COLOR bits 0-14, alpha 16-20).
    v.push_back({"the 3D layer with no polygons shows the clear colour where its alpha is not 0",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0 | 8);
                     f.all(0, kLwBgcnt, 0);
                     f.bgpal(0, 0, kYellow);
                     f.in.regs3d.clear1 = kRed | (31u << 16);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 100, 100, px6(63, 0, 0)); }});   // the 3D engine widens 5 bits to 6 as (c << 1) + 1 for c > 0: 31 -> 63
    v.push_back({"the 3D layer with clear alpha 0 is transparent: the backdrop shows",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0 | 8);
                     f.bgpal(0, 0, kYellow);
                     f.in.regs3d.clear1 = kRed;
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 0, 100, 100, kPxYellow); }});
    v.push_back({"a 3D pixel over a second-target layer blends with its own alpha (alpha 15: 16/32 each, +0x10 rounding)",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0 | kBg1 | 8);
                     f.all(0, kLwBgcnt, 0);
                     f.all(0, kLwBgcnt + 1, 1 | (1 << 2) | (2 << 8));
                     f.bgpal(0, 0, kYellow);
                     f.bgpal(0, 2, kBlue);
                     f.solid4(kBgA, 0x4000, 0, 2);
                     f.all(0, kLwBld, 2u << 8);   // BG1 is a second target, no effect selected
                     f.in.regs3d.clear1 = kRed | (15u << 16);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     // 3D red (63,0,0) over 2D blue (0,0,62): eva = 16, evb = 16: red (63 * 16 + 16) >> 5 = 32, blue (62 * 16 + 16) >> 5 = 31
                     EXPECT_PX(o, 0, 100, 100, px6(32, 0, 31));
                 }});
    // BG0HOFS moves the 3D layer left through 512 columns: the image, then 256 transparent ones (GBATEK, DS 3D Final 2D Output).
    for (const Scroll3D& s : kScroll3D)
        v.push_back({std::format("the 3D layer scrolled by BG0HOFS {}", s.hofs),
                     [=](Fixture& f) {
                         f.dispcnt(0, kGraphics | kBg0 | 8);
                         f.all(0, kLwBgOfs, s.hofs | (77u << 16));   // BG0VOFS does nothing to it
                         f.bgpal(0, 0, kYellow);
                         bar3d(f, static_cast<s32>(s.bar), static_cast<s32>(s.bar) + 10, 31);
                     },
                     [=](const Fixture&, const FrameOutput& o, Checks& c) {
                         for (u32 x = 0; x < kWidth; ++x) EXPECT_PX(o, 0, x, 50, x < s.first || x > s.last ? kPxYellow : x >= s.bar_at && x < s.bar_at + 10 ? px6(63, 0, 0) : px6(0, 0, 63));
                     }});
    v.push_back({"the scrolled 3D layer blends by its own alpha and the window cuts it by screen columns",
                 [](Fixture& f) {
                     f.dispcnt(0, kGraphics | kBg0 | kBg1 | 8 | 0x2000);
                     f.all(0, kLwBgcnt, 0);
                     f.all(0, kLwBgcnt + 1, 1 | (1 << 2) | (2 << 8));
                     f.all(0, kLwBgOfs, 64);
                     f.bgpal(0, 2, kGreen);
                     f.solid4(kBgA, 0x4000, 0, 2);
                     f.all(0, kLwBld, 2u << 8);
                     f.all(0, kLwWin01H, 100);                      // window 0: columns 0-99, on every line, without BG0
                     f.all(0, kLwWinInOut, 0x3Eu | (0x3Fu << 16));
                     f.all(0, kLwWinLatch, 1);
                     bar3d(f, 200, 210, 15);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 99, 50, kPxGreen);
                     EXPECT_PX(o, 0, 100, 50, px6(0, 31, 32));   // blue 63 and green 62 by 16/32 each, as in the case above
                     EXPECT_PX(o, 0, 136, 50, px6(63, 0, 0));    // the opaque bar, from column 200 of the image
                     EXPECT_PX(o, 0, 191, 50, px6(0, 31, 32));
                     EXPECT_PX(o, 0, 192, 50, kPxGreen);
                 }});
    v.push_back({"engine B has two display modes and no 3D layer",
                 [](Fixture& f) {
                     f.dispcnt(1, kGraphics);
                     f.bgpal(1, 0, kBlue);
                     f.all(1, kLwMasterBright, (1u << 14) | 8);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { EXPECT_PX(o, 1, 5, 5, px6(31, 31, 62)); }});   // 0 + (63 * 8 >> 4) = 31 for red and green; 62 + (1 * 8 >> 4) = 62
    return v;
}

// ---- display capture (GBATEK, DS Video Capture and Main Memory Display Mode)

// Bank D (and A) allocated to the LCDC; engine A shows a green backdrop (31,31 -> 6-bit 62: captured as 5-bit 31, the word 0x8000 | 31 << 5 = 0x83E0).
void capture_setup(Fixture& f, u32 dispcapcnt) {
    f.vramcnt[0] = 0x80;
    f.vramcnt[3] = 0x80;
    f.vramcnt[1] = f.vramcnt[2] = 0;
    f.remap();
    f.dispcnt(0, kGraphics);
    f.bgpal(0, 0, kGreen);
    f.in.capture = true;
    f.in.dispcapcnt = dispcapcnt | 0x80000000u;
}
u32 word(const FrameOutput& o, u32 bank, u32 offset) { return o.vram_after_capture[kBankOffset[bank] + offset] | (o.vram_after_capture[kBankOffset[bank] + offset + 1] << 8); }

std::vector<Case> capture_cases() {
    std::vector<Case> v;
    constexpr u32 kD = 3 << 16;   // write to bank D
    struct Size {
        u32 code, lines;
    };
    for (const Size s : {Size{1, 64}, Size{2, 128}, Size{3, 192}}) {
        v.push_back({std::format("capture of the graphics screen, 256x{}, into bank D at 0x8000", s.lines),
                     [=](Fixture& f) { capture_setup(f, 16 | kD | (1u << 18) | (s.code << 20)); },
                     [=](const Fixture&, const FrameOutput& o, Checks& c) {
                         c.yes("the result is returned", !o.vram_after_capture.empty());
                         if (o.vram_after_capture.empty()) return;
                         c.eq("first captured word", word(o, 3, 0x8000), 0x83E0);
                         c.eq("last captured word", word(o, 3, 0x8000 + s.lines * 512 - 2), 0x83E0);
                         c.eq("the word before the capture", word(o, 3, 0x7FFE), 0);
                         if (s.lines < 192) c.eq("the word after the capture", word(o, 3, 0x8000 + s.lines * 512), 0);
                     }});
    }
    v.push_back({"capture wraps within the 128 KiB of the bank",
                 [](Fixture& f) { capture_setup(f, 16 | kD | (3u << 18) | (3u << 20)); },   // write offset 0x18000, 98304 bytes: 0x8000 before the end, the rest from 0
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                     c.eq("word at the end of the bank", word(o, 3, 0x1FFFE), 0x83E0);
                     c.eq("word wrapped to the start", word(o, 3, 0), 0x83E0);
                     c.eq("last wrapped word", word(o, 3, 0xFFFE), 0x83E0);
                     c.eq("word after the wrapped data", word(o, 3, 0x10000), 0);
                 }});
    v.push_back({"capture mode 1 copies source B: the VRAM bank DISPCNT selects, from the read offset",
                 [](Fixture& f) {
                     capture_setup(f, kD | (1u << 29) | (1u << 24) | (1u << 26) | (3u << 20));   // mode 1 (B), read offset 0x8000
                     f.vram()[kBankOffset[0] + 0x8000] = 0x34;
                     f.vram()[kBankOffset[0] + 0x8001] = 0x12;
                     f.vram()[kBankOffset[0] + 0x8000 + 2 * 256 * 5 + 6] = 0x78;
                     f.vram()[kBankOffset[0] + 0x8000 + 2 * 256 * 5 + 7] = 0x56;
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                     c.eq("first word", word(o, 3, 0), 0x1234);
                     c.eq("a word on line 5", word(o, 3, 2 * 256 * 5 + 6), 0x5678);
                 }});
    struct Blend {
        const char* name;
        u32 mode, eva, evb, b_word, want;
    };
    const Blend blends[] = {
        {"capture mode 2 blends A and B: 8/16 each", 2, 8, 8, 0x8000 | kRed, 0x8210},           // A (0,31,0), B (31,0,0): 16, 16, 0 with alpha 1
        {"capture mode 3 blends exactly as mode 2", 3, 8, 8, 0x8000 | kRed, 0x8210},
        {"capture blend: a B pixel with alpha 0 contributes nothing", 2, 8, 8, kRed, 0x8200},   // red is dropped, green (31 * 8 + 8) >> 4 = 16, alpha from A
        {"capture blend: both factors zero or alpha clear gives alpha 0", 2, 0, 16, kRed, 0x0000},
        {"capture blend clamps at 31", 2, 16, 16, 0x8000 | kGreen, 0x83E0},
    };
    for (const Blend& b : blends)
        v.push_back({b.name,
                     [=](Fixture& f) {
                         capture_setup(f, b.eva | (b.evb << 8) | kD | (b.mode << 29) | (3u << 20));
                         for (u32 i = 0; i < 256 * 192; ++i) {
                             f.vram()[kBankOffset[0] + i * 2] = static_cast<u8>(b.b_word);
                             f.vram()[kBankOffset[0] + i * 2 + 1] = static_cast<u8>(b.b_word >> 8);
                         }
                     },
                     [=](const Fixture&, const FrameOutput& o, Checks& c) {
                         if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                         c.eq("first word", word(o, 3, 0), b.want);
                         c.eq("last word", word(o, 3, 256 * 192 * 2 - 2), b.want);
                     }});
    v.push_back({"capture reads each line of source B before writing it, and later lines see the earlier lines' result",
                 [](Fixture& f) {
                     // Read and write the same bank D: write offset 0x8000, read offset 0 (DISPCNT bits 18-19 = 3 for bank D). Lines 0-63 read the original data (blue), lines 64-127 read what
                     // lines 0-63 wrote, lines 128-191 what lines 64-127 wrote.
                     capture_setup(f, 8 | (16u << 8) | kD | (1u << 18) | (2u << 29) | (3u << 20));
                     f.dispcnt(0, kGraphics | (3u << 18));
                     for (u32 i = 0; i < 0x4000; ++i) {
                         f.vram()[kBankOffset[3] + i * 2] = static_cast<u8>(0x8000 | kBlue);
                         f.vram()[kBankOffset[3] + i * 2 + 1] = static_cast<u8>((0x8000 | kBlue) >> 8);
                     }
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                     // Half green rounds to 16. Adding it again saturates green on line 64.
                     c.eq("line 0", word(o, 3, 0x8000), 0x8000u | (16u << 5) | (31u << 10));
                     c.eq("line 64", word(o, 3, 0x8000 + 64 * 512), 0x8000u | (31u << 5) | (31u << 10));
                     c.eq("line 128", word(o, 3, 0x8000 + 128 * 512), 0x8000u | (31u << 5) | (31u << 10));
                 }});
    v.push_back({"capture takes the graphics screen whatever is displayed, before the master brightness",
                 [](Fixture& f) {
                     capture_setup(f, 16 | kD | (3u << 20));
                     f.dispcnt(0, 0);   // display mode 0: white
                     f.all(0, kLwMasterBright, (1u << 14) | 16);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     EXPECT_PX(o, 0, 5, 5, 0xFFFFFFFFu);
                     if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                     c.eq("captured word", word(o, 3, 0), 0x83E0);
                 }});
    v.push_back({"capture of a forced blank screen stores white, on dark LCDs too",
                 [](Fixture& f) {
                     capture_setup(f, 16 | kD | (3u << 20));
                     f.lines(0, kLwDispcnt, 10, 20, kGraphics | 0x80);
                     f.all(0, kLwMasterBright, (2u << 14) | 16);
                     for (u32 y = 15; y < 30; ++y) f.in.powcnt1[y] = 0x820E;
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                     c.eq("line 9", word(o, 3, 9 * 512), 0x83E0);
                     c.eq("line 10, blanked", word(o, 3, 10 * 512), 0xFFFF);
                     c.eq("line 19, blanked, the LCDs off", word(o, 3, 19 * 512), 0xFFFF);
                     c.eq("line 20, the LCDs off", word(o, 3, 20 * 512), 0x83E0);
                 }});
    v.push_back({"capture into a bank that is not allocated to the LCDC is refused",
                 [](Fixture& f) {
                     capture_setup(f, kD | (3u << 20));
                     f.vramcnt[3] = 0x84;
                     f.remap();
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) { c.yes("a problem is reported", !o.problems.empty()); }});
    v.push_back({"capture of the 3D screen (source A = 1): clear colour with alpha captured with alpha 1, alpha 0 captured with alpha 0",
                 [](Fixture& f) {
                     capture_setup(f, 16 | kD | (3u << 20) | (1u << 24));
                     f.in.regs3d.clear1 = kBlue | (20u << 16);
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                     c.eq("captured word", word(o, 3, 0), 0xFC00u);   // blue 5 bits 31 at bits 10-14, alpha 1
                 }});
    v.push_back({"capture of the 3D screen with alpha 0 pixels",
                 [](Fixture& f) {
                     capture_setup(f, 16 | kD | (3u << 20) | (1u << 24));
                     f.in.regs3d.clear1 = kBlue;
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                     c.eq("captured word", word(o, 3, 0), 0x7C00u);
                 }});
    for (const Scroll3D& s : kScroll3D)
        v.push_back({std::format("capture of the 3D screen scrolled by BG0HOFS {}", s.hofs),
                     [=](Fixture& f) {
                         capture_setup(f, 16 | kD | (3u << 20) | (1u << 24));
                         f.all(0, kLwBgOfs, s.hofs);
                         bar3d(f, static_cast<s32>(s.bar), static_cast<s32>(s.bar) + 10, 31);
                     },
                     [=](const Fixture&, const FrameOutput& o, Checks& c) {
                         if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                         for (u32 x = 0; x < kWidth; ++x)
                             c.eq(std::format("captured column {}", x), word(o, 3, (50 * 256 + x) * 2), x < s.first || x > s.last ? 0u : x >= s.bar_at && x < s.bar_at + 10 ? 0x801Fu : 0xFC00u);
                     }});
    v.push_back({"capture 128x128 packs lines and ignores the VRAM read offset in VRAM display mode",
                 [](Fixture& f) {
                     capture_setup(f, kD | (1u << 29) | (1u << 26));
                     f.dispcnt(0, 2u << 16);
                     f.vram()[kBankOffset[0] + 512] = 0x42;
                     f.vram()[kBankOffset[0] + 127 * 512 + 254] = 0x73;
                 },
                 [](const Fixture&, const FrameOutput& o, Checks& c) {
                     if (o.vram_after_capture.empty()) return c.yes("the result is returned", false);
                     c.eq("start of second line", word(o, 3, 256), 0x42);
                     c.eq("last pixel", word(o, 3, 32766), 0x73);
                     c.eq("next pixel", word(o, 3, 32768), 0);
                 }});
    return v;
}

const std::vector<Case>& all_cases() {
    static const std::vector<Case> cases = [] {
        std::vector<Case> all;
        for (auto make : {background_cases, sprite_cases, window_cases, effect_cases, capture_cases})
            for (Case& c : make()) all.push_back(std::move(c));
        return all;
    }();
    return cases;
}

}  // namespace

size_t video_known_answer_count() { return all_cases().size(); }

void video_known_answer_tests(const std::string& renderer, const VideoRenderer& render, const CheckFn& check) {
    for (const Case& c : all_cases()) {
        Fixture f;
        c.setup(f);
        FrameOutput out;
        render(f.in, out);
        Checks checks;
        if (out.screen[0].size() != kWidth * kHeight || out.screen[1].size() != kWidth * kHeight ||
            (!out.vram_after_capture.empty() && out.vram_after_capture.size() != kVramBytes)) checks.yes("invalid output size", false);
        else c.verify(f, out, checks);
        if (!checks.failures.empty() && renderer != "control") std::fprintf(stderr, "video case '%s' [%s]: %s\n", c.name.c_str(), renderer.c_str(), checks.failures.c_str());
        check(std::format("video {}: {}", renderer, c.name), checks.failures.empty());
    }
}

std::vector<std::string> video_renderer_agreement(const VideoRenderer& a, const VideoRenderer& b, u32& cases, bool& check_detects_differences) {
    std::vector<std::string> disagreeing;
    cases = 0;
    check_detects_differences = true;
    for (const Case& c : all_cases()) {
        Fixture f;
        c.setup(f);
        FrameOutput x, y;
        a(f.in, x);
        b(f.in, y);
        ++cases;
        const auto difference = compare_outputs(x, y);
        if (difference.any()) disagreeing.push_back(c.name);
        // The comparison must see a one-pixel difference in each output it compares (a check that cannot fail proves nothing).
        if (!difference.any() && x.problems.empty()) {
            FrameOutput z = y;
            z.screen[1][777] ^= 0x00010000;
            if (!compare_outputs(x, z).any()) check_detects_differences = false;
            z = y;
            z.pre_brightness[3] ^= 1;
            if (!compare_outputs(x, z).any()) check_detects_differences = false;
            if (!y.vram_after_capture.empty()) {
                z = y;
                z.vram_after_capture[12345] ^= 1;
                if (!compare_outputs(x, z).any()) check_detects_differences = false;
            }
        }
    }
    return disagreeing;
}


// ---- the shared front end (frontend.cpp): page maps, effective scanlines, affine reference points, window latches

namespace {

struct Built {
    std::vector<LineRegs> storage = std::vector<LineRegs>(2 * kHeight);
    WindowLatch latch;
    u32 dispcapcnt = 0;
    u16 powcnt1 = 0x820F;
    u8 vramcnt[9] = {};
    std::array<u16, kHeight> line_power{};
    std::vector<std::array<u8, 9>> versions;
    u8 version_of_line[kHeight] = {};
    u8 base[2][kRegBytes] = {};
    std::vector<RegWrite> log;
    LineRegs& line(int e, u32 y) { return storage[e * kHeight + y]; }
    void put(int e, u32 offset, u32 bytes, u32 value) {
        for (u32 i = 0; i < bytes; ++i) base[e][offset + i] = static_cast<u8>(value >> (8 * i));
    }
    void write(u32 line, u32 offset, u32 width, u32 value) { log.push_back({static_cast<u16>(line), static_cast<u16>(offset), static_cast<u8>(width), 0, 0, value}); }
    void run() {
        auto* out = reinterpret_cast<LineRegs(*)[kHeight]>(storage.data());
        build_line_regs(base, log, latch, out, dispcapcnt, powcnt1, vramcnt, line_power, versions, version_of_line);
    }
};

}  // namespace

void video_frontend_tests(const CheckFn& check) {
    auto name = [](const char* what) { return std::string("video front end: ") + what; };
    auto page = [](const VramMap& m, Region r, u32 p) { return m.page[r][p]; };
    // ---- the VRAM page map (GBATEK, DS Memory Control - VRAM)
    {
        u8 cnt[9] = {0x81, 0x89, 0x91, 0x99, 0, 0, 0, 0, 0};   // A-D as engine A's BG at OFS 0-3 (128K steps)
        VramMap m;
        const std::string e = build_vram_map(cnt, m);
        check(name("banks A-D as engine A's BG at 128K steps"), e.empty() && page(m, kBgA, 0) == kBankOffset[0] && page(m, kBgA, 7) == kBankOffset[0] + 7 * 0x4000 && page(m, kBgA, 8) == kBankOffset[1] &&
                                                                  page(m, kBgA, 16) == kBankOffset[2] && page(m, kBgA, 31) == kBankOffset[3] + 7 * 0x4000);
    }
    {
        u8 cnt[9] = {0, 0, 0x84, 0x84, 0x82, 0x89, 0, 0, 0};   // C: BG of B, D: OBJ of B, E: OBJ of A, F: BG of A at 0x4000 (OFS 1)
        VramMap m;
        const std::string e = build_vram_map(cnt, m);
        check(name("banks C, D, E, F map to the engines' BG and OBJ regions"), e.empty() && page(m, kBgB, 0) == kBankOffset[2] && page(m, kObjB, 0) == kBankOffset[3] && page(m, kObjA, 0) == kBankOffset[4] &&
                                                                                   page(m, kObjA, 3) == kBankOffset[4] + 3 * 0x4000 && page(m, kBgA, 1) == kBankOffset[5] && page(m, kBgA, 0) == kUnmapped);
    }
    {
        u8 cnt[9] = {0, 0, 0, 0, 0, 0x85, 0x8C, 0x82, 0x83};   // F: extended OBJ palette of A, G: extended BG palette slots 2-3 (MST 4, OFS 1), H: extended BG palette of B, I: extended OBJ palette of B
        VramMap m;
        const std::string e = build_vram_map(cnt, m);
        check(name("extended palette regions"), e.empty() && page(m, kExtBgA, 0) == kUnmapped && page(m, kExtBgA, 1) == kBankOffset[6] && page(m, kExtObjA, 0) == kBankOffset[5] &&
                                                    page(m, kExtBgB, 0) == kBankOffset[7] && page(m, kExtBgB, 1) == kBankOffset[7] + 0x4000 && page(m, kExtObjB, 0) == kBankOffset[8]);
    }
    {
        u8 cnt[9] = {0, 0, 0, 0, 0x84, 0, 0, 0, 0};
        VramMap m;
        const std::string e = build_vram_map(cnt, m);
        check(name("bank E as the extended BG palette of engine A: its first 32K"), e.empty() && page(m, kExtBgA, 0) == kBankOffset[4] && page(m, kExtBgA, 1) == kBankOffset[4] + 0x4000);
    }
    {
        u8 cnt[9] = {0x80, 0x80, 0x00, 0x81, 0, 0, 0, 0, 0};
        VramMap m;
        build_vram_map(cnt, m);
        check(name("banks allocated to the LCDC (MST 0) are recorded and map nowhere"), m.lcdc[0] && m.lcdc[1] && !m.lcdc[2] && !m.lcdc[3] && page(m, kBgA, 0) == kBankOffset[3]);
    }
    {
        u8 cnt[9] = {0x81, 0x81, 0, 0, 0, 0, 0, 0, 0};
        VramMap m;
        check(name("two banks mapped over the same addresses are reported"), !build_vram_map(cnt, m).empty());
    }
    // ---- effective scanlines (a write takes effect on the scanline after the one it happens on)
    {
        Built b;
        b.write(100, kDispcnt, 4, 0x10100);
        b.run();
        check(name("a DISPCNT write on scanline 100 applies from scanline 101"), b.line(0, 100).w[kLwDispcnt] == 0 && b.line(0, 101).w[kLwDispcnt] == 0x10100 && b.line(0, 191).w[kLwDispcnt] == 0x10100 &&
                                                                                  b.line(1, 150).w[kLwDispcnt] == 0);
    }
    {
        Built b;
        b.write(195, kDispcnt, 4, 0x10200);   // during the VBlank before the frame
        b.run();
        check(name("a write during VBlank applies from scanline 0"), b.line(0, 0).w[kLwDispcnt] == 0x10200);
    }
    {
        Built b;
        b.write(120, 0x1000 + kDispcnt, 4, 0x10400);
        b.run();
        check(name("engine B's registers are at 0x1000 + offset"), b.line(1, 121).w[kLwDispcnt] == 0x10400 && b.line(0, 121).w[kLwDispcnt] == 0);
    }
    {
        Built b;
        b.put(0, kBg0hofs, 4, 0xFFFFFFFF);
        b.put(0, kBldy, 1, 0xFF);
        b.put(0, kMasterBright, 2, 0x4010);
        b.run();
        check(name("scroll registers keep 9 bits, BLDY 5 bits"), b.line(0, 0).w[kLwBgOfs] == (0x1FFu | (0x1FFu << 16)) && b.line(0, 0).w[kLwBldy] == 0x1F && b.line(0, 0).w[kLwMasterBright] == 0x4010);
    }
    {
        const std::vector<RegWrite> log = {{192, kDispcnt, 4, 0, 0, 0}, {262, 0x1000 + kBldy, 1, 0, 0, 0}, {0, kWin0h, 2, 0, 0, 0}, {65, kLogPowcnt1, 2, 0, 0, 0x020F}, {191, 0x1000 + kWin0h, 2, 0, 0, 0}};
        check(name("only the 2D register writes on lines 0-191 count as visible"), visible_line_writes(log) == 2);
    }
    {
        FrameInput in;
        in.line[0][7].w[kLwBgOfs] = 511u | (3u << 16);
        in.line[0][8].w[kLwBgOfs] = 320;
        check(name("BG0HOFS gives the column of the 3D image under a screen column, line by line"), column_3d(in, 200, 6) == 200 && column_3d(in, 0, 7) == 511 && column_3d(in, 1, 7) == 0 &&
                                                                                                        column_3d(in, 191, 8) == 511 && column_3d(in, 192, 8) == 0);
    }
    // ---- the affine reference points (GBATEK, DS 2D Engine: internal registers reloaded at VBlank and by writes, advanced by PB and PD each visible line)
    {
        Built b;
        b.put(0, kBg2x, 4, 0x1000);
        b.put(0, kBg2y, 4, 0x2000);
        b.put(0, kBg2pa + 2, 2, 0x10);     // PB
        b.put(0, kBg2pa + 6, 2, 0xFFE0);   // PD = -0x20
        b.run();
        check(name("BG2's reference point advances by PB and PD every line"), static_cast<s32>(b.line(0, 0).w[kLwBg2X]) == 0x1000 && static_cast<s32>(b.line(0, 10).w[kLwBg2X]) == 0x1000 + 10 * 0x10 &&
                                                                              static_cast<s32>(b.line(0, 10).w[kLwBg2Y]) == 0x2000 - 10 * 0x20 && static_cast<s32>(b.line(0, 191).w[kLwBg2Y]) == 0x2000 - 191 * 0x20);
    }
    {
        Built b;
        b.put(0, kBg2x, 4, 0x1000);
        b.put(0, kBg2y, 4, 0x2000);
        b.put(0, kBg2pa + 2, 2, 0x10);
        b.put(0, kBg2pa + 6, 2, 0x20);
        b.write(50, kBg2x, 4, 0x5000);
        b.run();
        check(name("a write to BG2X reloads that reference point on the next line; BG2Y goes on"), static_cast<s32>(b.line(0, 50).w[kLwBg2X]) == 0x1000 + 50 * 0x10 && static_cast<s32>(b.line(0, 51).w[kLwBg2X]) == 0x5000 &&
                                                                                                   static_cast<s32>(b.line(0, 52).w[kLwBg2X]) == 0x5010 && static_cast<s32>(b.line(0, 51).w[kLwBg2Y]) == 0x2000 + 51 * 0x20);
    }
    {
        Built b;
        b.put(0, kBg3x, 4, 0x0FFFFF00);   // 28-bit signed: -256
        b.run();
        check(name("reference points are 28-bit signed numbers"), static_cast<s32>(b.line(0, 0).w[kLwBg3X]) == -256);
    }
    // ---- the window Y latch (GBATEK, DS Video Stuff: the glitch: only the lower 8 bits of a counter running 0..262 are compared)
    {
        Built b;
        b.put(0, kWin0v, 2, (10u << 8) | 20u);
        b.run();
        check(name("window 0 is on from scanline Y1 to Y2 - 1"), !(b.line(0, 9).w[kLwWinLatch] & 1) && (b.line(0, 10).w[kLwWinLatch] & 1) && (b.line(0, 19).w[kLwWinLatch] & 1) && !(b.line(0, 20).w[kLwWinLatch] & 1) &&
                                                                  b.line(1, 15).w[kLwWinLatch] == 0);
    }
    {
        Built b;
        b.put(0, kWin1v, 2, (30u << 8) | 40u);
        b.run();
        check(name("window 1 has its own latch (bit 1)"), (b.line(0, 35).w[kLwWinLatch] & 3) == 2);
    }
    {
        Built b;
        b.put(0, kWin0v, 2, (200u << 8) | 50u);
        b.run();
        // Y1 > Y2: the latch turns on at scanline 200 (in VBlank, before this frame) and off at scanline 50: on for lines 0-49, off for 50-191.
        check(name("window 0 with Y1 > Y2 stays on from the previous VBlank until Y2"), (b.line(0, 0).w[kLwWinLatch] & 1) && (b.line(0, 49).w[kLwWinLatch] & 1) && !(b.line(0, 50).w[kLwWinLatch] & 1) &&
                                                                                         !(b.line(0, 191).w[kLwWinLatch] & 1));
    }
    {
        Built b;
        b.put(0, kWin0v, 2, (10u << 8) | 10u);
        b.run();
        check(name("window 0 with Y1 = Y2 is never on"), !(b.line(0, 10).w[kLwWinLatch] & 1) && !(b.line(0, 11).w[kLwWinLatch] & 1));
    }
    {
        Built b;
        b.put(0, kWin0v, 2, (250u << 8) | 5u);   // Y1 = 250: scanlines 256-262 of the 0..262 counter compare as 0-6, so Y2 = 5 is reached on scanline 261, inside the VBlank
        b.run();
        check(name("the 8-bit comparison wraps the VBlank counter: Y1 = 250, Y2 = 5 switches the window off before the frame"), !(b.line(0, 0).w[kLwWinLatch] & 1) && !(b.line(0, 4).w[kLwWinLatch] & 1) && !(b.line(0, 100).w[kLwWinLatch] & 1));
    }
    {
        Built b;
        b.put(0, kWin0v, 2, (100u << 8) | 255u);
        b.run();
        check(name("window 0 with Y2 = 255 is on from Y1 to the end of the visible lines"), !(b.line(0, 99).w[kLwWinLatch] & 1) && (b.line(0, 100).w[kLwWinLatch] & 1) && (b.line(0, 191).w[kLwWinLatch] & 1));
    }
    // ---- DISPCAPCNT, VRAMCNT, POWCNT1
    {
        Built b;
        b.put(0, kDispcapcnt, 4, 0);
        b.write(100, kDispcapcnt, 4, 0x80000000u);
        b.run();
        check(name("a capture started during the visible lines does not run in this frame"), b.dispcapcnt == 0);
        Built c;
        c.write(200, kDispcapcnt, 4, 0x80000000u);
        c.run();
        check(name("a capture started during VBlank runs in the next frame"), c.dispcapcnt == 0x80000000u);
    }
    {
        Built b;
        b.write(100, kLogVramcnt + 0, 1, 0x81);
        b.run();
        check(name("a VRAMCNT write on scanline 100 makes a second page map for scanlines 101 on"), b.versions.size() == 2 && b.version_of_line[100] == 0 && b.version_of_line[101] == 1 && b.vramcnt[0] == 0x81 &&
                                                                                                    b.versions[0][0] == 0 && b.versions[1][0] == 0x81);
    }
    {
        Built b;
        b.write(195, kLogVramcnt + 3, 1, 0x84);
        b.run();
        check(name("a VRAMCNT write during VBlank is in the first page map"), b.versions.size() == 1 && b.versions[0][3] == 0x84);
    }
    {
        Built b;
        b.write(50, kLogPowcnt1, 2, 0x020F);
        b.run();
        check(name("POWCNT1 switches the screens starting on the next line"), b.line_power[50] == 0x820F && b.line_power[51] == 0x020F && b.line_power.back() == 0x020F);
        Built c;
        c.write(50, kLogPowcnt1, 2, 0x820F);
        c.run();
        check(name("writing the same POWCNT1 keeps both screens in place"), c.line_power[50] == c.line_power[51] && c.line_power.back() == 0x820F);
        Built d;
        d.write(195, kLogPowcnt1, 2, 0x020F);
        d.run();
        check(name("a POWCNT1 change during VBlank swaps the screens for the frame"), d.line_power.front() == 0x020F && d.line_power.back() == 0x020F);
    }
}

}  // namespace ndogs::video

namespace ndogs {

void video_selftests(const CheckFn& check) {
    video::video_frontend_tests(check);
    video::video_known_answer_tests("CPU reference", [](const video::FrameInput& in, video::FrameOutput& out) { video::render_reference(in, out); }, check);
    video::geometry_known_answer_tests(check);
    video::raster_known_answer_tests("CPU reference", [](const video::FrameInput& in, video::FrameOutput& out) { video::render_reference(in, out); }, check);
}

}  // namespace ndogs
