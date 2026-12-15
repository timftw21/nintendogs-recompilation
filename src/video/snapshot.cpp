#include "video/snapshot.h"

#include <array>
#include <cstring>

#include "common/file.h"
#include "video/frontend.h"

namespace ndogs::video {

namespace {

std::vector<u8> need(const std::filesystem::path& dir, const std::string& name, size_t bytes) {
    std::vector<u8> v = read_file(dir / name);
    if (v.size() != bytes) fail("snapshot {}: {} has {} bytes, {} expected", display(dir), name, v.size(), bytes);
    return v;
}
u32 le32(const std::vector<u8>& v, size_t at) { return v[at] | (v[at + 1] << 8) | (v[at + 2] << 16) | (static_cast<u32>(v[at + 3]) << 24); }
u64 le64(const std::vector<u8>& v, size_t at) { return le32(v, at) | (static_cast<u64>(le32(v, at + 4)) << 32); }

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
    const std::vector<u8> log_bytes = read_file(dir / "display_writes.bin");
    if (log_bytes.size() % sizeof(RegWrite)) fail("snapshot {}: display_writes.bin is not a whole number of records", display(dir));
    std::vector<RegWrite> log(log_bytes.size() / sizeof(RegWrite));
    if (!log.empty()) std::memcpy(log.data(), log_bytes.data(), log_bytes.size());
    out.log_writes = static_cast<u32>(log.size());
    WindowLatch latch;
    latch.active[0] = state[44], latch.active[1] = state[45];
    u8 vramcnt[9];
    std::memcpy(vramcnt, &state[56], 9);
    u16 powcnt1 = static_cast<u16>(state[66] | (state[67] << 8));
    u32 dispcapcnt = 0;
    std::vector<std::array<u8, 9>> map_versions;
    build_line_regs(base, log, latch, in.line, dispcapcnt, powcnt1, vramcnt, in.problems, map_versions, in.map_version);
    // The 3D engine's polygon list and registers.
    if (le32(state, 68) != sizeof(gx::Polygon) || le32(state, 76) != sizeof(gx::RenderRegisters)) fail("snapshot {}: the polygon records are {} and {} bytes, this build's are {} and {}: take the snapshot again", display(dir), le32(state, 68), le32(state, 76), sizeof(gx::Polygon), sizeof(gx::RenderRegisters));
    const u32 count = le32(state, 72);
    if (count > gx::kMaxPolygons) fail("snapshot {}: {} polygons", display(dir), count);
    const std::vector<u8> polygon_bytes = need(dir, "gx_polygons.bin", static_cast<size_t>(count) * sizeof(gx::Polygon));
    auto list = std::make_shared<std::vector<gx::Polygon>>(count);
    if (count) std::memcpy(list->data(), polygon_bytes.data(), polygon_bytes.size());
    in.polygons3d = list;
    const std::vector<u8> reg_bytes = need(dir, "gx_render_regs.bin", sizeof(gx::RenderRegisters));
    std::memcpy(&in.regs3d, reg_bytes.data(), sizeof in.regs3d);
    in.powcnt1 = powcnt1;
    in.dispcapcnt = dispcapcnt;
    in.capture = (dispcapcnt >> 31) & 1;
    in.maps.assign(map_versions.size(), VramMap{});
    for (size_t i = 0; i < map_versions.size(); ++i)
        if (const std::string overlap = build_vram_map(map_versions[i].data(), in.maps[i]); !overlap.empty()) in.problems.push_back(overlap);
    return out;
}

}  // namespace ndogs::video
