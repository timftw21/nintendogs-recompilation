#include "video/snapshot.h"

#include <array>
#include <cstddef>
#include <cstring>

#include "common/file.h"
#include "video/frontend.h"

namespace ndogs::video {

namespace {

std::vector<u8> need(const std::filesystem::path& dir, const std::string& name, size_t bytes) {
    InputFile f(dir / name);
    if (f.size() != bytes) fail("snapshot {}: {} has {} bytes, {} expected", display(dir), name, f.size(), bytes);
    std::vector<u8> v(bytes);
    f.read(0, v);
    return v;
}
u32 le32(const std::vector<u8>& v, size_t at) { return v[at] | (v[at + 1] << 8) | (v[at + 2] << 16) | (static_cast<u32>(v[at + 3]) << 24); }
u64 le64(const std::vector<u8>& v, size_t at) { return le32(v, at) | (static_cast<u64>(le32(v, at + 4)) << 32); }

std::vector<RegWrite> display_writes(const fs::path& dir) {
    InputFile file(dir / "display_writes.bin");
    if (file.size() % sizeof(RegWrite) || file.size() / sizeof(RegWrite) > 65536)
        fail("snapshot {}: invalid display log size ({})", display(dir), file.size());
    std::vector<RegWrite> log(static_cast<size_t>(file.size() / sizeof(RegWrite)));
    file.read(0, {reinterpret_cast<u8*>(log.data()), static_cast<size_t>(file.size())});
    u32 previous = 0;
    for (const RegWrite& w : log) {
        const u32 time = w.line >= kHeight ? w.line - kHeight : 71 + w.line;
        const bool engine = w.offset < kLogPowcnt1 && (w.offset & 0xFFF) + w.width <= kRegBytes && (w.width == 1 || w.width == 2 || w.width == 4);
        const bool power = w.offset == kLogPowcnt1 && w.width == 2;
        const bool bank = w.offset >= kLogVramcnt && w.offset < kLogVramcnt + 9 && w.width == 1;
        if (w.line >= 263 || time < previous || w.source > 2 || w.reserved || !(engine || power || bank))
            fail("snapshot {}: invalid display write on line {} at offset 0x{:x}, width {}", display(dir), w.line, w.offset, w.width);
        previous = time;
    }
    return log;
}

// Version 3 stores native POD records. Validate bool representations before
// loading them, then check the ranges relied on by both rasterisers.
bool valid_polygon(const gx::Polygon& p) {
    if (p.nverts < 3 || p.nverts > std::size(p.v) || p.vtop >= p.nverts || p.vbot >= p.nverts) return false;
    if (p.ytop < 0 || p.ybot < p.ytop || p.ybot > 255 || (!p.degenerate && p.ybot > 192)) return false;
    if (!p.degenerate && (p.v[p.vtop].y != p.ytop || p.v[p.vbot].y != p.ybot)) return false;
    for (u32 i = 0; i < p.nverts; ++i) {
        const auto& v = p.v[i];
        if (v.x < 0 || v.x > 511 || v.y < p.ytop || v.y > p.ybot || v.w < 0 || v.w > 65535 || v.z < 0 || v.z > 0xFFFFFF) return false;
        if (v.r < 0 || v.r > 511 || v.g < 0 || v.g > 511 || v.b < 0 || v.b > 511) return false;
        if (v.s != static_cast<s16>(v.s) || v.t != static_cast<s16>(v.t)) return false;
    }
    return true;
}

}  // namespace

LoadedSnapshot load_video_snapshot(const std::filesystem::path& dir) {
    LoadedSnapshot out;
    out.input = std::make_unique<FrameInput>();
    FrameInput& in = *out.input;
    out.directory = display(dir);
    const std::vector<u8> state = need(dir, "state.bin", 80);
    if (std::memcmp(state.data(), "NDSNAP03", 8) != 0 || le32(state, 8) != 3) fail("snapshot {}: state.bin is not a version 3 snapshot (re-take it with this tool)", display(dir));
    out.frame = le64(state, 12);
    out.cycle = le64(state, 20);
    const u32 palettes = le32(state, 48), oams = le32(state, 52);
    if (palettes < 1 || palettes > 256 || oams < 1 || oams > 256) fail("snapshot {}: {} palette and {} OAM versions", display(dir), palettes, oams);
    in.own_vram();
    static const char* letters = "abcdefghi";
    for (int b = 0; b < 9; ++b) {
        const std::vector<u8> bank = need(dir, std::format("vram_bank_{}.bin", letters[b]), kBankSize[b]);
        std::memcpy(in.vram_own.data() + kBankOffset[b], bank.data(), bank.size());
    }
    in.palette_versions.assign(palettes, Block2K{});
    in.oam_versions.assign(oams, Block2K{});
    for (u32 i = 0; i < palettes; ++i) {
        const std::vector<u8> p = need(dir, std::format("palette_v{}.bin", i), 0x800);
        std::memcpy(in.palette_versions[i].data(), p.data(), 0x800);
    }
    for (u32 i = 0; i < oams; ++i) {
        const std::vector<u8> p = need(dir, std::format("oam_v{}.bin", i), 0x800);
        std::memcpy(in.oam_versions[i].data(), p.data(), 0x800);
    }
    const std::vector<u8> versions = need(dir, "line_versions.bin", 2 * kHeight);
    for (u32 y = 0; y < kHeight; ++y) {
        in.palette_version[y] = versions[y];
        in.oam_version[y] = versions[kHeight + y];
        if (in.palette_version[y] >= palettes || in.oam_version[y] >= oams) fail("snapshot {}: line {} uses a version that is not there", display(dir), y);
    }
    // The registers of every line, from the previous VBlank's registers and the log, exactly as the machine built them.
    u8 base[2][kRegBytes];
    const std::vector<u8> a = need(dir, "regs_base_engine_a.bin", kRegBytes), b = need(dir, "regs_base_engine_b.bin", kRegBytes);
    std::memcpy(base[0], a.data(), kRegBytes);
    std::memcpy(base[1], b.data(), kRegBytes);
    const auto log = display_writes(dir);
    out.log_writes = static_cast<u32>(log.size());
    out.visible_writes = visible_line_writes(log);
    WindowLatch latch;
    latch.active[0] = state[44], latch.active[1] = state[45];
    u8 vramcnt[9];
    std::memcpy(vramcnt, &state[56], 9);
    u16 powcnt1 = static_cast<u16>(state[66] | (state[67] << 8));
    u32 dispcapcnt = 0;
    std::vector<std::array<u8, 9>> map_versions;
    build_line_regs(base, log, latch, in.line, dispcapcnt, powcnt1, vramcnt, in.powcnt1, map_versions, in.map_version);
    if (dispcapcnt != le32(state, 40) || in.powcnt1.back() != (le32(state, 28) & 0xFFFF))
        fail("snapshot {}: reconstructed capture or power register disagrees with state.bin", display(dir));
    // The 3D engine's polygon list and registers.
    if (le32(state, 68) != sizeof(gx::Polygon) || le32(state, 76) != sizeof(gx::RenderRegisters)) fail("snapshot {}: the polygon records are {} and {} bytes, this build's are {} and {}: take the snapshot again", display(dir), le32(state, 68), le32(state, 76), sizeof(gx::Polygon), sizeof(gx::RenderRegisters));
    const u32 count = le32(state, 72);
    if (count > gx::kMaxPolygons) fail("snapshot {}: {} polygons", display(dir), count);
    const std::vector<u8> polygon_bytes = need(dir, "gx_polygons.bin", static_cast<size_t>(count) * sizeof(gx::Polygon));
    auto list = std::make_shared<std::vector<gx::Polygon>>(count);
    for (u32 i = 0; i < count; ++i) {
        const u8* record = polygon_bytes.data() + i * sizeof(gx::Polygon);
        static_assert(offsetof(gx::Polygon, degenerate) == offsetof(gx::Polygon, facing_view) + 5);
        for (size_t j = offsetof(gx::Polygon, facing_view); j <= offsetof(gx::Polygon, degenerate); ++j)
            if (record[j] > 1) fail("snapshot {}: invalid flag in polygon {}", display(dir), i);
        std::memcpy(&(*list)[i], record, sizeof(gx::Polygon));
        if (!valid_polygon((*list)[i])) fail("snapshot {}: invalid polygon {}", display(dir), i);
    }
    in.polygons3d = list;
    const std::vector<u8> reg_bytes = need(dir, "gx_render_regs.bin", sizeof(gx::RenderRegisters));
    std::memcpy(&in.regs3d, reg_bytes.data(), sizeof in.regs3d);
    if (in.regs3d.fog_shift > 15 || in.regs3d.fog_offset > 0xFFFE00 || in.regs3d.alpha_ref > 31)
        fail("snapshot {}: invalid 3D register value", display(dir));
    for (u8 density : in.regs3d.fog_density)
        if (density > 127) fail("snapshot {}: invalid fog density", display(dir));
    in.dispcapcnt = dispcapcnt;
    in.capture = (dispcapcnt >> 31) & 1;
    in.maps.assign(map_versions.size(), VramMap{});
    for (size_t i = 0; i < map_versions.size(); ++i)
        if (const std::string overlap = build_vram_map(map_versions[i].data(), in.maps[i]); !overlap.empty()) in.problems.push_back(overlap);
    return out;
}

}  // namespace ndogs::video
