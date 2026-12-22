// Tests of the internal resolution enhancement (scale_tests.h). At 1x the composer is held to the CPU reference (video/); these check what only exists above it.

#include "graphics/scale_tests.h"

#include <algorithm>
#include <cstdio>
#include <format>
#include <memory>
#include <string>
#include <vector>

#include "graphics/ppu_gpu.h"
#include "video/types.h"

namespace ndogs {

namespace {

constexpr u32 kGraphics3D = 0x10000 | 0x100 | 8;   // DISPCNT: the graphics screen, BG0 on, BG0 the 3D layer
constexpr u32 kRed = 0xFF0000FF, kBlue = 0xFFFF0000, kYellow = 0xFF00FBFB;   // the opaque 3D colours (31 widens to 63, 255) and the backdrop (31 widens to 62, 251)

struct Scene {
    video::FrameInput in;

    Scene() {
        in.own_vram();
        u8 vramcnt[9] = {0x83, 0, 0, 0x80};   // bank A: texture slot 0, bank D: LCDC (a capture's destination)
        build_vram_map(vramcnt, in.maps[0]);
        for (u32 y = 0; y < video::kHeight; ++y) in.line[0][y].w[video::kLwDispcnt] = kGraphics3D;
        in.palette_versions[0][0] = 0xFF, in.palette_versions[0][1] = 0x03;   // the backdrop: yellow
        in.regs3d.clear1 = 0x7C00 | (31u << 16);                              // the clear plane: opaque blue
    }
    // An upright rectangle, in sixteenths of a native pixel, as the geometry engine hands polygons over. The corners go from the top left down and round.
    gx::Polygon rectangle(s32 x0, s32 y0, s32 x1, s32 y1) const {
        gx::Polygon p;
        p.attr = 31u << 16, p.nverts = 4, p.vtop = 0, p.vbot = 2, p.ytop = y0 >> 4, p.ybot = y1 >> 4, p.xtop = x0 >> 4, p.xbot = x1 >> 4, p.facing_view = true;
        const s32 corner[4][2] = {{x0, y0}, {x0, y1}, {x1, y1}, {x1, y0}};
        for (int i = 0; i < 4; ++i) {
            gx::PolyVertex& v = p.v[i];
            v.hx = corner[i][0], v.hy = corner[i][1], v.x = v.hx >> 4, v.y = v.hy >> 4, v.w = 0x4000;
        }
        return p;
    }
    void draw(const gx::Polygon& p) { in.polygons3d = std::make_shared<const std::vector<gx::Polygon>>(1, p); }
};

// Composes one frame; the finer screens and their scale (1: the frame stayed native).
struct Finer {
    u32 scale = 1;
    std::vector<u32> screens;
    u32 at(u32 x, u32 y) const { return screens[y * 256 * scale + x]; }   // the top screen
};
class Runner {
public:
    Runner(bool validation, u32 scale) : gpu_(GpuOptions{validation, scale, scale}) {
        for (u32 p = 0; p < video::kVramBytes / 4096; ++p) pages_.push_back(p);
    }
    Finer render(const Scene& s, video::FrameOutput* native = nullptr) {
        gpu_.render(s.in, ++frame_, pages_, native);
        Finer f;
        f.scale = gpu_.read_finer_screens(f.screens);
        return f;
    }

private:
    GpuComposer gpu_;
    std::vector<u32> pages_;
    u64 frame_ = 0;
};

// The longest run of equal pixels in a series.
template <class At>
u32 longest_run(u32 count, At at) {
    u32 longest = 0, run = 0;
    for (u32 i = 0; i < count; ++i) {
        run = i && at(i) == at(i - 1) ? run + 1 : 1;
        longest = std::max(longest, run);
    }
    return longest;
}

}  // namespace

void internal_resolution_tests(bool validation, const CheckFn& check) {
    for (u32 scale = 2; scale <= 4; ++scale) {
        Runner gpu(validation, scale);
        auto report = [&](const std::string& name, const std::string& failure) {
            if (!failure.empty()) std::fprintf(stderr, "internal resolution %ux, '%s': %s\n", scale, name.c_str(), failure.c_str());
            check(std::format("internal resolution {}x: {}", scale, name), failure.empty());
        };
        // BG0HOFS scrolls the finer image by whole native pixels; the bar begins half a native pixel in, which only the finer image can show. The first finer pixel of each native one is the native
        // image's.
        for (const u32 hofs : {0u, 64u, 320u, 511u}) {
            const s32 bar = hofs == 320 ? 10 * 16 + 8 : 100 * 16 + 8;
            Scene s;
            gx::Polygon p = s.rectangle(bar, 0, bar + 160, 192 * 16);
            for (gx::PolyVertex& v : p.v) v.r = 511;
            s.draw(p);
            for (u32 y = 0; y < video::kHeight; ++y) s.in.line[0][y].w[video::kLwBgOfs] = hofs;
            video::FrameOutput native;
            const Finer f = gpu.render(s, &native);
            std::string failure;
            if (f.scale != scale) failure = std::format("composed at {}x", f.scale);
            for (u32 y = 0; y < 192 * f.scale && failure.empty(); y += 7)
                for (u32 x = 0; x < 256 * f.scale && failure.empty(); ++x) {
                    const u32 column = (x + hofs * scale) % (512 * scale), first = static_cast<u32>(bar) * scale / 16;
                    const u32 want = column >= 256 * scale ? kYellow : column >= first && column < first + 10 * scale ? kRed : kBlue;
                    if (f.at(x, y) != want) failure = std::format("({}, {}) is 0x{:08x}, not 0x{:08x}", x, y, f.at(x, y), want);
                }
            for (u32 y = 0; y < 192 && failure.empty(); ++y)
                for (u32 x = 0; x < 256 && failure.empty(); ++x)
                    if (f.at(x * scale, y * scale) != native.screen[0][y * 256 + x]) failure = std::format("the finer pixel at native ({}, {}) is not the native one", x, y);
            report(std::format("the 3D layer scrolled by BG0HOFS {}", hofs), failure);
        }
        // Lines with the LCDs off (POWCNT1 bit 0) are black in the finer screens too, where the 3D layer fills them, and lines with forced blank (DISPCNT bit 7) are white.
        {
            Scene s;
            for (u32 y = 50; y < 60; ++y) s.in.powcnt1[y] = 0x820E;
            for (u32 y = 55; y < 70; ++y) s.in.line[0][y].w[video::kLwDispcnt] |= 0x80;
            const Finer f = gpu.render(s);
            std::string failure;
            if (f.scale != scale) failure = std::format("composed at {}x", f.scale);
            for (u32 y = 0; y < 192 * f.scale && failure.empty(); ++y) {
                const u32 line = y / f.scale, want = line >= 50 && line < 60 ? 0xFF000000u : line >= 60 && line < 70 ? 0xFFFFFFFFu : kBlue;
                if (f.at(100, y) != want) failure = std::format("line {} is 0x{:08x}, not 0x{:08x}", y, f.at(100, y), want);
            }
            report("dark LCDs and forced blank", failure);
        }
        // A texture of 1,024 different texels across the whole screen, seen with W 1:4: at the end with the smaller W it takes `scale` finer pixels to cross a texel along X and 3/4 of that along Y, so no
        // texel may last longer. With the hardware's 256 and 512 steps of the perspective factor a texel lasted up to four times and twice as long.
        for (const bool along_y : {false, true}) {
            Scene s;
            for (u32 i = 0; i < 1024 * 8; ++i) {
                const u32 texel = 0x8000 | (along_y ? i / 8 : i % 1024);
                s.in.vram_own[i * 2] = static_cast<u8>(texel), s.in.vram_own[i * 2 + 1] = static_cast<u8>(texel >> 8);
            }
            gx::Polygon p = s.rectangle(0, 0, 256 * 16, 192 * 16);
            p.texparam = (7u << 26) | (along_y ? 7u << 23 : 7u << 20);   // direct colour, 1,024 texels along the axis and 8 across
            for (gx::PolyVertex& v : p.v) {
                const bool far_end = along_y ? v.y != 0 : v.x != 0;
                v.r = v.g = v.b = 511;
                v.w = far_end ? 0x8000 : 0x2000;
                (along_y ? v.t : v.s) = far_end ? 1024 * 16 : 0;
            }
            s.in.regs3d.dispcnt = 1;   // texture mapping
            s.draw(p);
            const Finer f = gpu.render(s);
            std::string failure;
            if (f.scale != scale) failure = std::format("composed at {}x", f.scale);
            else {
                const u32 run = along_y ? longest_run(192 * scale, [&](u32 i) { return f.at(100, i); }) : longest_run(256 * scale, [&](u32 i) { return f.at(i, 100); });
                const u32 most = along_y ? (3 * scale + 3) / 4 : scale;
                if (run > most) failure = std::format("a texel lasts {} finer pixels, at most {} expected", run, most);
            }
            report(along_y ? "a wide polygon's texture is as fine as its pixels along Y" : "a wide polygon's texture is as fine as its pixels along X", failure);
        }
        // Dual-screen 3D: while captures of the 3D layer run (every frame or every other one) the 3D is native, so that the live and the captured image match, and it changes back once.
        {
            Scene plain, capturing, source_b;
            capturing.in.capture = source_b.in.capture = true;
            capturing.in.dispcapcnt = 0x80000000u | (3u << 20) | (3u << 16) | 16;   // the graphics screen into bank D
            source_b.in.dispcapcnt = capturing.in.dispcapcnt | (1u << 29) | (1u << 25);
            source_b.in.mmem.assign(video::kWidth * video::kHeight, 0);
            std::string failure, scales;
            auto expect = [&](const Scene& s, bool finer) {
                const u32 got = gpu.render(s).scale;
                scales += std::format("{} ", got);
                if (got != (finer ? scale : 1) && failure.empty()) failure = std::format("scales by frame: {}<- wrong", scales);
            };
            for (int i = 0; i < 2; ++i) expect(plain, true);
            for (int i = 0; i < 3; ++i) expect(capturing, false);
            for (int i = 0; i < 3; ++i) expect(plain, false), expect(capturing, false);
            u32 frames = 0;
            while (frames < 60 && gpu.render(plain).scale == 1) ++frames;
            if (frames == 60 && failure.empty()) failure = "still native 60 frames after the last capture";
            for (int i = 0; i < 4; ++i) expect(plain, true);
            expect(source_b, true);   // a capture without the engine's own image shows no 3D
            report("3D stays native while the game captures it for the other screen", failure);
        }
    }
}

}  // namespace ndogs
