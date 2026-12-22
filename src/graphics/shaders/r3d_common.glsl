// The 3D rendering engine on the GPU: what the three passes share. A function-for-function port of the CPU reference (src/video/rasterizer_reference.cpp, which cites GBATEK and melonDS
// for each rule); the two must agree bit for bit at SCALE 1. Needs ppu_common.glsl first (VRAM, page maps) and GL_ARB_gpu_shader_int64.
//
// SCALE (a specialisation constant, 1 to 4) is the internal resolution enhancement: the passes draw a 256*SCALE x 192*SCALE image from the polygons' sub-pixel positions
// (graphics/ppu_gpu.cpp pack_polygon). At SCALE 1 every rule is the hardware's; above it the same rules run on the finer grid, with 64-bit arithmetic and a finer perspective factor for its longer spans.

layout(constant_id = 0) const int SCALE = 1;

layout(set = 0, binding = 9, std430) buffer R3dColorBuf { uint r3dColor[]; };
layout(set = 0, binding = 10, std430) buffer R3dDepthBuf { uint r3dDepth[]; };
layout(set = 0, binding = 11, std430) buffer R3dAttrBuf { uint r3dAttr[]; };
// The image at SCALE above 1 (256*SCALE x 192*SCALE words, as r3dOut): the upscale pass (upscale.comp) reads it.
layout(set = 0, binding = 12, std430) buffer R3dOutHiBuf { uint r3dOutHi[]; };
layout(set = 0, binding = 13, std430) readonly buffer R3dPolysBuf { uint r3dPolys[]; };
layout(set = 0, binding = 14, std430) readonly buffer R3dRegsBuf { uint r3dRegs[]; };

// The planes: RW x RH pixels with a one-pixel border, two layers.
const int RW = 256 * SCALE, RH = 192 * SCALE, SW = RW + 2, BUFSIZE = SW * (RH + 2), FIRSTPIXEL = SW + 1;

// ---- registers: [0] DISP3DCNT, [1] alpha test reference, [2] clear colour, [3] clear depth and image offset, [4] fog colour, [5] fog offset, [6] fog shift, [7] polygon count,
// [8..15] edge colours, [16..49] fog densities, [50..81] toon table
uint rDispcnt() { return r3dRegs[0]; }
uint rAlphaRef() { return r3dRegs[1]; }

// ---- polygons: 112 words each: [0] attr, [1] texparam, [2] texpal, [3] nverts | vtop << 8 | vbot << 16 | flags << 24 (bit 0 facing the view, 1 translucent, 2 W-buffer, 3 shadow,
// 4 shadow mask, 5 degenerate), [4] ytop, [5] ybot, then at 16 + 9 * i: x, y, r, g, b, s, t, z, w
uint pw(uint p, uint i) { return r3dPolys[p * 112u + i]; }
int pwi(uint p, uint i) { return int(r3dPolys[p * 112u + i]); }
int vx(uint p, uint v) { return pwi(p, 16u + 9u * v); }
int vy(uint p, uint v) { return pwi(p, 17u + 9u * v); }
int vr(uint p, uint v) { return pwi(p, 18u + 9u * v); }
int vg(uint p, uint v) { return pwi(p, 19u + 9u * v); }
int vb(uint p, uint v) { return pwi(p, 20u + 9u * v); }
int vs(uint p, uint v) { return pwi(p, 21u + 9u * v); }
int vt(uint p, uint v) { return pwi(p, 22u + 9u * v); }
int vz(uint p, uint v) { return pwi(p, 23u + 9u * v); }
int vw(uint p, uint v) { return pwi(p, 24u + 9u * v); }

// ---- texture memory through the page map
uint tex8(uint addr) { return rbyte(8u, addr); }
uint tex16(uint addr) { return rhalf(8u, addr); }
uint pal16(uint addr) { return rhalf(9u, addr); }

// ---- the interpolator. Its perspective factor has the hardware's 9 bits along Y and 8 along X (a step a pixel of the widest span); the longer spans of a finer grid need more, or they
// would be sampled in blocks of several pixels. The largest product, a 16-bit difference times 4096, stays within 32 bits.
const int kShiftY = SCALE == 1 ? 9 : 12, kShiftX = SCALE == 1 ? 8 : 12;
struct Interp {
    int x0, x1, xdiff, x, shift;
    bool linear, wbuffer, dir;
    int xrecip_z, w0n, w0d, w1d;
    uint yfactor;
};

void interpSetup(inout Interp I, int ax0, int ax1, int w0, int w1, bool wbuf, bool alongY) {
    I.dir = alongY;
    I.x0 = ax0;
    I.x1 = ax1;
    I.xdiff = ax1 - ax0;
    I.wbuffer = wbuf;
    I.xrecip_z = I.xdiff != 0 ? (1 << 22) / I.xdiff : 0;
    uint mask = I.dir ? 0x7Eu : 0x7Fu;
    I.linear = (w0 == w1) && ((uint(w0) & mask) == 0u) && ((uint(w1) & mask) == 0u);
    if (I.dir) {
        I.w0n = w0 >> 1;
        I.w0d = (w0 + ((w0 & ~w1) & 1)) >> 1;
        I.w1d = w1 >> 1;
        I.shift = kShiftY;
    } else {
        I.w0n = w0;
        I.w0d = w0;
        I.w1d = w1;
        I.shift = kShiftX;
    }
    I.x = 0;
    I.yfactor = 0u;
}

void interpSetX(inout Interp I, int ax) {
    ax -= I.x0;
    I.x = ax;
    if (I.xdiff != 0 && (!I.linear || I.wbuffer)) {
        if (SCALE == 1) {
            uint num = uint(ax * I.w0n) << uint(I.shift);
            uint den = uint(ax * I.w0d) + uint((I.xdiff - ax) * I.w1d);
            I.yfactor = den == 0u ? 0u : num / den;
        } else {
            // The longer spans of a finer grid overflow the hardware's 32-bit numerator.
            uint64_t num = uint64_t(int64_t(ax) * int64_t(I.w0n)) << uint(I.shift);
            uint64_t den = uint64_t(int64_t(ax) * int64_t(I.w0d) + int64_t(I.xdiff - ax) * int64_t(I.w1d));
            I.yfactor = den == 0ul ? 0u : uint(num / den);
        }
    }
}

int interpolate(Interp I, int y0, int y1) {
    if (I.xdiff == 0 || y0 == y1) return y0;
    if (!I.linear) {
        if (y0 < y1) return y0 + int((uint(y1 - y0) * I.yfactor) >> uint(I.shift));
        return y1 + int((uint(y0 - y1) * ((1u << uint(I.shift)) - I.yfactor)) >> uint(I.shift));
    }
    if (y0 < y1) return y0 + int(int64_t(y1 - y0) * int64_t(I.x) / int64_t(I.xdiff));
    return y1 + int(int64_t(y0 - y1) * int64_t(I.xdiff - I.x) / int64_t(I.xdiff));
}

int interpolateZ(Interp I, int z0, int z1) {
    if (I.xdiff == 0 || z0 == z1) return z0;
    if (I.wbuffer) {
        if (z0 < z1) return z0 + int((int64_t(z1 - z0) * int64_t(I.yfactor)) >> int64_t(I.shift));
        return z1 + int((int64_t(z0 - z1) * int64_t((1 << I.shift) - int(I.yfactor))) >> int64_t(I.shift));
    }
    int base, disp, factor;
    if (z0 < z1) { base = z0; disp = z1 - z0; factor = I.x; }
    else { base = z1; disp = z0 - z1; factor = I.xdiff - I.x; }
    if (I.dir) {
        int sh = 0;
        while (disp > 0x3FF) { disp >>= 1; ++sh; }
        return base + int(((int64_t(disp) * int64_t(factor) * int64_t(I.xrecip_z)) >> 22) << int64_t(sh));
    }
    disp >>= 9;
    return base + int((int64_t(disp) * int64_t(factor) * int64_t(I.xrecip_z)) >> 13);
}

// ---- an edge
struct Slope {
    int increment;
    bool negative, xmajor, side;
    Interp interp;
    int x0, xmin, xmax, xlen, ylen, dx, y, xcov_incr;
};

int slopeXVal(Slope S) {
    int ret = S.negative ? S.x0 - (S.dx >> 18) : S.x0 + (S.dx >> 18);
    if (ret < S.xmin) ret = S.xmin;
    else if (ret > S.xmax) ret = S.xmax;
    return ret;
}

int slopeSetupDummy(inout Slope S, int ax0, bool wbuf) {
    S.dx = 0;
    S.x0 = ax0;
    S.xmin = ax0;
    S.xmax = ax0;
    S.increment = 0;
    S.xmajor = false;
    S.negative = false;
    S.xlen = 0;
    S.ylen = 0;
    interpSetup(S.interp, 0, 0, 0, 0, wbuf, true);
    interpSetX(S.interp, 0);
    S.xcov_incr = 0;
    return ax0;
}

int slopeSetup(inout Slope S, int ax0, int ax1, int y0, int y1, int w0, int w1, int ay, bool wbuf) {
    S.x0 = ax0;
    S.y = ay;
    if (ax1 > ax0) { S.xmin = ax0; S.xmax = ax1 - 1; S.negative = false; }
    else if (ax1 < ax0) { S.xmin = ax1; S.xmax = ax0 - 1; S.negative = true; }
    else { S.xmin = ax0; S.xmax = S.xmin; S.negative = false; }
    S.xlen = S.xmax + 1 - S.xmin;
    S.ylen = y1 - y0;
    if (S.ylen == 0) S.increment = 0;
    else if (S.ylen == S.xlen && S.xlen != 1) S.increment = 0x40000;
    else {
        int yrecip = (1 << 18) / S.ylen;
        S.increment = (ax1 - ax0) * yrecip;
        if (S.increment < 0) S.increment = -S.increment;
    }
    S.xmajor = S.increment > 0x40000;
    if (S.side) {
        if (S.xmajor) S.dx = S.negative ? (0x20000 + 0x40000) : (S.increment - 0x20000);
        else if (S.increment != 0) S.dx = S.negative ? 0x40000 : 0;
        else S.dx = 0;
    } else {
        if (S.xmajor) S.dx = S.negative ? ((S.increment - 0x20000) + 0x40000) : 0x20000;
        else if (S.increment != 0) S.dx = S.negative ? 0x40000 : 0;
        else S.dx = 0;
    }
    S.dx += (ay - y0) * S.increment;
    int x = slopeXVal(S);
    int interpoffset = (S.increment >= 0x40000 && (S.side != S.negative)) ? 1 : 0;
    interpSetup(S.interp, y0 - interpoffset, y1 - interpoffset, w0, w1, wbuf, true);
    interpSetX(S.interp, ay);
    S.xcov_incr = S.xmajor ? (S.ylen << 10) / S.xlen : 0;
    return x;
}

void slopeEdgeParams(Slope S, bool swapped, inout int length, out int coverage) {
    coverage = 0;
    if (S.xmajor) {
        if (!swapped || S.side) {
            if (S.side != S.negative) length = (S.dx >> 18) - ((S.dx - S.increment) >> 18);
            else length = ((S.dx + S.increment) >> 18) - (S.dx >> 18);
        }
        int startx = S.dx >> 18;
        if (S.negative) startx = S.xlen - startx;
        if (S.side) startx = startx - length + 1;
        int startcov = (((startx << 10) + 0x1FF) * S.ylen) / S.xlen;
        coverage = int(0x80000000u | (uint(startcov & 0x3FF) << 12) | uint(S.xcov_incr & 0x3FF));
        if (swapped) length = 1;
    } else {
        length = 1;
        if (S.increment == 0) {
            coverage = swapped ? 0 : 31;
        } else {
            int cov = ((S.dx >> 9) + (S.increment >> 10)) >> 4;
            if ((cov >> 5) != (S.dx >> 18)) cov = 31;
            cov &= 0x1F;
            if (swapped) { if (S.side != S.negative) cov = 0x1F - cov; }
            else { if (!(S.side != S.negative)) cov = 0x1F - cov; }
            coverage = cov;
        }
    }
}

// ---- texture lookup, pixel shading, blending
void textureLookup(uint texparam, uint texpal, int s, int t, out uint color, out uint alpha) {
    uint vramaddr = (texparam & 0xFFFFu) << 3;
    int width = 8 << int((texparam >> 20) & 7u), height = 8 << int((texparam >> 23) & 7u);
    s >>= 4;
    t >>= 4;
    if ((texparam & (1u << 16)) != 0u) {
        if ((texparam & (1u << 18)) != 0u) s = (s & width) != 0 ? (width - 1) - (s & (width - 1)) : (s & (width - 1));
        else s &= width - 1;
    } else {
        s = s < 0 ? 0 : (s >= width ? width - 1 : s);
    }
    if ((texparam & (1u << 17)) != 0u) {
        if ((texparam & (1u << 19)) != 0u) t = (t & height) != 0 ? (height - 1) - (t & (height - 1)) : (t & (height - 1));
        else t &= height - 1;
    } else {
        t = t < 0 ? 0 : (t >= height ? height - 1 : t);
    }
    uint alpha0 = (texparam & (1u << 29)) != 0u ? 0u : 31u;
    uint fmt = (texparam >> 26) & 7u;
    color = 0u;
    alpha = 31u;
    if (fmt == 1u) {
        vramaddr += uint(t * width + s);
        uint px = tex8(vramaddr);
        color = pal16((texpal << 4) + ((px & 0x1Fu) << 1));
        alpha = ((px >> 3) & 0x1Cu) + (px >> 6);
    } else if (fmt == 2u) {
        vramaddr += uint(t * width + s) >> 2;
        uint px = tex8(vramaddr);
        px >>= uint((s & 3) << 1);
        px &= 3u;
        color = pal16((texpal << 3) + (px << 1));
        alpha = px == 0u ? alpha0 : 31u;
    } else if (fmt == 3u) {
        vramaddr += uint(t * width + s) >> 1;
        uint px = tex8(vramaddr);
        px = (s & 1) != 0 ? px >> 4 : px & 0xFu;
        color = pal16((texpal << 4) + (px << 1));
        alpha = px == 0u ? alpha0 : 31u;
    } else if (fmt == 4u) {
        vramaddr += uint(t * width + s);
        uint px = tex8(vramaddr);
        color = pal16((texpal << 4) + (px << 1));
        alpha = px == 0u ? alpha0 : 31u;
    } else if (fmt == 5u) {
        vramaddr += uint(((t & 0x3FC) * (width >> 2)) + (s & 0x3FC));
        vramaddr += uint(t & 3);
        vramaddr &= 0x7FFFFu;
        uint slot1addr = 0x20000u + ((vramaddr & 0x1FFFCu) >> 1);
        if (vramaddr >= 0x40000u) slot1addr += 0x10000u;
        uint val;
        if (vramaddr >= 0x20000u && vramaddr < 0x40000u) val = 0u;
        else val = tex8(vramaddr) >> uint(2 * (s & 3));
        uint palinfo = tex16(slot1addr);
        uint paloffset = (palinfo & 0x3FFFu) << 2;
        uint base = (texpal << 4) + paloffset;
        uint mode = palinfo >> 14;
        uint c0 = pal16(base), c1 = pal16(base + 2u);
        uint v2 = val & 3u;
        if (v2 == 0u) { color = c0; alpha = 31u; }
        else if (v2 == 1u) { color = c1; alpha = 31u; }
        else if (v2 == 2u) {
            if (mode == 1u) {
                uint r = ((c0 & 0x1Fu) + (c1 & 0x1Fu)) >> 1;
                uint g = (((c0 & 0x3E0u) + (c1 & 0x3E0u)) >> 1) & 0x3E0u;
                uint b = (((c0 & 0x7C00u) + (c1 & 0x7C00u)) >> 1) & 0x7C00u;
                color = r | g | b;
            } else if (mode == 3u) {
                uint r = ((c0 & 0x1Fu) * 5u + (c1 & 0x1Fu) * 3u) >> 3;
                uint g = (((c0 & 0x3E0u) * 5u + (c1 & 0x3E0u) * 3u) >> 3) & 0x3E0u;
                uint b = (((c0 & 0x7C00u) * 5u + (c1 & 0x7C00u) * 3u) >> 3) & 0x7C00u;
                color = r | g | b;
            } else {
                color = pal16(base + 4u);
            }
            alpha = 31u;
        } else {
            if (mode == 2u) { color = pal16(base + 6u); alpha = 31u; }
            else if (mode == 3u) {
                uint r = ((c0 & 0x1Fu) * 3u + (c1 & 0x1Fu) * 5u) >> 3;
                uint g = (((c0 & 0x3E0u) * 3u + (c1 & 0x3E0u) * 5u) >> 3) & 0x3E0u;
                uint b = (((c0 & 0x7C00u) * 3u + (c1 & 0x7C00u) * 5u) >> 3) & 0x7C00u;
                color = r | g | b;
                alpha = 31u;
            } else { color = 0u; alpha = 0u; }
        }
    } else if (fmt == 6u) {
        vramaddr += uint(t * width + s);
        uint px = tex8(vramaddr);
        color = pal16((texpal << 4) + ((px & 7u) << 1));
        alpha = px >> 3;
    } else if (fmt == 7u) {
        vramaddr += uint(t * width + s) << 1;
        color = tex16(vramaddr);
        alpha = (color & 0x8000u) != 0u ? 31u : 0u;
    }
}

uint widen5(uint c5) { uint v = (c5 << 1) & 0x3Eu; if (v != 0u) ++v; return v; }

uint renderPixel(uint pattr, uint ptex, uint ppal, uint vr0, uint vg0, uint vb0, int s, int t) {
    uint r, g, b, a;
    uint vr = vr0, vg = vg0, vb = vb0;
    uint blendmode = (pattr >> 4) & 3u, polyalpha = (pattr >> 16) & 0x1Fu;
    bool wireframe = polyalpha == 0u;
    uint dc = rDispcnt();
    if (blendmode == 2u) {
        if ((dc & 2u) != 0u) { vg = vr; vb = vr; }
        else {
            uint tc = r3dRegs[50u + (vr >> 1)] & 0xFFFFu;
            vr = widen5(tc); vg = widen5(tc >> 5); vb = widen5(tc >> 10);
        }
    }
    if ((dc & 1u) != 0u && ((ptex >> 26) & 7u) != 0u) {
        uint tcolor, talpha;
        textureLookup(ptex, ppal, s, t, tcolor, talpha);
        uint tr = widen5(tcolor), tg = widen5(tcolor >> 5), tb = widen5(tcolor >> 10);
        if ((blendmode & 1u) != 0u) {
            if (talpha == 0u) { r = vr; g = vg; b = vb; }
            else if (talpha == 31u) { r = tr; g = tg; b = tb; }
            else {
                r = ((tr * talpha) + (vr * (31u - talpha))) >> 5;
                g = ((tg * talpha) + (vg * (31u - talpha))) >> 5;
                b = ((tb * talpha) + (vb * (31u - talpha))) >> 5;
            }
            a = polyalpha;
        } else {
            r = ((tr + 1u) * (vr + 1u) - 1u) >> 6;
            g = ((tg + 1u) * (vg + 1u) - 1u) >> 6;
            b = ((tb + 1u) * (vb + 1u) - 1u) >> 6;
            a = ((talpha + 1u) * (polyalpha + 1u) - 1u) >> 5;
        }
    } else {
        r = vr; g = vg; b = vb; a = polyalpha;
    }
    if (blendmode == 2u && (dc & 2u) != 0u) {
        uint tc = r3dRegs[50u + (vr >> 1)] & 0xFFFFu;
        r = min(63u, r + widen5(tc)); g = min(63u, g + widen5(tc >> 5)); b = min(63u, b + widen5(tc >> 10));
    }
    if (wireframe) a = 31u;
    return r | (g << 8) | (b << 16) | (a << 24);
}

uint alphaBlend3d(uint src, uint dst, uint alpha) {
    uint dsta = dst >> 24;
    if (dsta == 0u) return src;
    uint sr = src & 0x3Fu, sg = (src >> 8) & 0x3Fu, sb = (src >> 16) & 0x3Fu;
    if ((rDispcnt() & 8u) != 0u) {
        uint dr = dst & 0x3Fu, dg = (dst >> 8) & 0x3Fu, db = (dst >> 16) & 0x3Fu;
        ++alpha;
        sr = ((sr * alpha) + (dr * (32u - alpha))) >> 5;
        sg = ((sg * alpha) + (dg * (32u - alpha))) >> 5;
        sb = ((sb * alpha) + (db * (32u - alpha))) >> 5;
        --alpha;
    }
    if (alpha > dsta) dsta = alpha;
    return sr | (sg << 8) | (sb << 16) | (dsta << 24);
}

bool depthTest(int mode, int dstz, int z, uint dstattr) {
    if (mode == 2) return uint(dstz - z + 0x200) <= 0x400u;
    if (mode == 3) return uint(dstz - z + 0xFF) <= 0x1FEu;
    if (mode == 1) {
        if ((dstattr & 0x00400010u) == 0x00000010u) return z <= dstz;
        return z < dstz;
    }
    return z < dstz;
}

// ---- the clear plane at one pixel (video/rasterizer_reference.cpp clear_buffers): the clear colour and depth, or the clear image from texture slots 2 and 3 (sampled at the native pixel
// under a finer grid's). Needs gMap.
void clearPixel(int px, int py, out uint color, out uint depth, out uint attr) {
    uint clear1 = r3dRegs[2], clear2 = r3dRegs[3];
    uint polyid = clear1 & 0x3F000000u;
    if ((rDispcnt() & (1u << 14)) != 0u) {
        uint xoff = ((clear2 >> 16) & 0xFFu), yoff = ((clear2 >> 24) & 0xFFu);
        xoff = (xoff + uint(px / SCALE)) & 0xFFu;
        yoff = (yoff + uint(py / SCALE)) & 0xFFu;
        uint v2 = tex16(0x40000u + (yoff << 9) + (xoff << 1)), v3 = tex16(0x60000u + (yoff << 9) + (xoff << 1));
        uint r = widen5(v2), g = widen5(v2 >> 5), b = widen5(v2 >> 10);
        uint a = (v2 & 0x8000u) != 0u ? 0x1F000000u : 0u;
        color = r | (g << 8) | (b << 16) | a;
        depth = ((v3 & 0x7FFFu) * 0x200u) + 0x1FFu;
        attr = polyid | (v3 & 0x8000u);
    } else {
        uint r = widen5(clear1), g = widen5(clear1 >> 5), b = widen5(clear1 >> 10);
        uint a = (clear1 >> 16) & 0x1Fu;
        color = r | (g << 8) | (b << 16) | (a << 24);
        depth = ((clear2 & 0x7FFFu) * 0x200u) + 0x1FFu;
        attr = polyid | (clear1 & 0x8000u);
    }
}
