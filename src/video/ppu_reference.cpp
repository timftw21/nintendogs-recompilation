// The CPU reference for the 2D engines (see ppu_reference.h). Every rule cites GBATEK; where GBATEK is silent the choice is marked MODEL and listed in knowledge/README.md.

#include "video/ppu_reference.h"
#include "video/rasterizer.h"

#include <algorithm>
#include <cstring>

namespace ndogs::video {

namespace {

// A line of one layer: 0 is transparent, else bit 24 set and the colour in 6 bits per channel (r | g << 8 | b << 16).
constexpr u32 kOpaque = 1u << 24;
inline u32 rgb6(u32 r, u32 g, u32 b) { return r | (g << 8) | (b << 16); }
inline u32 from555(u32 c) { return kOpaque | rgb6(expand5(c & 31), expand5((c >> 5) & 31), expand5((c >> 10) & 31)); }
inline u32 chan(u32 c, int i) { return (c >> (8 * i)) & 0xFF; }

struct ObjPixel {
    bool valid = false, semi = false;   // semi: a semi-transparent sprite, or a bitmap sprite (which always blends with its own alpha)
    u8 priority = 0;
    u32 rgb = 0;
    u8 eva = 0;                          // a bitmap sprite's blend weight, alpha + 1 of 16 (0: the sprite blends with BLDALPHA's EVA and EVB)
};

class Engine {
public:
    Engine(const FrameInput& in, FrameOutput& out, int engine, Trace2D* trace = nullptr) : in_(in), out_(out), vram_(in.capture ? out.vram_after_capture.data() : in.vram_data()), e_(engine), trace_(trace && trace->engine == engine ? trace : nullptr) {}

    static int bg_type(int engine, u32 mode, int n);

    // Composes line y; writes the 6-bit composed colours (before master brightness) into pre[256] and the final 8-bit pixels into px[256].
    void line(u32 y, u32* pre, u32* px);

private:
    const FrameInput& in_;
    FrameOutput& out_;
    const u8* vram_;
    int e_;
    Trace2D* trace_ = nullptr;

    const LineRegs& regs(u32 y) const { return in_.line[e_][y]; }
    void flag(u32 f) { out_.flags |= f; }
    const u8* palette_ = nullptr;
    const u8* oam_ = nullptr;
    const VramMap* map_ = nullptr;

    // ---- VRAM through the page map (GBATEK, DS Memory Control - VRAM): an unmapped page reads 0; a region repeats over its size.
    u8 vbyte(Region r, u32 off) const {
        const u32 size = kRegionPageCount[r] << kPageShift;
        off &= size - 1;
        const u32 page = map_->page[r][off >> kPageShift];
        if (page == kUnmapped) return 0;
        const u32 at = page + (off & (kPageBytes - 1));
        out_.vram_pages_read[(at >> 12) >> 6] |= 1ull << ((at >> 12) & 63);
        return vram_[at];
    }
    u32 vhalf(Region r, u32 off) const { return vbyte(r, off) | (static_cast<u32>(vbyte(r, off + 1)) << 8); }
    bool mapped(Region r, u32 off) const { return map_->page[r][(off & ((kRegionPageCount[r] << kPageShift) - 1)) >> kPageShift] != kUnmapped; }
    Region bg_region() const { return e_ == 0 ? kBgA : kBgB; }
    Region obj_region() const { return e_ == 0 ? kObjA : kObjB; }
    u32 pal(u32 byte_offset) const { return palette_[e_ * 0x400 + byte_offset] | (static_cast<u32>(palette_[e_ * 0x400 + byte_offset + 1]) << 8); }

    // GBATEK, DS Video BG Modes / Control: what each BG is in each BG mode (bg_type, above). 0 none, 1 text, 2 affine, 3 extended, 4 large bitmap, 5 the 3D layer.
    void render_bg(int n, u32 y, u32* out);
    void render_text(int n, const LineRegs& r, u32 y, u32 x_count, u32* out, const u32* xmap);
    void render_affine(int n, int type, const LineRegs& r, u32 x_count, const u32* xmap, u32* out);
    void render_obj(u32 y, ObjPixel* obj, bool* objwin);
    void window_flags(u32 y, u32 x, const bool* objwin, u32& control) const;
    static u32 brightness(u32 rgb, u32 mode, u32 factor, bool master);
    static u32 blend(u32 a, u32 b, u32 eva, u32 evb);
    static u32 blend5(u32 a, u32 b, u32 alpha);
};

int Engine::bg_type(int engine, u32 mode, int n) {
    static const u8 a[8][4] = {{1, 1, 1, 1}, {1, 1, 1, 2}, {1, 1, 2, 2}, {1, 1, 1, 3}, {1, 1, 2, 3}, {1, 1, 3, 3}, {5, 0, 4, 0}, {0, 0, 0, 0}};
    if (mode > 6 || (engine == 1 && mode == 6)) return 0;
    return a[mode][n];
}

// ---- backgrounds -----------------------------------------------------------------------------------------------------------------

// GBATEK, DS Video BG Modes / Control and the GBA BG text mode: 8x8 tiles, 16-bit map entries (tile 0-9, h-flip 10, v-flip 11, palette 12-15), 4 or 8 bits per pixel.
// `xmap` maps the 256 screen x to the x the layer is sampled at (the mosaic's upper-left pixel); the BG line is `y` of the regs `r` (also mosaic: the block's first line).
void Engine::render_text(int n, const LineRegs& r, u32 y, u32 count, u32* out, const u32* xmap) {
    const u32 cnt = r.w[kLwBgcnt + n], dispcnt = r.w[kLwDispcnt];
    const u32 hofs = r.w[kLwBgOfs + n] & 0x1FF, vofs = (r.w[kLwBgOfs + n] >> 16) & 0x1FF;
    const u32 size = cnt >> 14, width = 256u << (size & 1), height = 256u << (size >> 1);
    const u32 screen_base = ((cnt >> 8) & 0x1F) * 0x800 + (e_ == 0 ? ((dispcnt >> 27) & 7) * 0x10000 : 0);   // engine A: + DISPCNT bits 27-29 in 64K steps
    const u32 char_base = ((cnt >> 2) & 0xF) * 0x4000 + (e_ == 0 ? ((dispcnt >> 24) & 7) * 0x10000 : 0);
    const bool colour256 = cnt & 0x80, ext = (dispcnt >> 30) & 1;
    const u32 slot = n == 0 ? ((cnt & 0x2000) ? 2 : 0) : n == 1 ? ((cnt & 0x2000) ? 3 : 1) : static_cast<u32>(n);   // GBATEK, DS Video Extended Palettes: BG0/BG1 may use slot 2/3
    const u32 sy = (y + vofs) & (height - 1);
    for (u32 x = 0; x < count; ++x) {
        const u32 sx = (xmap[x] + hofs) & (width - 1);
        const u32 block = (sy >> 8) * (width >> 8) + (sx >> 8);
        const u32 entry_address = screen_base + block * 0x800 + (((sy & 0xFF) >> 3) * 32 + ((sx & 0xFF) >> 3)) * 2;
        const u32 entry = vhalf(bg_region(), entry_address);
        const u32 tile = entry & 0x3FF;
        u32 px = sx & 7, py = sy & 7;
        if (entry & 0x400) px ^= 7;
        if (entry & 0x800) py ^= 7;
        const u32 palette_number = entry >> 12;
        u32 index;
        if (colour256) {
            index = vbyte(bg_region(), char_base + tile * 64 + py * 8 + px);
            if (index == 0) { out[x] = 0; continue; }
            if (ext) {
                const Region er = e_ == 0 ? kExtBgA : kExtBgB;
                if (!mapped(er, slot * 0x2000)) flag(e_ == 0 ? kFlagExtBgUnmappedA : kFlagExtBgUnmappedB);
                out[x] = from555(vhalf(er, slot * 0x2000 + (palette_number * 256 + index) * 2));
            } else {
                out[x] = from555(pal(index * 2));
            }
        } else {
            const u32 b = vbyte(bg_region(), char_base + tile * 32 + py * 4 + (px >> 1));
            index = (px & 1) ? b >> 4 : b & 15;
            out[x] = index == 0 ? 0 : from555(pal((palette_number * 16 + index) * 2));
        }
    }
}

// GBATEK, GBA BG Modes 1 and 2 (rotation/scaling) and DS Video BG Modes / Control: affine (8-bit map entries), extended (16-bit map entries, 256-colour or direct-colour
// bitmaps) and the large 256-colour bitmap. The reference point of the line is in the regs; texture coordinates are 8-bit fixed point.
void Engine::render_affine(int n, int type, const LineRegs& r, u32 count, const u32* xmap, u32* out) {
    const u32 cnt = r.w[kLwBgcnt + n], dispcnt = r.w[kLwDispcnt];
    const u32 pab = r.w[n == 2 ? kLwBg2Pab : kLwBg3Pab], pcd = r.w[n == 2 ? kLwBg2Pcd : kLwBg3Pcd];
    const s32 pa = static_cast<s16>(pab & 0xFFFF), pc = static_cast<s16>(pcd & 0xFFFF);
    const s32 refx = static_cast<s32>(r.w[n == 2 ? kLwBg2X : kLwBg3X]), refy = static_cast<s32>(r.w[n == 2 ? kLwBg2Y : kLwBg3Y]);
    const u32 size = cnt >> 14;
    const bool wrap = cnt & 0x2000;   // "area overflow": wrap around instead of transparent outside
    // Sub-type of an extended BG (BGxCNT bits 7 and 2).
    enum { kMap8, kMap16, kBitmap256, kBitmapDirect, kLarge } kind = kMap8;
    u32 width, height;
    if (type == 4) {
        kind = kLarge;
        width = size == 0 ? 512 : 1024, height = size == 0 ? 1024 : 512;   // GBATEK: large screen bitmap, size 0 512x1024, size 1 1024x512 (256 colours)
        if (size > 1) flag(kFlagLargeBitmapSize);
    } else if (type == 3) {
        if (!(cnt & 0x80)) kind = kMap16;
        else kind = (cnt & 0x04) ? kBitmapDirect : kBitmap256;
        if (kind == kMap16) {
            width = height = 128u << size;
        } else {
            static const u32 w[4] = {128, 256, 512, 512}, h[4] = {128, 256, 256, 512};
            width = w[size], height = h[size];
        }
    } else {
        width = height = 128u << size;
    }
    const u32 screen_base = ((cnt >> 8) & 0x1F) * 0x800 + (e_ == 0 ? ((dispcnt >> 27) & 7) * 0x10000 : 0);
    const u32 char_base = ((cnt >> 2) & 0xF) * 0x4000 + (e_ == 0 ? ((dispcnt >> 24) & 7) * 0x10000 : 0);
    const u32 bitmap_base = ((cnt >> 8) & 0x1F) * 0x4000;   // bitmaps: BGxCNT bits 8-12 in 16K steps, no DISPCNT term
    const bool ext = (dispcnt >> 30) & 1;
    for (u32 x = 0; x < count; ++x) {
        const s32 fx = refx + pa * static_cast<s32>(xmap[x]), fy = refy + pc * static_cast<s32>(xmap[x]);
        s32 tx = fx >> 8, ty = fy >> 8;
        if (wrap) {
            tx &= static_cast<s32>(width) - 1;
            ty &= static_cast<s32>(height) - 1;
        } else if (tx < 0 || ty < 0 || tx >= static_cast<s32>(width) || ty >= static_cast<s32>(height)) {
            out[x] = 0;
            continue;
        }
        const u32 ux = static_cast<u32>(tx), uy = static_cast<u32>(ty);
        switch (kind) {
            case kMap8: {
                const u32 tile = vbyte(bg_region(), screen_base + (uy >> 3) * (width >> 3) + (ux >> 3));
                const u32 index = vbyte(bg_region(), char_base + tile * 64 + (uy & 7) * 8 + (ux & 7));
                out[x] = index == 0 ? 0 : from555(pal(index * 2));
                break;
            }
            case kMap16: {
                const u32 entry = vhalf(bg_region(), screen_base + ((uy >> 3) * (width >> 3) + (ux >> 3)) * 2);
                u32 px = ux & 7, py = uy & 7;
                if (entry & 0x400) px ^= 7;
                if (entry & 0x800) py ^= 7;
                const u32 index = vbyte(bg_region(), char_base + (entry & 0x3FF) * 64 + py * 8 + px);
                if (index == 0) { out[x] = 0; break; }
                if (ext) {
                    const Region er = e_ == 0 ? kExtBgA : kExtBgB;
                    if (!mapped(er, static_cast<u32>(n) * 0x2000)) flag(e_ == 0 ? kFlagExtBgUnmappedA : kFlagExtBgUnmappedB);
                    out[x] = from555(vhalf(er, static_cast<u32>(n) * 0x2000 + ((entry >> 12) * 256 + index) * 2));
                } else {
                    out[x] = from555(pal(index * 2));
                }
                break;
            }
            case kBitmap256: {
                const u32 index = vbyte(bg_region(), bitmap_base + uy * width + ux);
                out[x] = index == 0 ? 0 : from555(pal(index * 2));
                break;
            }
            case kBitmapDirect: {
                const u32 c = vhalf(bg_region(), bitmap_base + (uy * width + ux) * 2);
                out[x] = (c & 0x8000) ? from555(c) : 0;   // GBATEK: direct colour BGs: bit 15 is the alpha flag, 0 is transparent
                break;
            }
            case kLarge: {
                const u32 index = vbyte(bg_region(), uy * width + ux);
                out[x] = index == 0 ? 0 : from555(pal(index * 2));
                break;
            }
        }
    }
}

// Mosaic (GBATEK, GBA LCD I/O Mosaic Function): a block of (H+1) x (V+1) pixels takes the colour of its upper-left pixel; sizes in MOSAIC bits 0-3 (BG H) and 4-7 (BG V), each
// stored as size - 1, enabled per BG by BGxCNT bit 6.
void Engine::render_bg(int n, u32 y, u32* out) {
    const LineRegs& r0 = regs(y);
    const u32 cnt = r0.w[kLwBgcnt + n];
    const int type = bg_type(e_, (r0.w[kLwDispcnt]) & 7, n);
    u32 xmap[kWidth];
    u32 ysrc = y;
    const LineRegs* r = &r0;
    if (cnt & 0x40) {
        const u32 mh = (r0.w[kLwMosaic] & 15) + 1, mv = ((r0.w[kLwMosaic] >> 4) & 15) + 1;
        for (u32 x = 0; x < kWidth; ++x) xmap[x] = x - x % mh;
        ysrc = y - y % mv;
        r = &regs(ysrc);   // the block's first line's registers: the pixels of that line repeat
    } else {
        for (u32 x = 0; x < kWidth; ++x) xmap[x] = x;
    }
    if (type == 1) render_text(n, *r, ysrc, kWidth, out, xmap);
    else render_affine(n, type, *r, kWidth, xmap, out);
}

// ---- sprites ---------------------------------------------------------------------------------------------------------------------

// GBATEK, GBA LCD OBJ Attributes and DS Video OBJs. OAM entry i of engine e is at e * 0x400 + i * 8. Sizes by shape (square, horizontal, vertical) and size.
void Engine::render_obj(u32 y, ObjPixel* obj, bool* objwin) {
    static const u8 widths[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}}, heights[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    const LineRegs& r = regs(y);
    const u32 dispcnt = r.w[kLwDispcnt];
    const u8* oam = &oam_[e_ * 0x400];
    auto half = [&](u32 off) { return static_cast<u32>(oam[off] | (oam[off + 1] << 8)); };
    // NITRO Programming Manual, table 5-8. Six cycles per dot, six cycles of
    // setup per line, and two cycles lost for each entry outside this line.
    const u32 budget = ((dispcnt & 0x800000) ? 256u : 355u) * 6 - 6;
    u32 used = 0;
    bool limited = false;
    const u32 mosaic_v = ((r.w[kLwMosaic] >> 12) & 15) + 1, mosaic_h = ((r.w[kLwMosaic] >> 8) & 15) + 1;
    for (u32 i = 0; i < 128; ++i) {
        const u32 a0 = half(i * 8), a1 = half(i * 8 + 2), a2 = half(i * 8 + 4);
        const bool rot = a0 & 0x100;
        const u32 shape = a0 >> 14;
        if ((!rot && (a0 & 0x200)) || shape == 3) {   // disabled or prohibited
            used = std::min(budget, used + 2);
            continue;
        }
        const u32 size = a1 >> 14;
        const u32 w = widths[shape][size], h = heights[shape][size];
        const bool dbl = rot && (a0 & 0x200);
        const u32 bw = dbl ? 2 * w : w, bh = dbl ? 2 * h : h;
        const u32 mode = (a0 >> 10) & 3;
        const bool mosaic = a0 & 0x1000;
        const s32 x0 = static_cast<s32>((a1 & 0x1FF) ^ 0x100) - 256;
        if (((y - (a0 & 0xFF)) & 0xFF) >= bh || x0 + static_cast<s32>(bw) <= 0) {   // Y wraps modulo 256
            used = std::min(budget, used + 2);
            continue;
        }
        // The scanline the sprite's pixels are taken from: a mosaic sprite repeats its first row of each block of lines (MODEL: blocks aligned to the screen).
        const u32 ly = mosaic ? y - y % mosaic_v : y;
        const u32 dy_raw = (ly - (a0 & 0xFF)) & 0xFF;
        const u32 dy = dy_raw >= bh ? 0 : dy_raw;   // (the mosaic line can fall above the sprite's first row: it then takes the first row)
        const u32 cost = rot ? 10 + 2 * bw : bw;
        const u32 avail = budget - used;
        u32 pixels = bw;
        if (cost > avail) {
            limited = true;
            pixels = rot ? (avail > 10 ? (avail - 10) / 2 : 0) : avail;
        }
        used = std::min(budget, used + cost);
        for (u32 k = 0; k < pixels; ++k) {
            const s32 sx = x0 + static_cast<s32>(k);
            if (sx < 0 || sx >= 256) continue;
            u32 col_x = k;
            if (mosaic) {
                const s32 qx = sx - sx % static_cast<s32>(mosaic_h);
                col_x = static_cast<u32>(std::max<s32>(0, qx - x0));
            }
            // Position inside the sprite's own image.
            s32 u, v;
            if (rot) {
                const u32 group = (a1 >> 9) & 31;
                const s32 pa = static_cast<s16>(half((group * 4 + 0) * 8 + 6)), pb = static_cast<s16>(half((group * 4 + 1) * 8 + 6)), pc = static_cast<s16>(half((group * 4 + 2) * 8 + 6)),
                          pd = static_cast<s16>(half((group * 4 + 3) * 8 + 6));
                const s32 ix = static_cast<s32>(col_x) - static_cast<s32>(bw / 2), iy = static_cast<s32>(dy) - static_cast<s32>(bh / 2);
                u = ((pa * ix + pb * iy) >> 8) + static_cast<s32>(w / 2);
                v = ((pc * ix + pd * iy) >> 8) + static_cast<s32>(h / 2);
                if (u < 0 || v < 0 || u >= static_cast<s32>(w) || v >= static_cast<s32>(h)) continue;
            } else {
                u = (a1 & 0x1000) ? static_cast<s32>(w - 1 - col_x) : static_cast<s32>(col_x);
                v = (a1 & 0x2000) ? static_cast<s32>(h - 1 - dy) : static_cast<s32>(dy);
            }
            u32 color = 0;
            bool opaque = false;
            const u32 tile = a2 & 0x3FF;
            if (mode == 3) {
                // Bitmap OBJ (GBATEK, DS Video OBJs): 15-bit colour, bit 15 the alpha flag; attr2 bits 12-15 are the "Alpha-OAM value", and GBATEK gives no rule for it. MODEL (melonDS
                // GPU2D_Soft.cpp DrawSprite_*, "spritemode == 3", and ColorComposite): alpha 0 hides the sprite, otherwise its pixels blend with the layer below, when that is a second
                // target, with EVA = alpha + 1 and EVB = 16 - EVA, whatever BLDALPHA says. Open until hardware: the game's fade between two bitmap OBJs (alpha 15, BLDALPHA stepping 14/2 ..
                // 8/8) reads smoothly with this rule and flickers with BLDALPHA's, which is the evidence for it.
                if ((a2 >> 12) == 0) continue;
                u32 address;
                if (dispcnt & 0x40) address = tile * ((e_ == 0 && (dispcnt & 0x400000)) ? 256 : 128) + (static_cast<u32>(v) * w + static_cast<u32>(u)) * 2;   // 1D
                else {
                    const u32 src_width = (dispcnt & 0x20) ? 256 : 128, mask = (dispcnt & 0x20) ? 0x1F : 0x0F;
                    address = (tile & mask) * 0x10 + (tile & ~mask) * 0x80 + (static_cast<u32>(v) * src_width + static_cast<u32>(u)) * 2;
                }
                const u32 c = vhalf(obj_region(), address);
                opaque = c & 0x8000;
                color = from555(c);
            } else {
                const bool colour256 = a0 & 0x2000;
                const u32 tile_bytes = colour256 ? 64 : 32, tx = static_cast<u32>(u) >> 3, ty = static_cast<u32>(v) >> 3, px = static_cast<u32>(u) & 7, py = static_cast<u32>(v) & 7;
                u32 address;
                if (!(dispcnt & 0x10)) address = tile * 32 + ty * 0x400 + tx * tile_bytes;   // 2D mapping: 32 tiles of 32 bytes to a row
                else address = tile * (32u << ((dispcnt >> 20) & 3)) + (ty * (w >> 3) + tx) * tile_bytes;   // 1D mapping: boundary 32 << DISPCNT bits 20-21
                u32 index;
                if (colour256) {
                    index = vbyte(obj_region(), address + py * 8 + px);
                    if (index != 0) {
                        opaque = true;
                        if (dispcnt & 0x80000000u) {
                            const Region er = e_ == 0 ? kExtObjA : kExtObjB;
                            if (!mapped(er, 0)) flag(e_ == 0 ? kFlagExtObjUnmappedA : kFlagExtObjUnmappedB);
                            color = from555(vhalf(er, ((a2 >> 12) * 256 + index) * 2));
                        } else {
                            color = from555(pal(0x200 + index * 2));
                        }
                    }
                } else {
                    const u32 b = vbyte(obj_region(), address + py * 4 + (px >> 1));
                    index = (px & 1) ? b >> 4 : b & 15;
                    if (index != 0) {
                        opaque = true;
                        color = from555(pal(0x200 + ((a2 >> 12) * 16 + index) * 2));
                    }
                }
            }
            if (!opaque) continue;
            if (mode == 2) {   // OBJ window sprite: its opaque pixels shape the window, they are not drawn
                objwin[sx] = true;
                continue;
            }
            const u8 prio = (a2 >> 10) & 3;
            ObjPixel& p = obj[sx];
            if (!p.valid || prio < p.priority) p = {true, mode == 1 || mode == 3, prio, color & 0xFFFFFF, mode == 3 ? static_cast<u8>((a2 >> 12) + 1) : u8{0}};
        }
    }
    if (limited) ++out_.sprite_limit_lines[e_];
}

// ---- windows, effects -----------------------------------------------------------------------------------------------------------

// GBATEK, GBA LCD I/O Window Feature, with the DS notes of DS Video Stuff: X1 = 0 counts as 0 and X2 = 0 as 256, a window with X1 = X2 = 0 is not displayed; X1 > X2 wraps.
// WININ: window 0 in bits 0-7, window 1 in 8-15; WINOUT: outside in bits 0-7, the OBJ window in 8-15. Each byte: bits 0-3 BG0-3, bit 4 OBJ, bit 5 colour effects.
void Engine::window_flags(u32 y, u32 x, const bool* objwin, u32& control) const {
    const LineRegs& r = regs(y);
    const u32 dispcnt = r.w[kLwDispcnt];
    if (!(dispcnt & 0xE000)) { control = 0x3F; return; }
    const u32 winin = r.w[kLwWinInOut] & 0xFFFF, winout = r.w[kLwWinInOut] >> 16;
    for (int w = 0; w < 2; ++w) {
        if (!(dispcnt & (0x2000u << w))) continue;
        if (!((r.w[kLwWinLatch] >> w) & 1)) continue;
        const u32 h = (r.w[kLwWin01H] >> (16 * w)) & 0xFFFF;
        const u32 x1 = h >> 8, x2raw = h & 0xFF;
        if (x1 == 0 && x2raw == 0) continue;
        const u32 x2 = x2raw == 0 ? 256 : x2raw;
        const bool inside = x1 <= x2 ? (x >= x1 && x < x2) : (x >= x1 || x < x2);
        if (inside) { control = (winin >> (8 * w)) & 0xFF; return; }
    }
    if ((dispcnt & 0x8000) && objwin[x]) { control = (winout >> 8) & 0xFF; return; }
    control = winout & 0xFF;
}

// GBATEK, DS Video Stuff, Master Brightness: new = old + (63 - old) * factor / 16, or old - old * factor / 16, on 6-bit intensities; factors above 16 count as 16.
// (GBATEK gives no rounding: MODEL, truncating division. The same formulas serve BLDY's brightness effects.)
u32 Engine::brightness(u32 rgb, u32 mode, u32 factor, bool master) {
    factor = std::min<u32>(factor, 16);
    // The rounding biases are melonDS's (GPU2D_Soft.cpp ColorComposite and DrawScanline: BLDY up 0x8, down 0x7; master brightness up 0x0, down 0xF), which GBATEK does not give. In both uses the
    // master brightness's rounds the exact result down and BLDY's to the nearest. Open until hardware footage; the first reference set's fades (brightness up by master brightness) do not tell them apart.
    const u32 bias = master ? (mode == 1 ? 0u : 0xFu) : (mode == 1 ? 0x8u : 0x7u);
    u32 out = 0;
    for (int i = 0; i < 3; ++i) {
        const u32 c = chan(rgb, i);
        const u32 v = mode == 1 ? c + (((63 - c) * factor + bias) >> 4) : c - ((c * factor + bias) >> 4);
        out |= v << (8 * i);
    }
    return out;
}

// GBATEK, GBA LCD I/O Color Special Effects: I = MIN(max, I1st * EVA + I2nd * EVB) with the factors in sixteenths (above 16 count as 16); 6-bit intensities here.
u32 Engine::blend(u32 a, u32 b, u32 eva, u32 evb) {
    eva = std::min<u32>(eva, 16);
    evb = std::min<u32>(evb, 16);
    u32 out = 0;
    for (int i = 0; i < 3; ++i) out |= std::min<u32>(63, (chan(a, i) * eva + chan(b, i) * evb + 8) >> 4) << (8 * i);   // melonDS ColorBlend4's rounding bias of 8 (GBATEK gives none)
    return out;
}

// melonDS GPU2D_Soft.h ColorBlend5: the 3D pixel's 5-bit alpha + 1 over 32, with the rounding bias of 0x10 (evidence from hardware tests as melonDS reports them; the 2D effects above
// truncate, a decision phase 3 checks against hardware references).
u32 Engine::blend5(u32 a, u32 b, u32 alpha) {
    const u32 eva = alpha + 1, evb = 32 - eva;
    if (eva == 32) return a;
    u32 out = 0;
    for (int i = 0; i < 3; ++i) out |= std::min<u32>(63, (chan(a, i) * eva + chan(b, i) * evb + 0x10) >> 5) << (8 * i);
    return out;
}

// A powered-down engine B shows white like display mode 0, bypassing master brightness.
u32 display_mode_for(const FrameInput& in, int engine, u32 y, u32 dispcnt) {
    if (engine == 1 && !(in.powcnt1[y] & 0x200)) return 0;
    return (dispcnt >> 16) & (engine == 0 ? 3 : 1);
}

void Engine::line(u32 y, u32* pre, u32* px) {
    palette_ = in_.palette_versions[in_.palette_version[y]].data();
    oam_ = in_.oam_versions[in_.oam_version[y]].data();
    map_ = &in_.map_at(y);
    const LineRegs& r = regs(y);
    const u32 dispcnt = r.w[kLwDispcnt];
    const u32 bgmode = dispcnt & 7;
    const u32 display_mode = display_mode_for(in_, e_, y, dispcnt);
    const bool want_graphics = display_mode == 1 || (e_ == 0 && in_.capture);
    u32 composed[kWidth] = {};
    if (want_graphics) {
        if (dispcnt & 0x80) {
            // Forced blank composes no layer: the graphics screen is white, and capture and master brightness take it like any other (melonDS GPU2D_Soft.cpp DrawScanline_BGOBJ).
            std::fill(std::begin(composed), std::end(composed), rgb6(63, 63, 63));
        } else if (bgmode == 7 || (e_ == 1 && bgmode == 6)) {
            // reserved: frame_problems() has stopped the frame before it gets here
        } else {
            u32 bg[4][kWidth] = {};
            u32 alpha3d[kWidth] = {};
            bool is3d = false;
            for (int n = 0; n < 4; ++n) {
                if (!((dispcnt >> (8 + n)) & 1)) continue;
                const int type = bg_type(e_, bgmode, n);
                if (type == 0) continue;
                if (type == 5 || (n == 0 && e_ == 0 && (dispcnt & 8))) {
                    // The 3D layer is BG0 of engine A (GBATEK, DS 3D Final Output; melonDS GPU2D_Soft.cpp DrawBG_3D): a pixel with alpha 0 is transparent, the others carry their alpha.
                    is3d = true;
                    for (u32 x = 0; x < kWidth; ++x) {
                        const u32 column = column_3d(in_, x, y), c = column < kWidth ? out_.render3d[y * kWidth + column] : 0;
                        if (c >> 24) bg[n][x] = kOpaque | (c & 0xFFFFFF), alpha3d[x] = c >> 24;
                    }
                    continue;
                }
                render_bg(n, y, bg[n]);
            }
            ObjPixel obj[kWidth] = {};
            bool objwin[kWidth] = {};
            if (dispcnt & 0x1000) render_obj(y, obj, objwin);
            const u32 backdrop = from555(pal(0)) & 0xFFFFFF;
            const u32 bld = r.w[kLwBld], bldcnt = bld & 0xFFFF, bldalpha = bld >> 16;
            const u32 effect = (bldcnt >> 6) & 3, target1 = bldcnt & 0x3F, target2 = (bldcnt >> 8) & 0x3F;
            const u32 eva = bldalpha & 0x1F, evb = (bldalpha >> 8) & 0x1F, evy = r.w[kLwBldy];
            for (u32 x = 0; x < kWidth; ++x) {
                u32 control;
                window_flags(y, x, objwin, control);
                // The two topmost opaque pixels: lower BGxCNT priority first; at equal priority the OBJ before BG0-3 (GBATEK, GBA LCD I/O BG Control, OBJ Priority).
                int layer[2] = {5, 5};
                u32 colour[2] = {backdrop, backdrop};
                bool semi = false;
                u32 semi_eva = 0;
                int found = 0;
                for (u32 prio = 0; prio < 4 && found < 2; ++prio) {
                    if ((control & 0x10) && obj[x].valid && obj[x].priority == prio) {
                        layer[found] = 4, colour[found] = obj[x].rgb;
                        if (found == 0) semi = obj[x].semi, semi_eva = obj[x].eva;
                        ++found;
                    }
                    for (int n = 0; n < 4 && found < 2; ++n) {
                        if (!((dispcnt >> (8 + n)) & 1) || !(control & (1u << n)) || (r.w[kLwBgcnt + n] & 3) != prio || !bg[n][x]) continue;
                        layer[found] = n, colour[found] = bg[n][x] & 0xFFFFFF;
                        ++found;
                    }
                }
                u32 c = colour[0];
                const char* decision = "no effect";
                // The pixel below (the second target) exists unless the top pixel is the backdrop itself.
                const bool has_second = found >= 1;
                if (is3d && layer[0] == 0 && alpha3d[x] && (target2 & (1u << layer[1]))) {
                    // 3D layer blending (melonDS GPU2D_Soft.cpp ColorComposite, "3D layer blending"): a 3D pixel on top of a second-target layer blends with its own alpha, whatever BLDCNT's
                    // effect says and whatever the window's effects bit says.
                    c = blend5(colour[0], colour[1], alpha3d[x]);
                    decision = "3D layer on top of a second target: blended with the 3D pixel's own alpha (ColorBlend5), whatever BLDCNT says";
                } else if (layer[0] == 4 && semi && (target2 & (1u << layer[1]))) {
                    // Like 3D, forced OBJ alpha takes priority over window effects (melonDS ColorComposite).
                    c = semi_eva ? blend(colour[0], colour[1], semi_eva, 16 - semi_eva) : blend(colour[0], colour[1], eva, evb);
                    decision = semi_eva ? "bitmap sprite over a second target: its own alpha (EVA = alpha + 1, EVB = 16 - EVA)" : "semi-transparent sprite over a second target: alpha blend with BLDALPHA";
                } else if ((control & 0x20) && has_second) {
                    if (effect == 1) {
                        if ((target1 & (1u << layer[0])) && (target2 & (1u << layer[1]))) {
                            c = blend(colour[0], colour[1], eva, evb);
                            decision = "alpha blend (BLDCNT effect 1) of a first target over a second target, BLDALPHA's EVA and EVB";
                        } else {
                            decision = "alpha blend selected but the top layer is not a first target or the one below not a second target: unblended";
                        }
                    } else if (effect >= 2) {
                        if (target1 & (1u << layer[0])) {
                            c = brightness(colour[0], effect - 1, evy, false);
                            decision = effect == 2 ? "brightness increase (BLDCNT effect 2) of a first target by BLDY" : "brightness decrease (BLDCNT effect 3) of a first target by BLDY";
                        } else {
                            decision = "brightness effect selected but the top layer is not a first target";
                        }
                    }
                } else if ((control & 0x20) && effect >= 2 && (target1 & 0x20)) {
                    c = brightness(colour[0], effect - 1, evy, false);   // the backdrop as the first target
                    decision = "brightness effect on the backdrop as the first target";
                } else if (!(control & 0x20)) {
                    decision = "the window's colour effects bit is clear: no effect";
                }
                composed[x] = c;
                if (display_mode == 1 && trace_ && trace_->y == static_cast<s32>(y) && trace_->x == static_cast<s32>(x)) {
                    Trace2D& t = *trace_;
                    t.recorded = true;
                    t.dispcnt = dispcnt, t.window_control = control, t.bldcnt = bldcnt, t.bldalpha = bldalpha, t.bldy = evy, t.master_bright = r.w[kLwMasterBright];
                    static const char* const names[6] = {"BG0", "BG1", "BG2", "BG3", "OBJ", "backdrop"};
                    for (int n = 0; n < 6; ++n) t.layers[n].name = names[n];
                    for (int n = 0; n < 4; ++n) {
                        auto& l = t.layers[n];
                        l.enabled = (dispcnt >> (8 + n)) & 1, l.allowed = (control >> n) & 1, l.opaque = bg[n][x] != 0, l.colour = bg[n][x] & 0xFFFFFF, l.priority = r.w[kLwBgcnt + n] & 3;
                        if (n == 0) l.alpha3d = alpha3d[x];
                    }
                    auto& o = t.layers[4];
                    o.enabled = (dispcnt & 0x1000) != 0, o.allowed = (control & 0x10) != 0, o.opaque = obj[x].valid, o.priority = obj[x].priority, o.colour = obj[x].rgb, o.semi = obj[x].semi, o.eva = obj[x].eva;
                    t.layers[5].enabled = true, t.layers[5].opaque = true, t.layers[5].colour = backdrop;
                    t.top = layer[0], t.second = layer[1], t.decision = decision, t.composed = c;
                }
            }
        }
    }
    // The display mode (DISPCNT bits 16-17), the master brightness, and the LCDs, which are dark while POWCNT1 bit 0 is clear (the game switches them off to sleep).
    const bool lcds_on = in_.powcnt1[y] & 1;
    for (u32 x = 0; x < kWidth; ++x) {
        u32 c = 0;
        switch (display_mode) {
            case 0: c = rgb6(63, 63, 63); break;
            case 1: c = composed[x]; break;
            case 2: {
                // VRAM display: a 256x192 direct-colour bitmap from the bank DISPCNT bits 18-19 select (GBATEK, DS Video BG Modes / Control).
                const u32 bank = (dispcnt >> 18) & 3;
                const u32 a = kBankOffset[bank] + (y * 256 + x) * 2;
                out_.vram_pages_read[(a >> 12) >> 6] |= 1ull << ((a >> 12) & 63);
                c = from555(vram_[a] | (vram_[a + 1] << 8)) & 0xFFFFFF;
                break;
            }
            case 3: c = in_.mmem.empty() ? 0 : from555(in_.mmem[y * 256 + x]) & 0xFFFFFF; break;
        }
        if (e_ == 0) pre[x] = want_graphics ? composed[x] : c;
        const u32 mb = r.w[kLwMasterBright];
        const u32 mb_mode = (mb >> 14) & 3;
        if (display_mode != 0 && (mb_mode == 1 || mb_mode == 2)) c = brightness(c, mb_mode, mb & 0x1F, true);
        px[x] = lcds_on ? 0xFF000000u | widen6(chan(c, 0)) | (widen6(chan(c, 1)) << 8) | (widen6(chan(c, 2)) << 16) : 0xFF000000u;
        if (trace_ && trace_->recorded && trace_->y == static_cast<s32>(y) && trace_->x == static_cast<s32>(x)) trace_->final_pixel = px[x];
    }
}

// ---- display capture --------------------------------------------------------------------------------------------------------------

// GBATEK, DS Video Capture and Main Memory Display Mode: DISPCAPCNT bits 0-4 EVA, 8-12 EVB, 16-17 VRAM write bank, 18-19 write offset, 20-21 size, 24 source A (0 the graphics
// screen BG+3D+OBJ, 1 the 3D screen), 25 source B (0 VRAM, 1 the main memory FIFO), 26-27 VRAM read offset, 29-30 capture mode (0 A, 1 B, 2/3 A+B blended), 31 enable.
// The captured data is 15-bit colour with an alpha bit (bit 15). MODEL: a line is read from source B whole, then written; 5-bit values come from the engine's 6-bit by dropping
// the least significant bit; the capture is of the graphics screen before master brightness; the blend rounds to nearest (melonDS 1.1, DoCapture).
void capture_line(const FrameInput& in, FrameOutput& out, u32 y) {
    const u32 cap = in.dispcapcnt;
    const u32 eva = std::min<u32>(cap & 0x1F, 16), evb = std::min<u32>((cap >> 8) & 0x1F, 16);
    const u32 write_bank = (cap >> 16) & 3, write_offset = ((cap >> 18) & 3) * 0x8000, size = (cap >> 20) & 3, source_b = (cap >> 25) & 1;
    const u32 read_offset = ((cap >> 26) & 3) * 0x8000, mode = (cap >> 29) & 3, source_a = (cap >> 24) & 1;
    const u32 width = size == 0 ? 128 : 256;
    const bool uses_b = mode != 0;
    u8* bank_write = &out.vram_after_capture[kBankOffset[write_bank]];
    const u32 display = in.line[0][y].w[kLwDispcnt], display_bank = (display >> 18) & 3;
    const u32 offset = ((display >> 16) & 3) == 2 ? 0 : read_offset;
    const u8* bank_read = &out.vram_after_capture[kBankOffset[display_bank]];
    u32 line_b[256] = {};
    if (uses_b)
        for (u32 x = 0; x < width; ++x) {
            if (source_b) line_b[x] = in.mmem[y * 256 + x];
            else {
                const u32 a = (offset + (y * 256 + x) * 2) & 0x1FFFF;
                const u32 va = kBankOffset[display_bank] + a;
                out.vram_pages_read[(va >> 12) >> 6] |= 1ull << ((va >> 12) & 63);
                line_b[x] = bank_read[a] | (bank_read[a + 1] << 8);
            }
        }
    for (u32 x = 0; x < width; ++x) {
        // Source A is the composed graphics screen (alpha always 1) or the 3D engine's image, whose pixels with alpha 0 are captured with alpha 0 (melonDS GPU2D_Soft.cpp
        // DoCapture: "TODO: check what happens when alpha=0").
        const u32 column = column_3d(in, x, y);
        const u32 a6 = mode == 1 ? 0 : source_a ? (column < 256 ? out.render3d[y * 256 + column] : 0) : out.pre_brightness[y * 256 + x];
        const u32 aa = source_a ? ((a6 >> 24) != 0 ? 1 : 0) : 1;
        const u32 ar = chan(a6, 0) >> 1, ag = chan(a6, 1) >> 1, ab = chan(a6, 2) >> 1;
        const u32 b = line_b[x], br = b & 31, bg = (b >> 5) & 31, bb = (b >> 10) & 31, balpha = b >> 15;
        u32 word;
        if (mode == 0) word = (aa << 15) | ar | (ag << 5) | (ab << 10);
        else if (mode == 1) word = b;
        else {
            const u32 r = std::min<u32>(31, (ar * aa * eva + br * balpha * evb + 8) >> 4), g = std::min<u32>(31, (ag * aa * eva + bg * balpha * evb + 8) >> 4),
                      bl = std::min<u32>(31, (ab * aa * eva + bb * balpha * evb + 8) >> 4);
            const u32 alpha = ((aa && eva > 0) || (balpha && evb > 0)) ? 1 : 0;
            word = (alpha << 15) | r | (g << 5) | (bl << 10);
        }
        const u32 w = (write_offset + (y * width + x) * 2) & 0x1FFFF;
        bank_write[w] = static_cast<u8>(word);
        bank_write[w + 1] = static_cast<u8>(word >> 8);
    }
}

}  // namespace

u32 column_3d(const FrameInput& in, u32 x, u32 y) { return (x + in.line[0][y].w[kLwBgOfs]) & 511; }

bool frame_uses_3d(const FrameInput& in) {
    for (u32 y = 0; y < kHeight; ++y) {
        const u32 dispcnt = in.line[0][y].w[kLwDispcnt];
        const u32 mode = display_mode_for(in, 0, y, dispcnt);
        if (!(mode == 1 || in.capture) || (dispcnt & 0x80)) continue;
        const u32 bgmode = dispcnt & 7;
        if (((dispcnt >> 8) & 1) && Engine::bg_type(0, bgmode, 0) != 0 && (Engine::bg_type(0, bgmode, 0) == 5 || (dispcnt & 8))) return true;
    }
    const u32 cap = in.dispcapcnt;
    return in.capture && ((cap >> 24) & 1) && ((cap >> 29) & 3) != 1;
}

std::vector<std::string> frame_problems(const FrameInput& in) {
    std::vector<std::string> out = in.problems;
    auto add = [&](const std::string& text) {
        if (std::find(out.begin(), out.end(), text) == out.end()) out.push_back(text);
    };
    if (!in.vram_data()) add("missing frame VRAM");
    if (!in.mmem.empty() && in.mmem.size() != kWidth * kHeight) add("incomplete main memory display FIFO frame");
    if (in.maps.size() > 256 || in.palette_versions.size() > 256 || in.oam_versions.size() > 256) add("too many frame data versions");
    for (u32 y = 0; y < kHeight; ++y) {
        if (in.map_version[y] >= in.maps.size() || in.palette_version[y] >= in.palette_versions.size() || in.oam_version[y] >= in.oam_versions.size()) {
            add(std::format("line {} uses a missing VRAM map, palette or OAM version", y));
            return out;
        }
    }
    if (in.regs3d.fog_shift > 15) add("invalid 3D fog shift");
    if (in.polygons3d) {
        if (in.polygons3d->size() > gx::kMaxPolygons) add("too many polygons");
        for (const auto& p : *in.polygons3d) {
            if (p.nverts < 3 || p.nverts > std::size(p.v) || p.vtop >= p.nverts || p.vbot >= p.nverts) {
                add("invalid polygon vertex count or index");
                break;
            }
        }
    }
    for (int e = 0; e < 2; ++e) {
        const char name = e == 0 ? 'A' : 'B';
        for (u32 y = 0; y < kHeight; ++y) {
            const u32 dispcnt = in.line[e][y].w[kLwDispcnt];
            const u32 mode = display_mode_for(in, e, y, dispcnt);
            const bool graphics = (mode == 1 || (e == 0 && in.capture)) && !(dispcnt & 0x80);
            const u32 bgmode = dispcnt & 7;
            if (graphics) {
                if (bgmode == 7 || (e == 1 && bgmode == 6)) add(std::format("engine {}: BG mode {} is reserved", name, bgmode));
            }
            if (mode == 2 && !in.map_at(y).lcdc[(dispcnt >> 18) & 3]) add(std::format("engine {}: VRAM display mode reads bank {}, which is not allocated to LCDC", name, "ABCD"[(dispcnt >> 18) & 3]));
            if (mode == 3 && in.mmem.empty()) add(std::format("engine {}: main memory display mode with no FIFO data in the frame (the display FIFO DMA is not implemented)", name));
        }
    }
    if (in.capture) {
        const u32 cap = in.dispcapcnt;
        const u32 write_bank = (cap >> 16) & 3, source_b = (cap >> 25) & 1, mode = (cap >> 29) & 3;
        const u32 height = capture_height(cap);
        for (u32 y = 0; y < height; ++y) {
            const u32 display_bank = (in.line[0][y].w[kLwDispcnt] >> 18) & 3;
            if (!in.map_at(y).lcdc[write_bank]) add(std::format("display capture writes VRAM bank {}, which is not allocated to LCDC", "ABCD"[write_bank]));
            if (mode != 0 && !source_b && !in.map_at(y).lcdc[display_bank]) add(std::format("display capture reads VRAM bank {} (DISPCNT bits 18-19), which is not allocated to LCDC", "ABCD"[display_bank]));
        }
        if (mode != 0 && source_b && in.mmem.empty()) add("display capture from the main memory FIFO with no FIFO data in the frame");
    }
    return out;
}

void render_reference(const FrameInput& in, FrameOutput& out, Trace2D* trace2d, Trace3D* trace3d) {
    if (trace2d) {
        const auto engine = trace2d->engine, x = trace2d->x, y = trace2d->y;
        *trace2d = {};
        trace2d->engine = engine, trace2d->x = x, trace2d->y = y;
    }
    if (trace3d) trace3d->reset();
    out.render3d.clear();
    out.vram_after_capture.clear();
    out.flags = 0;
    std::memset(out.vram_pages_read, 0, sizeof out.vram_pages_read);
    out.sprite_limit_lines[0] = out.sprite_limit_lines[1] = 0;
    out.problems = frame_problems(in);
    for (auto& screen : out.screen) screen.resize(kWidth * kHeight);
    out.pre_brightness.resize(kWidth * kHeight);
    if (!out.problems.empty()) {
        for (auto& screen : out.screen) std::fill(screen.begin(), screen.end(), 0);
        std::fill(out.pre_brightness.begin(), out.pre_brightness.end(), 0);
        return;
    }
    if (frame_uses_3d(in)) {
        static const std::vector<gx::Polygon> kNone;
        render_3d_reference(in.polygons3d ? *in.polygons3d : kNone, in.regs3d, in, out.render3d, out.vram_pages_read, trace3d);
    }
    // Both engines read a line before capture writes it. Later lines see the completed
    // writes, including a bank remapped to BG or OBJ after a short capture.
    const u32 lines = in.capture ? capture_height(in.dispcapcnt) : 0;
    if (in.capture) out.vram_after_capture.assign(in.vram_data(), in.vram_data() + kVramBytes);
    Engine a(in, out, 0, trace2d), b(in, out, 1, trace2d);
    for (u32 y = 0; y < kHeight; ++y) {
        a.line(y, &out.pre_brightness[y * kWidth], &out.screen[in.screen_for(0, y)][y * kWidth]);
        b.line(y, nullptr, &out.screen[in.screen_for(1, y)][y * kWidth]);
        if (y < lines) capture_line(in, out, y);
    }
    for (u32 bit = 1; bit; bit <<= 1)
        if (out.flags & bit) out.problems.push_back(flag_text(bit));
}

}  // namespace ndogs::video
