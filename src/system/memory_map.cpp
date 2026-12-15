// The views of physical memory in each CPU's address space (DESIGN.txt section 2, GBATEK "DS Memory Control").
//
// The ARM9 and ARM7 maps are rebuilt zone by zone from the registers that decide them: WRAMCNT (who owns shared WRAM), VRAMCNT_A-I (where
// each VRAM bank shows), and for the ARM9 the CP15 control register and TCM region registers (where ITCM and DTCM are). A zone whose views did
// not change is left alone (HostMemory::set_zone).

#include <algorithm>

#include "cpu/arena.h"
#include "system/machine.h"

namespace ndogs {

namespace {

void add_mirrors(std::vector<View>& v, u32 begin, u32 end, u32 period, u32 offset, u32 size, bool writable = true) {
    for (u64 a = begin; a < end; a += period) v.push_back({static_cast<u32>(a), size, offset, writable});
}

// Removes [begin, end) from the views, keeping what lies outside it.
void cut(std::vector<View>& v, u32 begin, u64 end) {
    std::vector<View> out;
    for (const View& x : v) {
        const u64 x_end = static_cast<u64>(x.guest) + x.size;
        if (x_end <= begin || x.guest >= end) {
            out.push_back(x);
            continue;
        }
        if (x.guest < begin) out.push_back({x.guest, begin - x.guest, x.offset, x.writable});
        if (x_end > end) out.push_back({static_cast<u32>(end), static_cast<u32>(x_end - end), static_cast<u32>(x.offset + (end - x.guest)), x.writable});
    }
    v.swap(out);
}

void sort_views(std::vector<View>& v) { std::sort(v.begin(), v.end(), [](const View& a, const View& b) { return a.guest < b.guest; }); }

// The part of `views` inside [begin, end).
std::vector<View> within(const std::vector<View>& views, u32 begin, u32 end) {
    std::vector<View> out;
    for (const View& v : views)
        if (v.guest >= begin && static_cast<u64>(v.guest) + v.size <= end) out.push_back(v);
    return out;
}

// An overlap between two views of the same CPU: the bus would OR the data of both banks, which nothing here models. The game passes through such a state
// while it sets the banks one register at a time, so it is not an error by itself: the overlapped addresses are left unmapped (an access to them stops with this
// text) until a later write resolves it.
std::string overlap_between(const std::vector<View>& sorted, u32 zone_begin, const u8* vramcnt, u32* where = nullptr, u64* where_end = nullptr) {
    for (size_t i = 1; i < sorted.size(); ++i)
        if (static_cast<u64>(sorted[i - 1].guest) + sorted[i - 1].size > sorted[i].guest) {
            if (where) *where = sorted[i].guest;
            if (where_end) *where_end = std::min(static_cast<u64>(sorted[i - 1].guest) + sorted[i - 1].size, static_cast<u64>(sorted[i].guest) + sorted[i].size);
            return std::format("two memories are mapped over 0x{:08x} (zone 0x{:08x}): the bus would combine their data, which is not modelled; VRAMCNT A-I = {:02x} {:02x} {:02x} {:02x} {:02x} {:02x} {:02x} {:02x} {:02x}", sorted[i].guest, zone_begin, vramcnt[0], vramcnt[1], vramcnt[2], vramcnt[3], vramcnt[4], vramcnt[5], vramcnt[6], vramcnt[7], vramcnt[8]);
        }
    return {};
}

struct VramPlacement {
    u32 begin, end, period;  // the window and its mirror period
    u32 offset;              // where the bank starts inside the period
};

}  // namespace

std::string Machine::remap_arm9() {
    ++remap_calls;
    vram_conflict.clear();
    std::vector<View> all;

    // Main RAM: 4 MiB mirrored through 0x02FFFFFF.
    add_mirrors(all, 0x02000000, 0x03000000, phys::kMainRamSize, phys::kMainRam, phys::kMainRamSize);

    // Shared WRAM (GBATEK, WRAMCNT): the part the ARM9 owns is mirrored over the whole 0x03000000-0x03FFFFFF.
    switch (wramcnt & 3) {
        case 0: add_mirrors(all, 0x03000000, 0x04000000, 0x8000, phys::kSharedWram, 0x8000); break;
        case 1: add_mirrors(all, 0x03000000, 0x04000000, 0x4000, phys::kSharedWram + 0x4000, 0x4000); break;  // the second 16K
        case 2: add_mirrors(all, 0x03000000, 0x04000000, 0x4000, phys::kSharedWram, 0x4000); break;           // the first 16K
        case 3: break;  // none: the area is empty
    }

    // Palette and OAM: 2 KiB each in the first half of a page (the second half is not a mirror; see hostmem.h).
    all.push_back({0x05000000, phys::kPaletteSize, phys::kPalette, true});
    all.push_back({0x07000000, phys::kOamSize, phys::kOam, true});

    // The GBA slot is empty: ROM space and SRAM read 0xFF and ignore writes (writes fault and stop, they are not expected).
    add_mirrors(all, 0x08000000, 0x0A000000, phys::kEmptySlotSize, phys::kEmptySlot, phys::kEmptySlotSize, false);
    all.push_back({0x0A000000, phys::kEmptySlotSize, phys::kEmptySlot, false});

    // VRAM banks (GBATEK, VRAMCNT_A-I): bits 0-2 MST, bits 3-4 OFS, bit 7 enable.
    std::vector<View> vram;
    struct Placed {
        int bank;
        u32 begin, end, period, offset;
    };
    std::vector<Placed> placed;
    const u32 lcdc_at[9] = {0x06800000, 0x06820000, 0x06840000, 0x06860000, 0x06880000, 0x06890000, 0x06894000, 0x06898000, 0x068A0000};
    for (int b = 0; b < 9; ++b) {
        const u8 cnt = vramcnt[b];
        if (!(cnt & 0x80)) continue;
        const u32 mst = cnt & 7, ofs = (cnt >> 3) & 3;
        const u32 size = phys::kBankSize[b];
        auto put = [&](u32 begin, u32 end, u32 period, u32 offset) { placed.push_back({b, begin, end, period, offset}); };
        if (mst == 0) {
            placed.push_back({b, lcdc_at[b], lcdc_at[b] + size, 0, 0});
            continue;
        }
        // The window a bank shows in, by bank and MST. Texture and extended-palette modes are not visible to the CPU.
        constexpr u32 kBgA = 0x06000000, kBgB = 0x06200000, kObjA = 0x06400000, kObjB = 0x06600000;
        switch (b) {
            case 0: case 1:  // A, B
                if (mst == 1) put(kBgA, kBgA + 0x200000, 0x80000, 0x20000 * ofs);
                else if (mst == 2) put(kObjA, kObjA + 0x200000, 0x40000, 0x20000 * (ofs & 1));
                break;
            case 2:  // C
                if (mst == 1) put(kBgA, kBgA + 0x200000, 0x80000, 0x20000 * ofs);
                else if (mst == 4) put(kBgB, kBgB + 0x200000, 0x20000, 0);
                break;  // MST 2 is the ARM7's view of the bank
            case 3:  // D
                if (mst == 1) put(kBgA, kBgA + 0x200000, 0x80000, 0x20000 * ofs);
                else if (mst == 4) put(kObjB, kObjB + 0x200000, 0x20000, 0);
                break;
            case 4:  // E
                if (mst == 1) put(kBgA, kBgA + 0x200000, 0x80000, 0);
                else if (mst == 2) put(kObjA, kObjA + 0x200000, 0x40000, 0);
                break;
            case 5: case 6:  // F, G
                if (mst == 1) put(kBgA, kBgA + 0x200000, 0x80000, 0x4000 * (ofs & 1) + 0x10000 * (ofs >> 1));
                else if (mst == 2) put(kObjA, kObjA + 0x200000, 0x40000, 0x4000 * (ofs & 1) + 0x10000 * (ofs >> 1));
                break;
            case 7:  // H
                if (mst == 1) put(kBgB, kBgB + 0x200000, 0x20000, 0);
                break;
            case 8:  // I
                if (mst == 1) put(kBgB, kBgB + 0x200000, 0x20000, 0x8000);
                else if (mst == 2) put(kObjB, kObjB + 0x200000, 0x20000, 0);
                break;
        }
    }
    for (const Placed& p : placed) {
        if (p.period == 0) vram.push_back({p.begin, phys::kBankSize[p.bank], phys::kVram + phys::kBankOffset[p.bank], true});
        else add_mirrors(vram, p.begin + p.offset, p.end, p.period, phys::kVram + phys::kBankOffset[p.bank], phys::kBankSize[p.bank]);
    }
    all.insert(all.end(), vram.begin(), vram.end());

    // CP15: ITCM and DTCM take precedence over whatever else is at their addresses.
    const Cp15State& cp = ctx[0]->cp15;
    itcm_enabled = (cp.control >> 18) & 1;
    dtcm_enabled = (cp.control >> 16) & 1;
    auto tcm = [&](u32 reg, bool enabled, u32 phys_off, u32 piece, const char* name) -> std::string {
        if (!enabled) return {};
        const u32 base = reg & 0xFFFFF000u;
        const u64 size = 512ull << ((reg >> 1) & 0x1F);
        if (size < piece) return std::format("the {} region is {} bytes, smaller than the {} physical bytes: not modelled", name, size, piece);
        const u64 end = std::min<u64>(static_cast<u64>(base) + size, 0x100000000ull);
        if (base & (piece - 1)) return std::format("the {} base 0x{:08x} is not a multiple of its {} bytes: not modelled", name, base, piece);
        cut(all, base, end);
        add_mirrors(all, base, static_cast<u32>(end), piece, phys_off, piece);
        return {};
    };
    if (std::string e = tcm(cp.dtcm, dtcm_enabled, phys::kDtcm, phys::kDtcmSize, "DTCM"); !e.empty()) return e;
    if (std::string e = tcm(cp.itcm, itcm_enabled, phys::kItcm, phys::kItcmSize, "ITCM"); !e.empty()) return e;
    sort_views(all);

    // The zones: every view lies inside one (the I/O range has none; its accesses go through the handlers).
    static constexpr u32 kZones[][2] = {{0x00000000, 0x02000000}, {0x02000000, 0x03000000}, {0x03000000, 0x04000000}, {0x05000000, 0x06000000},
                                        {0x06000000, 0x07000000}, {0x07000000, 0x08000000}, {0x08000000, 0x0B000000}, {0x0B000000, 0x10000000}};
    u64 covered = 0;
    for (const auto& z : kZones) {
        std::vector<View> in_zone = within(all, z[0], z[1]);
        for (;;) {
            u32 at = 0;
            u64 to = 0;
            const std::string e = overlap_between(in_zone, z[0], vramcnt, &at, &to);
            if (e.empty()) break;
            if (z[0] != 0x06000000) return e;
            vram_conflict = e;
            cut(all, at, to);
            sort_views(all);
            in_zone = within(all, z[0], z[1]);
        }
        covered += in_zone.size();
        mem.set_zone(Cpu::arm9, z[0], z[1], in_zone);
    }
    if (covered != all.size()) return "a TCM region reaches outside the zones the machine maps (the I/O range or beyond 0x10000000): not modelled";
    return {};
}

std::string Machine::remap_arm7() {
    std::vector<View> all;
    add_mirrors(all, 0x02000000, 0x03000000, phys::kMainRamSize, phys::kMainRam, phys::kMainRamSize);

    // The shared WRAM the ARM7 owns mirrors over 0x03000000-0x037FFFFF; with none, those addresses show the ARM7's own 64 KiB (GBATEK, WRAMCNT).
    switch (wramcnt & 3) {
        case 0: add_mirrors(all, 0x03000000, 0x03800000, phys::kArm7WramSize, phys::kArm7Wram, phys::kArm7WramSize); break;
        case 1: add_mirrors(all, 0x03000000, 0x03800000, 0x4000, phys::kSharedWram, 0x4000); break;
        case 2: add_mirrors(all, 0x03000000, 0x03800000, 0x4000, phys::kSharedWram + 0x4000, 0x4000); break;
        case 3: add_mirrors(all, 0x03000000, 0x03800000, 0x8000, phys::kSharedWram, 0x8000); break;
    }
    add_mirrors(all, 0x03800000, 0x04000000, phys::kArm7WramSize, phys::kArm7Wram, phys::kArm7WramSize);

    // VRAM banks C and D with MST 2 are the ARM7's work RAM, 128 KiB each, mirrored every 256 KiB.
    for (int b = 2; b <= 3; ++b) {
        const u8 cnt = vramcnt[b];
        if (!(cnt & 0x80) || (cnt & 7) != 2) continue;
        add_mirrors(all, 0x06000000 + 0x20000 * ((cnt >> 3) & 1), 0x06800000, 0x40000, phys::kVram + phys::kBankOffset[b], phys::kBankSize[b]);
    }
    // The GBA slot is empty for the ARM7 as well (it owns the slot while EXMEMCNT bit 7 is set, as the firmware leaves it): ROM space and SRAM read 0xFF.
    add_mirrors(all, 0x08000000, 0x0A000000, phys::kEmptySlotSize, phys::kEmptySlot, phys::kEmptySlotSize, false);
    all.push_back({0x0A000000, phys::kEmptySlotSize, phys::kEmptySlot, false});
    sort_views(all);

    static constexpr u32 kZones[][2] = {{0x02000000, 0x03000000}, {0x03000000, 0x04000000}, {0x06000000, 0x07000000}, {0x08000000, 0x0B000000}};
    for (const auto& z : kZones) {
        std::vector<View> in_zone = within(all, z[0], z[1]);
        for (;;) {
            u32 at = 0;
            u64 to = 0;
            const std::string e = overlap_between(in_zone, z[0], vramcnt, &at, &to);
            if (e.empty()) break;
            if (z[0] != 0x06000000) return e;
            vram_conflict = e;
            cut(all, at, to);
            sort_views(all);
            in_zone = within(all, z[0], z[1]);
        }
        mem.set_zone(Cpu::arm7, z[0], z[1], in_zone);
    }
    return {};
}

std::string Machine::remap_all() {
    if (std::string e = remap_arm9(); !e.empty()) return e;
    return remap_arm7();
}

}  // namespace ndogs
