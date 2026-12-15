#include "video/frontend.h"

#include <cstring>

namespace ndogs::video {

// ---- VRAM map ---------------------------------------------------------------------------------------------------------------------------
// GBATEK, DS Memory Control - VRAM (VRAMCNT_A-I: bits 0-2 MST, 3-4 OFS, 7 enable): where each bank shows in the engines' address spaces. Banks A-D are 128K, E 64K, F and G 16K,
// H 32K, I 16K; a page here is 16K, the finest any mapping offset gets. The same table maps the CPU's views (system/memory_map.cpp).

std::string build_vram_map(const u8 vramcnt[9], VramMap& map) {
    std::memset(map.page, 0xFF, sizeof map.page);
    for (bool& b : map.lcdc) b = false;
    std::string error;
    auto put = [&](Region region, u32 region_offset, int bank, u32 bank_offset, u32 size) {
        for (u32 off = 0; off < size; off += kPageBytes) {
            const u32 page = (region_offset + off) >> kPageShift;
            if (page >= kRegionPageCount[region]) continue;   // a bank larger than the region shows its first part (extended palettes: E's second half, F/G/I beyond 8K)
            if (map.page[region][page] != kUnmapped && error.empty()) error = std::format("VRAM bank {} and another bank are mapped over the same addresses of region {} (page {}): the hardware ORs their data", "ABCDEFGHI"[bank], static_cast<u32>(region), page);
            map.page[region][page] = kBankOffset[bank] + bank_offset + off;
        }
    };
    for (int b = 0; b < 9; ++b) {
        const u8 cnt = vramcnt[b];
        if (!(cnt & 0x80)) continue;
        const u32 mst = cnt & 7, ofs = (cnt >> 3) & 3, size = kBankSize[b];
        if (mst == 0) {
            if (b < 4) map.lcdc[b] = true;
            continue;
        }
        switch (b) {
            case 0: case 1:  // A, B: MST 1 engine A BG (128K steps), 2 engine A OBJ (128K, one bit), 3 texture
                if (mst == 1) put(kBgA, 0x20000 * ofs, b, 0, size);
                else if (mst == 2) put(kObjA, 0x20000 * (ofs & 1), b, 0, size);
                else if (mst == 3) put(kTex, 0x20000 * ofs, b, 0, size);   // texture slot OFS
                break;
            case 2:  // C: 1 engine A BG, 2 ARM7, 3 texture, 4 engine B BG
                if (mst == 1) put(kBgA, 0x20000 * ofs, b, 0, size);
                else if (mst == 3) put(kTex, 0x20000 * ofs, b, 0, size);
                else if (mst == 4) put(kBgB, 0, b, 0, size);
                break;
            case 3:  // D: 1 engine A BG, 2 ARM7, 3 texture, 4 engine B OBJ
                if (mst == 1) put(kBgA, 0x20000 * ofs, b, 0, size);
                else if (mst == 3) put(kTex, 0x20000 * ofs, b, 0, size);
                else if (mst == 4) put(kObjB, 0, b, 0, size);
                break;
            case 4:  // E: 1 engine A BG, 2 engine A OBJ, 3 texture palette, 4 engine A BG extended palette
                if (mst == 1) put(kBgA, 0, b, 0, size);
                else if (mst == 2) put(kObjA, 0, b, 0, size);
                else if (mst == 3) put(kTexPal, 0, b, 0, size);   // texture palette slots 0-3
                else if (mst == 4) put(kExtBgA, 0, b, 0, 0x8000);
                break;
            case 5: case 6:  // F, G: 1 engine A BG, 2 engine A OBJ (16K steps), 3 texture palette, 4 BG extended palette (slots 0-1 or 2-3), 5 OBJ extended palette
                if (mst == 1) put(kBgA, 0x4000 * (ofs & 1) + 0x10000 * (ofs >> 1), b, 0, size);
                else if (mst == 2) put(kObjA, 0x4000 * (ofs & 1) + 0x10000 * (ofs >> 1), b, 0, size);
                else if (mst == 3) put(kTexPal, 0x4000 * ((ofs & 1) + (ofs >> 1) * 4), b, 0, size);   // texture palette slot 0, 1, 4 or 5
                else if (mst == 4) put(kExtBgA, 0x4000 * (ofs & 1), b, 0, size);
                else if (mst == 5) put(kExtObjA, 0, b, 0, 0x4000);
                break;
            case 7:  // H: 1 engine B BG, 2 engine B BG extended palette
                if (mst == 1) put(kBgB, 0, b, 0, size);
                else if (mst == 2) put(kExtBgB, 0, b, 0, 0x8000);
                break;
            case 8:  // I: 1 engine B BG (at 0x8000), 2 engine B OBJ, 3 engine B OBJ extended palette
                if (mst == 1) put(kBgB, 0x8000, b, 0, size);
                else if (mst == 2) put(kObjB, 0, b, 0, size);
                else if (mst == 3) put(kExtObjB, 0, b, 0, 0x4000);
                break;
        }
    }
    return error;
}

// ---- the per-line registers -----------------------------------------------------------------------------------------------------------

namespace {

u16 r16(const u8* p, u32 o) { return static_cast<u16>(p[o] | (p[o + 1] << 8)); }
u32 r32(const u8* p, u32 o) { return p[o] | (p[o + 1] << 8) | (p[o + 2] << 16) | (static_cast<u32>(p[o + 3]) << 24); }
s32 sign28(u32 v) { return static_cast<s32>(v << 4) >> 4; }

void write_bytes(u8* regs, u32 offset, u8 width, u32 value) {
    for (u32 i = 0; i < width && offset + i < kRegBytes; ++i) regs[offset + i] = static_cast<u8>(value >> (8 * i));
}

// Applies one write to the register arrays (engine = offset >= 0x1000).
void apply_write(u8 regs[2][kRegBytes], const RegWrite& w) {
    if (w.offset >= kLogPowcnt1) return;
    const int engine = w.offset >= 0x1000 ? 1 : 0;
    write_bytes(regs[engine], w.offset & 0xFFF, w.width, w.value);
}

struct Affine {
    s32 x = 0, y = 0;  // the engine's internal reference point (GBATEK, DS 2D Engine: BG2X/Y, BG3X/Y "internal registers": reloaded when written and at VBlank, advanced by PB and PD after each line)
};

}  // namespace

void apply_log(u8 regs[2][kRegBytes], const std::vector<RegWrite>& log) {
    for (const RegWrite& w : log) apply_write(regs, w);
}

void build_line_regs(const u8 base[2][kRegBytes], const std::vector<RegWrite>& log, WindowLatch& latch, LineRegs out[2][kHeight], u32& dispcapcnt, u16& powcnt1, u8 vramcnt[9],
                     std::vector<std::string>& problems, std::vector<std::array<u8, 9>>& vramcnt_versions, u8 vramcnt_version[kHeight]) {
    vramcnt_versions.clear();
    u32 current_version = 0;
    u8 regs[2][kRegBytes];
    std::memcpy(regs, base, sizeof regs);
    Affine ref[2][2];   // [engine][BG2, BG3]
    for (int e = 0; e < 2; ++e) {
        ref[e][0] = {sign28(r32(regs[e], kBg2x)), sign28(r32(regs[e], kBg2y))};
        ref[e][1] = {sign28(r32(regs[e], kBg3x)), sign28(r32(regs[e], kBg3y))};
    }
    // The log's time: the 71 VBlank lines 192-262 of the previous period come first, then the visible lines 0-191. A write at time t takes effect at time t + 1.
    auto time_of = [](u32 line) { return line >= kHeight ? line - kHeight : 71 + line; };
    size_t next = 0;
    for (u32 t = 0; t < 71 + kHeight; ++t) {
        // Writes that happened on earlier lines are in.
        while (next < log.size() && time_of(log[next].line) < t) {
            const RegWrite& w = log[next++];
            if (w.offset >= kLogPowcnt1) {
                if (w.offset == kLogPowcnt1) {
                    if (w.line < kHeight && static_cast<u16>(w.value) != powcnt1) problems.push_back(std::format("POWCNT1 changed on scanline {}: the screen assignment changing during the visible lines is not supported", w.line));
                    powcnt1 = static_cast<u16>(w.value);
                } else if (w.offset >= kLogVramcnt && w.offset < kLogVramcnt + 9) {
                    vramcnt[w.offset - kLogVramcnt] = static_cast<u8>(w.value);
                }
                continue;
            }
            apply_write(regs, w);
            const int e = w.offset >= 0x1000 ? 1 : 0;
            const u32 o = w.offset & 0xFFF;
            // A write that touches a reference point reloads the engine's internal register with the register's whole value.
            if (o >= kBg2x && o < kBg2x + 4) ref[e][0].x = sign28(r32(regs[e], kBg2x));
            if (o >= kBg2y && o < kBg2y + 4) ref[e][0].y = sign28(r32(regs[e], kBg2y));
            if (o >= kBg3x && o < kBg3x + 4) ref[e][1].x = sign28(r32(regs[e], kBg3x));
            if (o >= kBg3y && o < kBg3y + 4) ref[e][1].y = sign28(r32(regs[e], kBg3y));
        }
        // The window Y latches (GBATEK, DS Video Stuff, "WIN0V/WIN1V glitch": the engine counts scanlines 0..262 and compares only the lower 8 bits with Y1 and Y2): a latch is set
        // on the scanline whose number is Y1 and cleared on the scanline whose number is Y2 (a window with Y1 = Y2 is empty), and it carries over the VBlank and into the next frame.
        const u32 line = t < 71 ? kHeight + t : t - 71;
        const u32 line8 = line & 0xFF;
        for (int e = 0; e < 2; ++e) {
            for (int w = 0; w < 2; ++w) {
                const u16 v = r16(regs[e], w == 0 ? kWin0v : kWin1v);
                const u32 y1 = v >> 8, y2 = v & 0xFF;
                if (line8 == y2) latch.active[e] &= static_cast<u8>(~(1u << w));
                if (line8 == y1 && y1 != y2) latch.active[e] |= static_cast<u8>(1u << w);
            }
        }
        if (t == 71) {
            dispcapcnt = r32(regs[0], kDispcapcnt);
            std::array<u8, 9> first;
            std::memcpy(first.data(), vramcnt, 9);
            vramcnt_versions.push_back(first);
        }
        if (t < 71) continue;
        const u32 y = t - 71;
        {
            std::array<u8, 9> now;
            std::memcpy(now.data(), vramcnt, 9);
            if (now != vramcnt_versions[current_version]) {
                current_version = static_cast<u32>(vramcnt_versions.size());
                vramcnt_versions.push_back(now);
            }
            vramcnt_version[y] = static_cast<u8>(std::min<u32>(current_version, 255));
        }
        for (int e = 0; e < 2; ++e) {
            LineRegs& l = out[e][y];
            const u8* r = regs[e];
            l.w[kLwDispcnt] = r32(r, kDispcnt);
            for (int i = 0; i < 4; ++i) {
                l.w[kLwBgcnt + i] = r16(r, kBg0cnt + 2 * i);
                l.w[kLwBgOfs + i] = (r16(r, kBg0hofs + 4 * i) & 0x1FF) | ((r16(r, kBg0hofs + 4 * i + 2) & 0x1FF) << 16);
            }
            l.w[kLwBg2Pab] = r32(r, kBg2pa);
            l.w[kLwBg2Pcd] = r32(r, kBg2pa + 4);
            l.w[kLwBg2X] = static_cast<u32>(ref[e][0].x);
            l.w[kLwBg2Y] = static_cast<u32>(ref[e][0].y);
            l.w[kLwBg3Pab] = r32(r, kBg3pa);
            l.w[kLwBg3Pcd] = r32(r, kBg3pa + 4);
            l.w[kLwBg3X] = static_cast<u32>(ref[e][1].x);
            l.w[kLwBg3Y] = static_cast<u32>(ref[e][1].y);
            l.w[kLwWin01H] = r16(r, kWin0h) | (static_cast<u32>(r16(r, kWin1h)) << 16);
            l.w[kLwWin01V] = r16(r, kWin0v) | (static_cast<u32>(r16(r, kWin1v)) << 16);
            l.w[kLwWinInOut] = r16(r, kWinin) | (static_cast<u32>(r16(r, kWinout)) << 16);
            l.w[kLwMosaic] = r16(r, kMosaic);
            l.w[kLwBld] = r16(r, kBldcnt) | (static_cast<u32>(r16(r, kBldalpha)) << 16);
            l.w[kLwBldy] = r[kBldy] & 0x1F;
            l.w[kLwMasterBright] = r16(r, kMasterBright);
            l.w[kLwWinLatch] = latch.active[e];
            // After the line the internal reference points advance by PB and PD.
            const s16 pb2 = static_cast<s16>(r16(r, kBg2pa + 2)), pd2 = static_cast<s16>(r16(r, kBg2pa + 6)), pb3 = static_cast<s16>(r16(r, kBg3pa + 2)), pd3 = static_cast<s16>(r16(r, kBg3pa + 6));
            ref[e][0].x += pb2, ref[e][0].y += pd2;
            ref[e][1].x += pb3, ref[e][1].y += pd3;
        }
    }
    // Writes of the last line (192's own) are in the next frame's base.
}

}  // namespace ndogs::video
