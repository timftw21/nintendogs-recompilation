// The 2D engines on the GPU (DESIGN.txt section 4): what the compute passes share. Every rule follows the CPU reference (src/video/ppu_reference.cpp, which cites GBATEK for each),
// function for function, so that the two can be compared bit for bit.

// ---- buffers ---------------------------------------------------------------------------------------------------------------------------
// VRAM banks A-I as the machine holds them (video/types.h kBankOffset): written by display capture.
#ifndef VRAM_COHERENT
#define VRAM_COHERENT
#endif
layout(set = 0, binding = 0, std430) VRAM_COHERENT buffer VramBuf { uint vram[]; };
// The palette versions (256 of 512 words: engine A's BG and OBJ palettes, engine B's) and then the OAM versions (256 of 512 words).
layout(set = 0, binding = 1, std430) readonly buffer PalOamBuf { uint palOam[]; };
// The registers of each engine on each scanline: [engine][line][32 words] (video/types.h LineWord).
layout(set = 0, binding = 2, std430) readonly buffer LinesBuf { uint lineRegs[]; };
// VRAM page maps: [version 0-255][region 0-9][page 0-31] -> offset into `vram` or 0xFFFFFFFF.
layout(set = 0, binding = 3, std430) readonly buffer PagesBuf { uint pageTable[]; };
// Per scanline: palette version, OAM version, map version, POWCNT1.
layout(set = 0, binding = 4, std430) readonly buffer InfoBuf { uvec4 lineInfo[]; };
// Output: top and bottom screens (8-bit RGBA, R in the low byte) then engine A's composed colour before brightness (r | g << 8 | b << 16).
layout(set = 0, binding = 5, std430) buffer OutBuf { uint outPixels[]; };
// The sprite pixel of each engine, line and column: colour (24 bits), valid (24), semi-transparent (25), priority (26-27), OBJ window (28).
layout(set = 0, binding = 6, std430) buffer ObjBuf { uint objPixels[]; };
// Problems found while composing (flag bits of video/types.h) and counters: [0] flags, [1] engine A's lines cut by the OBJ time limit, [2] engine B's.
layout(set = 0, binding = 7, std430) buffer FlagBuf { uint flagWords[]; };
// The main memory display FIFO's words of the frame (two 15-bit pixels a word), or nothing.
layout(set = 0, binding = 8, std430) readonly buffer MmemBuf { uint mmem[]; };

// The 3D engine's image (256x192, r | g << 8 | b << 16 | a << 24, 6-bit colour and 5-bit alpha): written by r3d_final.comp when the frame uses 3D, read by the compose and capture passes.
#ifndef R3D_OUT_QUALIFIER
#define R3D_OUT_QUALIFIER readonly
#endif
layout(set = 0, binding = 15, std430) R3D_OUT_QUALIFIER buffer R3dOutBuf { uint r3dOut[]; };
// At an internal resolution above 1: three words for each of engine A's pixels that tell the upscale pass how the 3D layer entered it (compose.comp), and the finer screens it writes.
layout(set = 0, binding = 16, std430) buffer UpscaleInfoBuf { uint upscaleInfo[]; };
layout(set = 0, binding = 17, std430) buffer HiScreensBuf { uint hiScreens[]; };

layout(push_constant) uniform Params {
    uint dispcapcnt;   // DISPCAPCNT at line 0
    uint capture;      // the capture runs this frame
    uint hasMmem;      // the frame carries main memory display FIFO data
    uint firstLine;
    uint scale;        // the internal resolution enhancement (1 native, up to 4): above 1 the composer records what the upscale pass needs
} pc;

const uint kRegionPages[10] = uint[10](32u, 16u, 8u, 8u, 2u, 1u, 2u, 1u, 32u, 8u);
const uint kBankOffset[9] = uint[9](0x00000u, 0x20000u, 0x40000u, 0x60000u, 0x80000u, 0x90000u, 0x94000u, 0x98000u, 0xA0000u);
const uint kUnmapped = 0xFFFFFFFFu;
const uint OPAQUE = 1u << 24;

// LineWord indices.
const uint LW_DISPCNT = 0u, LW_BGCNT = 1u, LW_BGOFS = 5u, LW_BG2PAB = 9u, LW_BG2PCD = 10u, LW_BG2X = 11u, LW_BG2Y = 12u, LW_BG3PAB = 13u, LW_BG3PCD = 14u, LW_BG3X = 15u, LW_BG3Y = 16u;
const uint LW_WIN01H = 17u, LW_WIN01V = 18u, LW_WININOUT = 19u, LW_MOSAIC = 20u, LW_BLD = 21u, LW_BLDY = 22u, LW_MASTERBRIGHT = 23u, LW_WINLATCH = 24u;

// Flag bits (video/types.h Flag).
const uint FLAG_BITMAP_OBJ_ALPHA_A = 1u << 0, FLAG_BITMAP_OBJ_ALPHA_B = 1u << 1, FLAG_EXT_BG_A = 1u << 2, FLAG_EXT_BG_B = 1u << 3, FLAG_EXT_OBJ_A = 1u << 4, FLAG_EXT_OBJ_B = 1u << 5, FLAG_LARGE = 1u << 6;
void raiseFlag(uint f) { atomicOr(flagWords[0], f); }

// ---- the invocation's state
uint gE;      // the engine
uint gMap;    // the page map version of the line being composed
uint gPal;    // the palette version
uint gOam;    // the OAM version

uint LR(uint e, uint y, uint w) { return lineRegs[(e * 192u + y) * 32u + w]; }

uint vraw(uint o) { return (vram[o >> 2] >> ((o & 3u) * 8u)) & 0xFFu; }

// VRAM through the page map: an unmapped page reads 0; a region repeats over its size.
uint rbyte(uint region, uint off) {
    uint size = kRegionPages[region] << 14;
    off &= size - 1u;
    uint p = pageTable[(gMap * 10u + region) * 32u + (off >> 14)];
    if (p == kUnmapped) return 0u;
    return vraw(p + (off & 16383u));
}
uint rhalf(uint region, uint off) { return rbyte(region, off) | (rbyte(region, off + 1u) << 8); }
bool rmapped(uint region, uint off) {
    uint size = kRegionPages[region] << 14;
    off &= size - 1u;
    return pageTable[(gMap * 10u + region) * 32u + (off >> 14)] != kUnmapped;
}
uint bgRegion() { return gE == 0u ? 0u : 2u; }
uint objRegion() { return gE == 0u ? 1u : 3u; }

uint palHalf(uint byteOffset) {
    uint o = gE * 0x400u + byteOffset;
    return (palOam[gPal * 512u + (o >> 2)] >> ((o & 2u) * 8u)) & 0xFFFFu;
}
uint oamHalf(uint e, uint off) {
    uint o = e * 0x400u + off;
    return (palOam[(256u + gOam) * 512u + (o >> 2)] >> ((o & 2u) * 8u)) & 0xFFFFu;
}

// A palette colour is 15 bits; the engines work in 6 bits a channel: a 5-bit channel is shifted left one (video/types.h expand5).
uint from555(uint c) {
    uint r = (c & 31u) << 1, g = ((c >> 5) & 31u) << 1, b = ((c >> 10) & 31u) << 1;
    return OPAQUE | r | (g << 8) | (b << 16);
}
uint chan(uint c, uint i) { return (c >> (8u * i)) & 0xFFu; }
uint widen6(uint c6) { return (c6 << 2) | (c6 >> 4); }
int s16(uint v) { return int(v << 16) >> 16; }

// GBATEK, DS Video Stuff: master brightness (and BLDY's effects) on 6-bit intensities: up new = old + (63 - old) * factor / 16, down new = old - old * factor / 16, rounded as below.
// The rounding biases are melonDS's (see video/ppu_reference.cpp): BLDY up 8, down 7; master brightness up 0, down 15.
uint brightnessEffect(uint rgb, uint mode, uint factor, bool master) {
    factor = min(factor, 16u);
    uint bias = master ? (mode == 1u ? 0u : 15u) : (mode == 1u ? 8u : 7u);
    uint o = 0u;
    for (uint i = 0u; i < 3u; ++i) {
        uint c = chan(rgb, i);
        uint v = mode == 1u ? c + (((63u - c) * factor + bias) >> 4) : c - ((c * factor + bias) >> 4);
        o |= v << (8u * i);
    }
    return o;
}
// GBATEK, GBA LCD I/O Color Special Effects: I = MIN(max, I1st * EVA + I2nd * EVB), the factors in sixteenths (above 16 count as 16).
uint blendColours(uint a, uint b, uint eva, uint evb) {
    eva = min(eva, 16u);
    evb = min(evb, 16u);
    uint o = 0u;
    for (uint i = 0u; i < 3u; ++i) o |= min(63u, (chan(a, i) * eva + chan(b, i) * evb + 8u) >> 4) << (8u * i);
    return o;
}

uint mmemPixel(uint i) { return (mmem[i >> 1] >> ((i & 1u) * 16u)) & 0xFFFFu; }

// The 3D layer's pixel at column x of the screen. GBATEK, DS 3D Final 2D Output: BG0HOFS scrolls the layer through 512 columns, the image and then 256 transparent ones; display capture takes
// the scrolled image too (melonDS GPU3D.cpp GetLine).
uint pixel3d(uint x, uint y) {
    uint column = (x + LR(0u, y, LW_BGOFS)) & 511u;
    return column < 256u ? r3dOut[y * 256u + column] : 0u;
}

// The colour an engine's LCD shows on a line, in 8 bits: after the master brightness, which leaves display mode 0 alone, or black while POWCNT1 bit 0 has the LCDs off.
uint displayPixel(uint c, uint mode, uint e, uint y) {
    if ((lineInfo[y].w & 1u) == 0u) return 0xFF000000u;
    uint mb = LR(e, y, LW_MASTERBRIGHT), mbMode = (mb >> 14) & 3u;
    if (mode != 0u && (mbMode == 1u || mbMode == 2u)) c = brightnessEffect(c, mbMode, mb & 0x1Fu, true);
    return 0xFF000000u | widen6(chan(c, 0u)) | (widen6(chan(c, 1u)) << 8) | (widen6(chan(c, 2u)) << 16);
}

// POWCNT1 bit 15 puts A on top. Route only the displayed colour, never the source of display capture.
uint screenBase(uint e, uint y) { return (e ^ ((lineInfo[y].w & 0x8000u) != 0u ? 0u : 1u)) * 49152u; }
// The display mode of a line (DISPCNT bits 16-17, engine B has two modes and shows white like mode 0 while it is off) and whether the graphics screen is composed at all:
// display mode 1, or engine A while a capture runs (the capture reads the graphics screen whatever is displayed). Forced blank (DISPCNT bit 7) composes no layer: that screen is white.
uint displayMode(uint e, uint y, uint dispcnt) {
    if (e == 1u && (lineInfo[y].w & 0x200u) == 0u) return 0u;
    return e == 0u ? (dispcnt >> 16) & 3u : (dispcnt >> 16) & 1u;
}
bool wantGraphics(uint e, uint y, uint dispcnt) { return displayMode(e, y, dispcnt) == 1u || (e == 0u && pc.capture != 0u); }
bool forcedBlank(uint dispcnt) { return (dispcnt & 0x80u) != 0u; }
