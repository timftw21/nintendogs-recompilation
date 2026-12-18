// The 3D rendering engine's CPU reference (rasterizer.h). GBATEK (DS 3D Rendering, DS 3D Polygon Attributes, DS 3D Texture Attributes, DS 3D Display Control, DS 3D Final Output)
// states the features and the formulas; the hardware's exact edge walking, interpolation precision and fill rules are not documented there and follow what melonDS 1.1 found against
// hardware (GPU3D_Soft.cpp, read as evidence and re-written here; each function names its melonDS counterpart). Where melonDS says "checkme" the behaviour is a model.

#include "video/rasterizer.h"

#include <algorithm>
#include <cstring>

namespace ndogs::video {

namespace {

using gx::Polygon;
using gx::RenderRegisters;

constexpr s32 kScanlineWidth = 258, kNumScanlines = 194, kBufferSize = kScanlineWidth * kNumScanlines, kFirstPixel = kScanlineWidth + 1;

// ---- the interpolator (melonDS GPU3D_Soft.h Interpolator): the hardware interpolates a perspective-correct factor between 0 and 1 (9 bits along Y, 8 along X) and applies it to
// the attributes linearly; two equal W values with their low bits clear take a purely linear path.
struct Interp {
    s32 x0 = 0, x1 = 0, xdiff = 0, x = 0, shift = 0;
    bool linear = false, wbuffer = false, dir = false;
    s32 xrecip_z = 0, w0n = 0, w0d = 0, w1d = 0;
    u32 yfactor = 0;

    void setup(s32 ax0, s32 ax1, s32 w0, s32 w1, bool wbuf, bool along_y) {
        dir = along_y;
        x0 = ax0, x1 = ax1, xdiff = ax1 - ax0;
        wbuffer = wbuf;
        xrecip_z = xdiff != 0 ? (1 << 22) / xdiff : 0;
        const u32 mask = dir ? 0x7E : 0x7F;
        linear = (w0 == w1) && !(static_cast<u32>(w0) & mask) && !(static_cast<u32>(w1) & mask);
        if (dir) {
            w0n = w0 >> 1;
            w0d = (w0 + ((w0 & ~w1) & 1)) >> 1;
            w1d = w1 >> 1;
            shift = 9;
        } else {
            w0n = w0, w0d = w0, w1d = w1;
            shift = 8;
        }
    }
    void set_x(s32 ax) {
        ax -= x0;
        x = ax;
        if (xdiff != 0 && (!linear || wbuffer)) {
            const u32 num = static_cast<u32>(ax * w0n) << shift;
            const u32 den = static_cast<u32>(ax * w0d) + static_cast<u32>((xdiff - ax) * w1d);
            yfactor = den == 0 ? 0 : num / den;   // a proper division on hardware
        }
    }
    s32 interpolate(s32 y0, s32 y1) const {
        if (xdiff == 0 || y0 == y1) return y0;
        if (!linear) {
            if (y0 < y1) return y0 + static_cast<s32>((static_cast<u32>(y1 - y0) * yfactor) >> shift);
            return y1 + static_cast<s32>((static_cast<u32>(y0 - y1) * ((1u << shift) - yfactor)) >> shift);
        }
        if (y0 < y1) return y0 + static_cast<s32>(static_cast<s64>(y1 - y0) * x / xdiff);
        return y1 + static_cast<s32>(static_cast<s64>(y0 - y1) * (xdiff - x) / xdiff);
    }
    s32 interpolate_z(s32 z0, s32 z1) const {
        if (xdiff == 0 || z0 == z1) return z0;
        if (wbuffer) {   // W-buffering: the perspective-correct approximation
            if (z0 < z1) return z0 + static_cast<s32>((static_cast<s64>(z1 - z0) * yfactor) >> shift);
            return z1 + static_cast<s32>((static_cast<s64>(z0 - z1) * ((1 << shift) - static_cast<s32>(yfactor))) >> shift);
        }
        // Z-buffering: linear (melonDS: "still doesn't quite match hardware")
        s32 base, disp, factor;
        if (z0 < z1) base = z0, disp = z1 - z0, factor = x;
        else base = z1, disp = z0 - z1, factor = xdiff - x;
        if (dir) {
            int sh = 0;
            while (disp > 0x3FF) disp >>= 1, ++sh;
            return base + static_cast<s32>(((static_cast<s64>(disp) * factor * xrecip_z) >> 22) << sh);
        }
        disp >>= 9;
        return base + static_cast<s32>((static_cast<s64>(disp) * factor * xrecip_z) >> 13);
    }
};

// ---- an edge (melonDS GPU3D_Soft.h Slope): 18 fractional bits of slope, the left and right edges' different fill rules, anti-aliasing coverage
struct Slope {
    s32 increment = 0;
    bool negative = false, xmajor = false;
    Interp interp;
    s32 x0 = 0, xmin = 0, xmax = 0, xlen = 0, ylen = 0, dx = 0, y = 0, xcov_incr = 0;
    bool side = false;

    s32 setup_dummy(s32 ax0, bool wbuf) {
        dx = 0, x0 = ax0, xmin = xmax = ax0;
        increment = 0, xmajor = false;
        interp.setup(0, 0, 0, 0, wbuf, true);
        interp.set_x(0);
        xcov_incr = 0;
        return ax0;
    }
    s32 setup(s32 ax0, s32 ax1, s32 y0, s32 y1, s32 w0, s32 w1, s32 ay, bool wbuf) {
        x0 = ax0;
        y = ay;
        if (ax1 > ax0) xmin = ax0, xmax = ax1 - 1, negative = false;
        else if (ax1 < ax0) xmin = ax1, xmax = ax0 - 1, negative = true;
        else xmin = ax0, xmax = xmin, negative = false;
        xlen = xmax + 1 - xmin;
        ylen = y1 - y0;
        // the increment is 1/y multiplied by x, not x/y, on the hardware (melonDS: "still not perfect (see for example x=169 y=33)")
        if (ylen == 0) increment = 0;
        else if (ylen == xlen && xlen != 1) increment = 0x40000;
        else {
            const s32 yrecip = (1 << 18) / ylen;
            increment = (ax1 - ax0) * yrecip;
            if (increment < 0) increment = -increment;
        }
        xmajor = increment > 0x40000;
        if (side) {
            if (xmajor) dx = negative ? (0x20000 + 0x40000) : (increment - 0x20000);
            else if (increment != 0) dx = negative ? 0x40000 : 0;
            else dx = 0;
        } else {
            if (xmajor) dx = negative ? ((increment - 0x20000) + 0x40000) : 0x20000;
            else if (increment != 0) dx = negative ? 0x40000 : 0;
            else dx = 0;
        }
        dx += (ay - y0) * increment;
        const s32 x = xval();
        const int interpoffset = (increment >= 0x40000) && (static_cast<int>(side) ^ static_cast<int>(negative));
        interp.setup(y0 - interpoffset, y1 - interpoffset, w0, w1, wbuf, true);
        interp.set_x(ay);
        if (xmajor) xcov_incr = (ylen << 10) / xlen;
        return x;
    }
    s32 step() {
        dx += increment;
        ++y;
        const s32 x = xval();
        interp.set_x(y);
        return x;
    }
    s32 xval() const {
        s32 ret = negative ? x0 - (dx >> 18) : x0 + (dx >> 18);
        if (ret < xmin) ret = xmin;
        else if (ret > xmax) ret = xmax;
        return ret;
    }
    void edge_params(bool swapped, s32& length, s32& coverage) const {
        if (xmajor) {
            if (!swapped || side) {
                if (static_cast<int>(side) ^ static_cast<int>(negative)) length = (dx >> 18) - ((dx - increment) >> 18);
                else length = ((dx + increment) >> 18) - (dx >> 18);
            }
            s32 startx = dx >> 18;
            if (negative) startx = xlen - startx;
            if (side) startx = startx - length + 1;
            const s32 startcov = (((startx << 10) + 0x1FF) * ylen) / xlen;
            coverage = static_cast<s32>(0x80000000u | (static_cast<u32>(startcov & 0x3FF) << 12) | static_cast<u32>(xcov_incr & 0x3FF));
            if (swapped) length = 1;
        } else {
            length = 1;
            if (increment == 0) {
                coverage = swapped ? 0 : 31;   // vertical edges' coverage is inverted when the edges are swapped
            } else {
                s32 cov = ((dx >> 9) + (increment >> 10)) >> 4;
                if ((cov >> 5) != (dx >> 18)) cov = 31;
                cov &= 0x1F;
                if (swapped) {
                    if (static_cast<int>(side) ^ static_cast<int>(negative)) cov = 0x1F - cov;
                } else {
                    if (!(static_cast<int>(side) ^ static_cast<int>(negative))) cov = 0x1F - cov;
                }
                coverage = cov;
            }
        }
    }
};

struct RPoly {
    u32 index = 0;
    const Polygon* p = nullptr;
    Slope l, r;
    s32 xl = 0, xr = 0;
    u32 curvl = 0, curvr = 0, nextvl = 0, nextvr = 0;
};

class Renderer {
public:
    Renderer(const RenderRegisters& regs, const FrameInput& in) : g_(regs), in_(in), vram_(in.vram_data()) {}
    void render(const std::vector<Polygon>& polys, std::vector<u32>& out);
    const u64* pages_read() const { return pages_read_; }
    void set_trace(Trace3D* t) { trace_ = t; }

private:
    const RenderRegisters& g_;
    const FrameInput& in_;
    const u8* vram_;
    std::vector<u32> color_ = std::vector<u32>(kBufferSize * 2), depth_ = std::vector<u32>(kBufferSize * 2), attr_ = std::vector<u32>(kBufferSize * 2);
    u8 stencil_[512] = {};
    bool prev_is_shadow_mask_ = false;
    Trace3D* trace_ = nullptr;
    mutable u64 pages_read_[3] = {};   // 4 KiB pages of the VRAM array read through tex8, pal16 (and so the clear image)
    std::vector<RPoly> list_;

    // ---- VRAM as the texture units see it: four 128K slots and six 16K palette slots through the frame's page map
    void note_read(u32 at) const { pages_read_[(at >> 12) >> 6] |= 1ull << ((at >> 12) & 63); }
    u8 tex8(u32 addr) const {
        const u32 page = in_.map_at(0).page[kTex][(addr >> 14) & 31];
        if (page == kUnmapped) return 0;
        note_read(page + (addr & 0x3FFF));
        return vram_[page + (addr & 0x3FFF)];
    }
    u16 tex16(u32 addr) const { return static_cast<u16>(tex8(addr) | (tex8(addr + 1) << 8)); }
    u16 pal16(u32 addr) const {
        const u32 page = in_.map_at(0).page[kTexPal][(addr >> 14) & 7];
        if (page == kUnmapped) return 0;
        note_read(page + (addr & 0x3FFF));
        return static_cast<u16>(vram_[page + (addr & 0x3FFF)] | (vram_[page + (addr & 0x3FFF) + 1] << 8));
    }

    void texture_lookup(u32 texparam, u32 texpal, s32 s, s32 t, u16& color, u8& alpha) const;
    u32 render_pixel(const Polygon& poly, u32 vr, u32 vg, u32 vb, s32 s, s32 t) const;
    u32 alpha_blend(u32 src, u32 dst, u32 alpha) const;
    bool plot_translucent(u32 addr, u32 color, s32 z, u32 polyattr, bool shadow);
    void setup_left(RPoly& rp, s32 y) const;
    void setup_right(RPoly& rp, s32 y) const;
    void setup_polygon(RPoly& rp, const Polygon& poly) const;
    void render_polygon_scanline(RPoly& rp, s32 y, bool shadow_mask);
    void scanline_final_pass(s32 y);
    u32 fog_density(u32 addr) const;
    void clear_buffers();
    static bool depth_test(int mode, s32 dstz, s32 z, u32 dstattr);
};

void Renderer::texture_lookup(u32 texparam, u32 texpal, s32 s, s32 t, u16& color, u8& alpha) const {
    u32 vramaddr = (texparam & 0xFFFF) << 3;
    const s32 width = 8 << ((texparam >> 20) & 7), height = 8 << ((texparam >> 23) & 7);
    s >>= 4;
    t >>= 4;
    // wrapping (GBATEK, DS 3D Texture Attributes: repeat and flip per axis; clamp otherwise)
    if (texparam & (1u << 16)) {
        if (texparam & (1u << 18)) s = (s & width) ? (width - 1) - (s & (width - 1)) : (s & (width - 1));
        else s &= width - 1;
    } else {
        s = s < 0 ? 0 : s >= width ? width - 1 : s;
    }
    if (texparam & (1u << 17)) {
        if (texparam & (1u << 19)) t = (t & height) ? (height - 1) - (t & (height - 1)) : (t & (height - 1));
        else t &= height - 1;
    } else {
        t = t < 0 ? 0 : t >= height ? height - 1 : t;
    }
    const u8 alpha0 = (texparam & (1u << 29)) ? 0 : 31;   // colour 0 transparent
    switch ((texparam >> 26) & 7) {
        case 1: {   // A3I5
            vramaddr += t * width + s;
            const u8 px = tex8(vramaddr);
            color = pal16((texpal << 4) + ((px & 0x1F) << 1));
            alpha = static_cast<u8>(((px >> 3) & 0x1C) + (px >> 6));
            break;
        }
        case 2: {   // 4 colours
            vramaddr += (t * width + s) >> 2;
            u8 px = tex8(vramaddr);
            px >>= (s & 3) << 1;
            px &= 3;
            color = pal16((texpal << 3) + (px << 1));
            alpha = px == 0 ? alpha0 : 31;
            break;
        }
        case 3: {   // 16 colours
            vramaddr += (t * width + s) >> 1;
            u8 px = tex8(vramaddr);
            px = (s & 1) ? px >> 4 : px & 0xF;
            color = pal16((texpal << 4) + (px << 1));
            alpha = px == 0 ? alpha0 : 31;
            break;
        }
        case 4: {   // 256 colours
            vramaddr += t * width + s;
            const u8 px = tex8(vramaddr);
            color = pal16((texpal << 4) + (px << 1));
            alpha = px == 0 ? alpha0 : 31;
            break;
        }
        case 5: {   // 4x4 compressed: texels in slot 0 or 2, the palette index data in slot 1 (melonDS: the address wraps after slot 3; slot 1 read as texels gives 0)
            vramaddr += ((t & 0x3FC) * (width >> 2)) + (s & 0x3FC);
            vramaddr += t & 3;
            vramaddr &= 0x7FFFF;
            u32 slot1addr = 0x20000 + ((vramaddr & 0x1FFFC) >> 1);
            if (vramaddr >= 0x40000) slot1addr += 0x10000;
            u8 val;
            if (vramaddr >= 0x20000 && vramaddr < 0x40000) val = 0;
            else val = static_cast<u8>(tex8(vramaddr) >> (2 * (s & 3)));
            const u16 palinfo = tex16(slot1addr);
            const u32 paloffset = (palinfo & 0x3FFF) << 2;
            const u32 base = (texpal << 4) + paloffset;
            const u32 mode = palinfo >> 14;
            auto mix = [&](u32 wa, u32 wb, u32 sh) {   // the 5-bit channels mixed: (a * wa + b * wb) >> sh
                const u16 c0 = pal16(base), c1 = pal16(base + 2);
                const u32 r = ((c0 & 0x1F) * wa + (c1 & 0x1F) * wb) >> sh;
                const u32 g = ((((c0 & 0x3E0) * wa + (c1 & 0x3E0) * wb) >> sh)) & 0x3E0;
                const u32 b = ((((c0 & 0x7C00) * wa + (c1 & 0x7C00) * wb) >> sh)) & 0x7C00;
                return static_cast<u16>(r | g | b);
            };
            switch (val & 3) {
                case 0: color = pal16(base), alpha = 31; break;
                case 1: color = pal16(base + 2), alpha = 31; break;
                case 2:
                    if (mode == 1) color = mix(1, 1, 1);
                    else if (mode == 3) color = mix(5, 3, 3);
                    else color = pal16(base + 4);
                    alpha = 31;
                    break;
                default:
                    if (mode == 2) color = pal16(base + 6), alpha = 31;
                    else if (mode == 3) color = mix(3, 5, 3), alpha = 31;
                    else color = 0, alpha = 0;
                    break;
            }
            break;
        }
        case 6: {   // A5I3
            vramaddr += t * width + s;
            const u8 px = tex8(vramaddr);
            color = pal16((texpal << 4) + ((px & 7) << 1));
            alpha = px >> 3;
            break;
        }
        case 7:   // direct colour
            vramaddr += (t * width + s) << 1;
            color = tex16(vramaddr);
            alpha = (color & 0x8000) ? 31 : 0;
            break;
        default: color = 0, alpha = 31; break;
    }
}

// Pixel shading (GBATEK, DS 3D Texture Blending): modulation, decal, toon and highlight; 6-bit colour, 5-bit alpha (melonDS GPU3D_Soft.cpp RenderPixel).
u32 Renderer::render_pixel(const Polygon& poly, u32 vr, u32 vg, u32 vb, s32 s, s32 t) const {
    u32 r, g, b, a;
    const u32 blendmode = (poly.attr >> 4) & 3, polyalpha = (poly.attr >> 16) & 0x1F;
    const bool wireframe = polyalpha == 0;
    if (blendmode == 2) {
        if (g_.dispcnt & 2) {   // highlight: every vertex colour component becomes the red one, the toon colour is added at the end
            vg = vr, vb = vr;
        } else {                // toon: the vertex colour is replaced by the toon table's
            const u16 tc = g_.toon[vr >> 1];
            vr = (tc << 1) & 0x3E; if (vr) ++vr;
            vg = (tc >> 4) & 0x3E; if (vg) ++vg;
            vb = (tc >> 9) & 0x3E; if (vb) ++vb;
        }
    }
    if ((g_.dispcnt & 1) && ((poly.texparam >> 26) & 7) != 0) {
        u16 tcolor;
        u8 talpha;
        texture_lookup(poly.texparam, poly.texpal, s, t, tcolor, talpha);
        u32 tr = (tcolor << 1) & 0x3E; if (tr) ++tr;
        u32 tg = (tcolor >> 4) & 0x3E; if (tg) ++tg;
        u32 tb = (tcolor >> 9) & 0x3E; if (tb) ++tb;
        if (blendmode & 1) {   // decal
            if (talpha == 0) r = vr, g = vg, b = vb;
            else if (talpha == 31) r = tr, g = tg, b = tb;
            else {
                r = ((tr * talpha) + (vr * (31 - talpha))) >> 5;
                g = ((tg * talpha) + (vg * (31 - talpha))) >> 5;
                b = ((tb * talpha) + (vb * (31 - talpha))) >> 5;
            }
            a = polyalpha;
        } else {               // modulation
            r = ((tr + 1) * (vr + 1) - 1) >> 6;
            g = ((tg + 1) * (vg + 1) - 1) >> 6;
            b = ((tb + 1) * (vb + 1) - 1) >> 6;
            a = ((talpha + 1) * (polyalpha + 1) - 1) >> 5;
        }
    } else {
        r = vr, g = vg, b = vb, a = polyalpha;
    }
    if (blendmode == 2 && (g_.dispcnt & 2)) {
        const u16 tc = g_.toon[vr >> 1];
        u32 tr = (tc << 1) & 0x3E; if (tr) ++tr;
        u32 tg = (tc >> 4) & 0x3E; if (tg) ++tg;
        u32 tb = (tc >> 9) & 0x3E; if (tb) ++tb;
        r = std::min<u32>(63, r + tr), g = std::min<u32>(63, g + tg), b = std::min<u32>(63, b + tb);
    }
    if (wireframe) a = 31;   // melonDS: "checkme: can wireframe polygons use texture alpha?"
    return r | (g << 8) | (b << 16) | (a << 24);
}

u32 Renderer::alpha_blend(u32 src, u32 dst, u32 alpha) const {
    u32 dsta = dst >> 24;
    if (dsta == 0) return src;
    u32 sr = src & 0x3F, sg = (src >> 8) & 0x3F, sb = (src >> 16) & 0x3F;
    if (g_.dispcnt & (1u << 3)) {
        const u32 dr = dst & 0x3F, dg = (dst >> 8) & 0x3F, db = (dst >> 16) & 0x3F;
        ++alpha;
        sr = ((sr * alpha) + (dr * (32 - alpha))) >> 5;
        sg = ((sg * alpha) + (dg * (32 - alpha))) >> 5;
        sb = ((sb * alpha) + (db * (32 - alpha))) >> 5;
        --alpha;
    }
    if (alpha > dsta) dsta = alpha;
    return sr | (sg << 8) | (sb << 16) | (dsta << 24);
}

// Depth tests (melonDS: "less or equal instead of less than when drawing a front-facing pixel over an opaque back-facing one, and when drawing wireframe edges under certain conditions"):
// mode 0 less-than, 1 less-than for front-facing, 2 equal within a range (Z-buffer +-0x200), 3 equal (W-buffer +-0xFF)
bool Renderer::depth_test(int mode, s32 dstz, s32 z, u32 dstattr) {
    switch (mode) {
        case 2: return static_cast<u32>(dstz - z + 0x200) <= 0x400;
        case 3: return static_cast<u32>(dstz - z + 0xFF) <= 0x1FE;
        case 1:
            if ((dstattr & 0x00400010) == 0x00000010) return z <= dstz;   // opaque, back facing
            return z < dstz;
        default: return z < dstz;
    }
}

bool Renderer::plot_translucent(u32 addr, u32 color, s32 z, u32 polyattr, bool shadow) {
    const u32 dstattr = attr_[addr];
    u32 attr = (polyattr & 0xE0F0) | ((polyattr >> 8) & 0xFF0000) | (1u << 22) | (dstattr & 0xFF001F0F);
    if (shadow) {   // shadows also check the opaque pixel's polygon ID
        if (dstattr & (1u << 22)) {
            if ((dstattr & 0x007F0000) == (attr & 0x007F0000)) return false;
        } else {
            if ((dstattr & 0x3F000000) == (polyattr & 0x3F000000)) return false;
        }
    } else {
        if ((dstattr & 0x007F0000) == (attr & 0x007F0000)) return false;   // translucent pixels of one polygon ID do not blend over each other
    }
    if (!(dstattr & (1u << 15))) attr &= ~(1u << 15);   // fog flag
    color = alpha_blend(color, color_[addr], color >> 24);
    if (z != -1) depth_[addr] = static_cast<u32>(z);
    color_[addr] = color;
    attr_[addr] = attr;
    return true;
}

void Renderer::setup_left(RPoly& rp, s32 y) const {
    const Polygon& p = *rp.p;
    while (y >= p.v[rp.nextvl].y && rp.curvl != p.vbot) {
        rp.curvl = rp.nextvl;
        if (p.facing_view) {
            rp.nextvl = rp.curvl + 1;
            if (rp.nextvl >= p.nverts) rp.nextvl = 0;
        } else {
            rp.nextvl = rp.curvl - 1;
            if (static_cast<s32>(rp.nextvl) < 0) rp.nextvl = p.nverts - 1;
        }
    }
    rp.l.side = false;
    rp.xl = rp.l.setup(p.v[rp.curvl].x, p.v[rp.nextvl].x, p.v[rp.curvl].y, p.v[rp.nextvl].y, p.v[rp.curvl].w, p.v[rp.nextvl].w, y, p.wbuffer);
}

void Renderer::setup_right(RPoly& rp, s32 y) const {
    const Polygon& p = *rp.p;
    while (y >= p.v[rp.nextvr].y && rp.curvr != p.vbot) {
        rp.curvr = rp.nextvr;
        if (p.facing_view) {
            rp.nextvr = rp.curvr - 1;
            if (static_cast<s32>(rp.nextvr) < 0) rp.nextvr = p.nverts - 1;
        } else {
            rp.nextvr = rp.curvr + 1;
            if (rp.nextvr >= p.nverts) rp.nextvr = 0;
        }
    }
    rp.r.side = true;
    rp.xr = rp.r.setup(p.v[rp.curvr].x, p.v[rp.nextvr].x, p.v[rp.curvr].y, p.v[rp.nextvr].y, p.v[rp.curvr].w, p.v[rp.nextvr].w, y, p.wbuffer);
}

void Renderer::setup_polygon(RPoly& rp, const Polygon& p) const {
    const u32 nverts = p.nverts;
    u32 vtop = p.vtop, vbot = p.vbot;
    rp.p = &p;
    rp.curvl = rp.curvr = vtop;
    if (p.facing_view) {
        rp.nextvl = rp.curvl + 1;
        if (rp.nextvl >= nverts) rp.nextvl = 0;
        rp.nextvr = rp.curvr - 1;
        if (static_cast<s32>(rp.nextvr) < 0) rp.nextvr = nverts - 1;
    } else {
        rp.nextvl = rp.curvl - 1;
        if (static_cast<s32>(rp.nextvl) < 0) rp.nextvl = nverts - 1;
        rp.nextvr = rp.curvr + 1;
        if (rp.nextvr >= nverts) rp.nextvr = 0;
    }
    rp.l.side = false, rp.r.side = true;
    if (p.ybot == p.ytop) {   // a horizontal polygon: the leftmost and rightmost vertices are the span
        vtop = vbot = 0;
        u32 i = 1;
        if (p.v[i].x < p.v[vtop].x) vtop = i;
        if (p.v[i].x > p.v[vbot].x) vbot = i;
        i = nverts - 1;
        if (p.v[i].x < p.v[vtop].x) vtop = i;
        if (p.v[i].x > p.v[vbot].x) vbot = i;
        rp.curvl = rp.nextvl = vtop;
        rp.curvr = rp.nextvr = vbot;
        rp.xl = rp.l.setup_dummy(p.v[rp.curvl].x, p.wbuffer);
        rp.xr = rp.r.setup_dummy(p.v[rp.curvr].x, p.wbuffer);
    } else {
        setup_left(rp, p.ytop);
        setup_right(rp, p.ytop);
    }
}

// One scanline of one polygon (melonDS RenderPolygonScanline and RenderShadowMaskScanline, which differ only in what they do with a covered pixel: a shadow mask sets stencil bits
// where the depth test fails and draws nothing).
void Renderer::render_polygon_scanline(RPoly& rp, s32 y, bool shadow_mask) {
    const Polygon& poly = *rp.p;
    u32 polyattr = poly.attr & 0x3F008000;
    if (!poly.facing_view) polyattr |= 1u << 4;
    u32 polyalpha = (poly.attr >> 16) & 0x1F;
    const bool wireframe = polyalpha == 0;
    int dtmode;
    if (poly.attr & (1u << 14)) dtmode = poly.wbuffer ? 3 : 2;
    else if (poly.facing_view) dtmode = 1;
    else dtmode = 0;
    if (shadow_mask) {
        if (!prev_is_shadow_mask_) std::memset(&stencil_[256 * (y & 1)], 0, 256);
        prev_is_shadow_mask_ = true;
    } else {
        prev_is_shadow_mask_ = false;
    }
    if (poly.ytop != poly.ybot) {
        if (y >= poly.v[rp.nextvl].y && rp.curvl != poly.vbot) setup_left(rp, y);
        if (y >= poly.v[rp.nextvr].y && rp.curvr != poly.vbot) setup_right(rp, y);
    }
    const gx::PolyVertex *vlcur, *vlnext, *vrcur, *vrnext;
    u32 ilcur, ilnext, ircur, irnext;
    s32 xstart = rp.xl, xend = rp.xr;
    s32 wl = rp.l.interp.interpolate(poly.v[rp.curvl].w, poly.v[rp.nextvl].w), wr = rp.r.interp.interpolate(poly.v[rp.curvr].w, poly.v[rp.nextvr].w);
    s32 zl = rp.l.interp.interpolate_z(poly.v[rp.curvl].z, poly.v[rp.nextvl].z), zr = rp.r.interp.interpolate_z(poly.v[rp.curvr].z, poly.v[rp.nextvr].z);
    // right vertical edges are pushed one pixel left as long as the left edge has a slope or the span is not zero wide, and it is not at the screen's left edge
    if (rp.r.increment == 0 && (rp.l.increment != 0 || xstart != xend) && xend != 0) --xend;
    const Interp *interp_start, *interp_end;
    bool l_fill, r_fill;
    s32 l_len = 0, r_len = 0, l_cov = 0, r_cov = 0;
    const bool always_fill = (g_.dispcnt & ((1u << 4) | (1u << 5))) || ((polyalpha < 31) && (g_.dispcnt & (1u << 3))) || wireframe;
    if (xstart > xend) {   // the edges are swapped: render backwards. The hardware's edge length is broken then, X-major edges fill wrong and the anti-aliasing looks buggy.
        ilcur = rp.curvr, ilnext = rp.nextvr, ircur = rp.curvl, irnext = rp.nextvl;
        interp_start = &rp.r.interp, interp_end = &rp.l.interp;
        rp.r.edge_params(true, l_len, l_cov);
        rp.l.edge_params(true, r_len, r_cov);
        std::swap(xstart, xend), std::swap(wl, wr), std::swap(zl, zr);
        if (always_fill) {
            l_fill = r_fill = true;
        } else {
            vlnext = &poly.v[ilnext], vrnext = &poly.v[irnext];
            l_fill = (rp.r.negative || !rp.r.xmajor) || ((y == poly.ybot - 1) && rp.r.xmajor && (vlnext->x != vrnext->x));
            r_fill = (!rp.l.negative && rp.l.xmajor) || (!(rp.l.negative && rp.l.xmajor) && rp.r.increment == 0) || ((y == poly.ybot - 1) && rp.l.xmajor && (vlnext->x != vrnext->x));
        }
    } else {
        ilcur = rp.curvl, ilnext = rp.nextvl, ircur = rp.curvr, irnext = rp.nextvr;
        interp_start = &rp.l.interp, interp_end = &rp.r.interp;
        rp.l.edge_params(false, l_len, l_cov);
        rp.r.edge_params(false, r_len, r_cov);
        if (always_fill) {
            l_fill = r_fill = true;
        } else {
            vlnext = &poly.v[ilnext], vrnext = &poly.v[irnext];
            l_fill = ((rp.l.negative || !rp.l.xmajor) || ((y == poly.ybot - 1) && rp.l.xmajor && (vlnext->x != vrnext->x))) || ((rp.l.increment == rp.r.increment) && (xstart + l_len == xend + 1));
            r_fill = (!rp.r.negative && rp.r.xmajor) || (rp.r.increment == 0) || ((y == poly.ybot - 1) && rp.r.xmajor && (vlnext->x != vrnext->x));
        }
    }
    vlcur = &poly.v[ilcur], vlnext = &poly.v[ilnext], vrcur = &poly.v[ircur], vrnext = &poly.v[irnext];
    // attributes along Y (a shadow mask needs none: its pixels all have the same alpha and it draws nothing; alpha test early)
    if (shadow_mask) {
        if (wireframe) polyalpha = 31;
        if (polyalpha <= g_.alpha_ref) {
            rp.xl = rp.l.step(), rp.xr = rp.r.step();
            return;
        }
    }
    s32 rl = 0, gl = 0, bl = 0, sl = 0, tl = 0, rr = 0, gr = 0, br = 0, sr = 0, tr = 0;
    if (!shadow_mask) {
        rl = interp_start->interpolate(vlcur->r, vlnext->r), gl = interp_start->interpolate(vlcur->g, vlnext->g), bl = interp_start->interpolate(vlcur->b, vlnext->b);
        sl = interp_start->interpolate(vlcur->s, vlnext->s), tl = interp_start->interpolate(vlcur->t, vlnext->t);
        rr = interp_end->interpolate(vrcur->r, vrnext->r), gr = interp_end->interpolate(vrcur->g, vrnext->g), br = interp_end->interpolate(vrcur->b, vrnext->b);
        sr = interp_end->interpolate(vrcur->s, vrnext->s), tr = interp_end->interpolate(vrcur->t, vrnext->t);
    }
    int yedge = 0;
    if (y == poly.ytop) yedge = 4;
    else if (y == poly.ybot - 1) yedge = 8;
    Interp interp_x;
    interp_x.setup(xstart, xend + 1, wl, wr, poly.wbuffer, false);
    s32 x = xstart;
    if (x < 0) x = 0;
    s32 xcov = 0;

    // One pixel: the shared part of the three spans (left edge, inside, right edge).
    const bool traced_line = trace_ && trace_->y == y;
    auto pixel = [&](s32 px, int edge, bool left_edge_span, bool right_edge_span) {
        u32 addr = kFirstPixel + y * kScanlineWidth + px;
        u32 dstattr = attr_[addr];
        // The traced pixel: what this polygon does to it, recorded at each decision.
        const bool traced = traced_line && trace_->x == px;
        auto note = [&](const char* what, s32 z, s32 dst_z) {
            if (!traced) return;
            Trace3DEvent e;
            e.polygon = rp.index, e.what = what, e.attr = poly.attr, e.texparam = poly.texparam, e.texpal = poly.texpal, e.z = z, e.dst_z = dst_z;
            trace_->events.push_back(e);
        };
        if (shadow_mask) {
            interp_x.set_x(px);
            const s32 z = interp_x.interpolate_z(zl, zr);
            note("shadow mask: sets the stencil where the depth test fails", z, static_cast<s32>(depth_[addr]));
            if (!depth_test(dtmode, static_cast<s32>(depth_[addr]), z, dstattr)) stencil_[256 * (y & 1) + px] = 1;
            if (dstattr & 0xF) {
                addr += kBufferSize;
                if (!depth_test(dtmode, static_cast<s32>(depth_[addr]), z, attr_[addr])) stencil_[256 * (y & 1) + px] |= 2;
            }
            return;
        }
        if (poly.is_shadow) {   // shadows draw only where the mask's stencil says (melonDS: bit 0 the top pixel failed, bit 1 the lower pixel failed)
            const u8 st = stencil_[256 * (y & 1) + px];
            if (!st) {
                note("shadow polygon: the stencil is clear here, nothing drawn", 0, 0);
                return;
            }
            if (!(st & 1)) addr += kBufferSize;
            if (!(st & 2)) dstattr &= ~0xFu;
        }
        interp_x.set_x(px);
        s32 z = interp_x.interpolate_z(zl, zr);
        // if the depth test against the topmost pixel fails, test against the pixel underneath
        if (!depth_test(dtmode, static_cast<s32>(depth_[addr]), z, dstattr)) {
            if (!(dstattr & 0xF) || addr >= static_cast<u32>(kBufferSize)) {
                note("depth test failed against the nearer pixel", z, static_cast<s32>(depth_[addr]));
                return;
            }
            addr += kBufferSize;
            dstattr = attr_[addr];
            if (!depth_test(dtmode, static_cast<s32>(depth_[addr]), z, dstattr)) {
                note("depth test failed against the nearer pixel and the one under it (edge pixel)", z, static_cast<s32>(depth_[addr]));
                return;
            }
        }
        const u32 vr = interp_x.interpolate(rl, rr), vg = interp_x.interpolate(gl, gr), vb = interp_x.interpolate(bl, br);
        const s32 s = static_cast<s16>(interp_x.interpolate(sl, sr)), t = static_cast<s16>(interp_x.interpolate(tl, tr));
        const u32 color = render_pixel(poly, vr >> 3, vg >> 3, vb >> 3, s, t);
        const u32 alpha = color >> 24;
        if (traced) {
            Trace3DEvent e;
            e.polygon = rp.index, e.attr = poly.attr, e.texparam = poly.texparam, e.texpal = poly.texpal, e.z = z, e.dst_z = static_cast<s32>(depth_[addr]);
            e.vr = vr >> 3, e.vg = vg >> 3, e.vb = vb >> 3, e.s = s, e.t = t, e.colour = color & 0xFFFFFF, e.alpha = alpha;
            if (((poly.texparam >> 26) & 7) != 0 && (g_.dispcnt & 1)) {
                u16 tc = 0;
                u8 ta = 0;
                texture_lookup(poly.texparam, poly.texpal, s, t, tc, ta);
                e.texel = tc, e.texel_alpha = ta;
            }
            e.what = alpha <= g_.alpha_ref ? "passed the depth test; discarded by the alpha test" : (alpha == 31 ? "drawn: opaque, replaces the pixel" : "drew a translucent pixel");
            trace_->events.push_back(e);
        }
        if (alpha <= g_.alpha_ref) return;   // alpha test
        if (alpha == 31) {
            u32 attr = polyattr | edge;
            if (left_edge_span) {
                if (g_.dispcnt & (1u << 4)) {   // anti-aliasing: all edges are drawn; coverage from the edge
                    s32 cov = l_cov;
                    if (cov & (1 << 31)) {
                        cov = xcov >> 5;
                        if (cov > 31) cov = 31;
                        xcov += l_cov & 0x3FF;
                    }
                    attr |= static_cast<u32>(cov) << 8;
                    if (addr < static_cast<u32>(kBufferSize)) {   // push the old pixel down
                        color_[addr + kBufferSize] = color_[addr], depth_[addr + kBufferSize] = depth_[addr], attr_[addr + kBufferSize] = attr_[addr];
                    }
                }
            } else if (right_edge_span) {
                if (g_.dispcnt & (1u << 4)) {
                    s32 cov = r_cov;
                    if (cov & (1 << 31)) {
                        cov = 0x1F - (xcov >> 5);
                        if (cov < 0) cov = 0;
                        xcov += r_cov & 0x3FF;
                    }
                    attr |= static_cast<u32>(cov) << 8;
                    if (addr < static_cast<u32>(kBufferSize)) {
                        color_[addr + kBufferSize] = color_[addr], depth_[addr + kBufferSize] = depth_[addr], attr_[addr + kBufferSize] = attr_[addr];
                    }
                }
            } else if ((g_.dispcnt & (1u << 4)) && (attr & 0xF)) {   // inside: only the top and bottom edge rows carry coverage, set to full to avoid black lines
                attr |= 0x1Fu << 8;
                if (addr < static_cast<u32>(kBufferSize)) {
                    color_[addr + kBufferSize] = color_[addr], depth_[addr + kBufferSize] = depth_[addr], attr_[addr + kBufferSize] = attr_[addr];
                }
            }
            depth_[addr] = static_cast<u32>(z);
            color_[addr] = color;
            attr_[addr] = attr;
        } else {
            if (!(poly.attr & (1u << 11))) z = -1;
            const bool drawn = plot_translucent(addr, color, z, polyattr, poly.is_shadow);
            const bool under = (dstattr & 0xF) && addr < static_cast<u32>(kBufferSize) && plot_translucent(addr + kBufferSize, color, z, polyattr, poly.is_shadow);
            if (traced && !drawn) trace_->events.back().what = under ? "drawn only under the edge pixel" : "discarded because the polygon ID matches";
        }
    };

    // part 1: the left edge
    s32 xlimit = xstart + l_len;
    if (xlimit > xend + 1) xlimit = xend + 1;
    if (xlimit > 256) xlimit = 256;
    if (l_cov & (1 << 31)) {
        xcov = (l_cov >> 12) & 0x3FF;
        if (xcov == 0x3FF) xcov = 0;
    }
    if (!l_fill) x = std::max(x, xlimit);
    else
        for (; x < xlimit; ++x) pixel(x, yedge | 1, true, false);
    // part 2: the inside (a wireframe polygon draws only its top and bottom rows here)
    xlimit = xend - r_len + 1;
    if (xlimit > xend + 1) xlimit = xend + 1;
    if (xlimit > 256) xlimit = 256;
    if (wireframe && !yedge) x = std::max(x, xlimit);
    else
        for (; x < xlimit; ++x) pixel(x, yedge, false, false);
    // part 3: the right edge
    xlimit = xend + 1;
    if (xlimit > 256) xlimit = 256;
    if (r_cov & (1 << 31)) {
        xcov = (r_cov >> 12) & 0x3FF;
        if (xcov == 0x3FF) xcov = 0;
    }
    if (r_fill)
        for (; x < xlimit; ++x) pixel(x, yedge | 2, false, true);
    rp.xl = rp.l.step();
    rp.xr = rp.r.step();
}

// ---- the final pass (melonDS ScanlineFinalPass, CalculateFogDensity): edge marking, fog and anti-aliasing, in that order
u32 Renderer::fog_density(u32 addr) const {
    u32 z = depth_[addr], id, frac;
    if (z < g_.fog_offset) {
        id = 0, frac = 0;
    } else {
        z -= g_.fog_offset;
        z = (z >> 2) << g_.fog_shift;   // may overflow 32 bits with a large shift, which makes fog "wrap around" on hardware
        id = z >> 17;
        if (id >= 32) id = 32, frac = 0;
        else frac = z & 0x1FFFF;
    }
    u32 density = ((static_cast<u32>(g_.fog_density[id]) * (0x20000 - frac)) + (static_cast<u32>(g_.fog_density[id + 1]) * frac)) >> 17;
    if (density >= 127) density = 128;
    return density;
}

void Renderer::scanline_final_pass(s32 y) {
    if (g_.dispcnt & (1u << 5)) {   // edge marking: only the topmost pixels, against their four neighbours' opaque polygon IDs
        for (s32 x = 0; x < 256; ++x) {
            const u32 addr = kFirstPixel + y * kScanlineWidth + x;
            const u32 attr = attr_[addr];
            if (!(attr & 0xF)) continue;
            const u32 polyid = attr >> 24, z = depth_[addr];
            if (((polyid != (attr_[addr - 1] >> 24)) && (z < depth_[addr - 1])) || ((polyid != (attr_[addr + 1] >> 24)) && (z < depth_[addr + 1])) ||
                ((polyid != (attr_[addr - kScanlineWidth] >> 24)) && (z < depth_[addr - kScanlineWidth])) || ((polyid != (attr_[addr + kScanlineWidth] >> 24)) && (z < depth_[addr + kScanlineWidth]))) {
                const u16 ec = g_.edge[polyid >> 3];
                u32 er = (ec << 1) & 0x3E; if (er) ++er;
                u32 eg = (ec >> 4) & 0x3E; if (eg) ++eg;
                u32 eb = (ec >> 9) & 0x3E; if (eb) ++eb;
                color_[addr] = er | (eg << 8) | (eb << 16) | (color_[addr] & 0xFF000000);
                attr_[addr] = (attr_[addr] & 0xFFFFE0FF) | 0x00001000;   // breaks the anti-aliasing coverage (checkme)
            }
        }
    }
    if (g_.dispcnt & (1u << 7)) {   // fog, on the topmost two pixels (anti-aliasing needs the second)
        const bool fogcolor = !(g_.dispcnt & (1u << 6));
        u32 fr = (g_.fog_color << 1) & 0x3E; if (fr) ++fr;
        u32 fg = (g_.fog_color >> 4) & 0x3E; if (fg) ++fg;
        u32 fb = (g_.fog_color >> 9) & 0x3E; if (fb) ++fb;
        const u32 fa = (g_.fog_color >> 16) & 0x1F;
        auto apply = [&](u32 addr) {
            const u32 density = fog_density(addr), src = color_[addr];
            u32 sr = src & 0x3F, sg = (src >> 8) & 0x3F, sb = (src >> 16) & 0x3F, sa = (src >> 24) & 0x1F;
            if (fogcolor) {
                sr = ((fr * density) + (sr * (128 - density))) >> 7;
                sg = ((fg * density) + (sg * (128 - density))) >> 7;
                sb = ((fb * density) + (sb * (128 - density))) >> 7;
            }
            sa = ((fa * density) + (sa * (128 - density))) >> 7;
            color_[addr] = sr | (sg << 8) | (sb << 16) | (sa << 24);
        };
        for (s32 x = 0; x < 256; ++x) {
            u32 addr = kFirstPixel + y * kScanlineWidth + x;
            const u32 attr = attr_[addr];
            if (attr & (1u << 15)) apply(addr);
            if (!(attr & 0xF)) continue;
            addr += kBufferSize;
            if (!(attr_[addr] & (1u << 15))) continue;
            apply(addr);
        }
    }
    if (g_.dispcnt & (1u << 4)) {   // anti-aliasing: flagged edge pixels are blended with the pixel underneath by their coverage
        for (s32 x = 0; x < 256; ++x) {
            const u32 addr = kFirstPixel + y * kScanlineWidth + x;
            const u32 attr = attr_[addr];
            if (!(attr & 0xF)) continue;
            u32 coverage = (attr >> 8) & 0x1F;
            if (coverage == 0x1F) continue;
            if (coverage == 0) {
                color_[addr] = color_[addr + kBufferSize];
                continue;
            }
            const u32 top = color_[addr], bot = color_[addr + kBufferSize];
            u32 tr = top & 0x3F, tg = (top >> 8) & 0x3F, tb = (top >> 16) & 0x3F, ta = (top >> 24) & 0x1F;
            const u32 br = bot & 0x3F, bg = (bot >> 8) & 0x3F, bb = (bot >> 16) & 0x3F, ba = (bot >> 24) & 0x1F;
            ++coverage;
            if (ba > 0) {   // colour only blends when the pixel below is not fully transparent
                tr = ((tr * coverage) + (br * (32 - coverage))) >> 5;
                tg = ((tg * coverage) + (bg * (32 - coverage))) >> 5;
                tb = ((tb * coverage) + (bb * (32 - coverage))) >> 5;
            }
            ta = ((ta * coverage) + (ba * (32 - coverage))) >> 5;
            color_[addr] = tr | (tg << 8) | (tb << 16) | (ta << 24);
        }
    }
}

// The clear plane (melonDS ClearBuffers; GBATEK, DS 3D Display Control: clear colour, alpha, depth, polygon ID, fog flag; or the clear image from texture slots 2 and 3)
void Renderer::clear_buffers() {
    const u32 clearz = ((g_.clear2 & 0x7FFF) * 0x200) + 0x1FF;
    u32 polyid = g_.clear1 & 0x3F000000;
    auto border = [&](s32 a) { color_[a] = 0, depth_[a] = clearz, attr_[a] = polyid; };
    for (s32 x = 0; x < kScanlineWidth; ++x) border(x);
    for (s32 x = kScanlineWidth; x < kScanlineWidth * 193; x += kScanlineWidth) border(x), border(x + 257);
    for (s32 x = kScanlineWidth * 193; x < kScanlineWidth * 194; ++x) border(x);
    if (g_.dispcnt & (1u << 14)) {
        u8 xoff = static_cast<u8>((g_.clear2 >> 16) & 0xFF), yoff = static_cast<u8>((g_.clear2 >> 24) & 0xFF);
        for (s32 y = 0; y < kScanlineWidth * 192; y += kScanlineWidth) {
            for (s32 x = 0; x < 256; ++x) {
                const u16 v2 = tex16(0x40000 + (yoff << 9) + (xoff << 1)), v3 = tex16(0x60000 + (yoff << 9) + (xoff << 1));
                u32 r = (v2 << 1) & 0x3E; if (r) ++r;
                u32 g = (v2 >> 4) & 0x3E; if (g) ++g;
                u32 b = (v2 >> 9) & 0x3E; if (b) ++b;
                const u32 a = (v2 & 0x8000) ? 0x1F000000 : 0;
                const u32 addr = kFirstPixel + y + x;
                color_[addr] = r | (g << 8) | (b << 16) | a;
                depth_[addr] = ((v3 & 0x7FFF) * 0x200) + 0x1FF;
                attr_[addr] = polyid | (v3 & 0x8000);
                ++xoff;
            }
            ++yoff;
        }
    } else {
        u32 r = (g_.clear1 << 1) & 0x3E; if (r) ++r;
        u32 g = (g_.clear1 >> 4) & 0x3E; if (g) ++g;
        u32 b = (g_.clear1 >> 9) & 0x3E; if (b) ++b;
        const u32 a = (g_.clear1 >> 16) & 0x1F;
        const u32 color = r | (g << 8) | (b << 16) | (a << 24);
        polyid |= g_.clear1 & 0x8000;
        for (s32 y = 0; y < kScanlineWidth * 192; y += kScanlineWidth)
            for (s32 x = 0; x < 256; ++x) {
                const u32 addr = kFirstPixel + y + x;
                color_[addr] = color, depth_[addr] = clearz, attr_[addr] = polyid;
            }
    }
}

void Renderer::render(const std::vector<Polygon>& polys, std::vector<u32>& out) {
    clear_buffers();
    list_.clear();
    list_.reserve(polys.size());
    for (const Polygon& p : polys) {
        if (p.degenerate) continue;
        list_.emplace_back();
        list_.back().index = static_cast<u32>(&p - polys.data());
        setup_polygon(list_.back(), p);
    }
    auto scanline = [&](s32 y) {
        // Each scanline starts with a clear stencil row and no shadow mask behind it (the GPU rasteriser renders scanlines independently; melonDS carries both across scanlines).
        std::memset(&stencil_[256 * (y & 1)], 0, 256);
        prev_is_shadow_mask_ = false;
        for (RPoly& rp : list_) {
            const Polygon& p = *rp.p;
            if (y >= p.ytop && (y < p.ybot || (y == p.ytop && p.ybot == p.ytop))) render_polygon_scanline(rp, y, p.is_shadow_mask);
        }
    };
    scanline(0);
    for (s32 y = 1; y < 192; ++y) {
        scanline(y);
        scanline_final_pass(y - 1);
    }
    scanline_final_pass(191);
    out.resize(256 * 192);
    for (s32 y = 0; y < 192; ++y)
        for (s32 x = 0; x < 256; ++x) out[y * 256 + x] = color_[kFirstPixel + y * kScanlineWidth + x];
    if (trace_ && trace_->x >= 0 && trace_->x < 256 && trace_->y >= 0 && trace_->y < 192) {
        trace_->recorded = true;
        trace_->final_pixel = out[trace_->y * 256 + trace_->x];
    }
}

}  // namespace

void render_3d_reference(const std::vector<gx::Polygon>& polygons, const gx::RenderRegisters& regs, const FrameInput& in, std::vector<u32>& out, u64* pages_read, Trace3D* trace) {
    Renderer r(regs, in);
    if (trace) trace->reset();
    r.set_trace(trace);
    r.render(polygons, out);
    if (pages_read)
        for (int i = 0; i < 3; ++i) pages_read[i] |= r.pages_read()[i];
}

ShadowCarry shadow_stencil_carry(const std::vector<gx::Polygon>& polygons) {
    ShadowCarry c;
    for (const gx::Polygon& p : polygons)
        if (!p.degenerate && (p.is_shadow || p.is_shadow_mask)) ++c.polygons;
    if (!c.polygons) return c;
    bool flag = false;   // melonDS's PrevIsShadowMask: set by every shadow mask scanline drawn, cleared by every other polygon's
    for (s32 y = 0; y < 192; ++y) {
        bool mask_seen = false, carried = false, stale = false;
        for (const gx::Polygon& p : polygons) {
            if (p.degenerate || !(y >= p.ytop && (y < p.ybot || (y == p.ytop && p.ybot == p.ytop)))) continue;
            if (p.is_shadow_mask) {
                if (!mask_seen && flag) carried = true;
                mask_seen = true;
                flag = true;
            } else {
                flag = false;
                if (p.is_shadow && !mask_seen) stale = true;
            }
        }
        if (carried || stale) {
            if (c.first_line < 0) c.first_line = y;
            c.lines_with_carried_mask += carried, c.lines_reading_stale_row += stale;
        }
    }
    return c;
}

}  // namespace ndogs::video
