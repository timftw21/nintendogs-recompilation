// Tests of the 3D pipeline (raster_tests.h). The geometry expectations are worked out by hand from GBATEK (DS 3D Matrix Commands, DS 3D Geometry Commands, DS 3D Test commands) and,
// for the lighting, from melonDS's integer widths (named at the case); the rasteriser's from GBATEK's rules. The differential test compares two renderers on random scenes.

#include "video/raster_tests.h"

#include <cstdio>
#include <cstring>
#include <format>
#include <memory>

#include "video/frontend.h"
#include "video/gx.h"
#include "video/ppu_reference.h"
#include "video/rasterizer.h"

namespace ndogs::video {

namespace {

using gx::GeometryEngine;

struct G {
    GeometryEngine e;
    void cmd(u8 id, std::initializer_list<u32> p = {}) {
        u32 params[34] = {};
        size_t i = 0;
        for (u32 v : p) params[i++] = v;
        e.command(id, params);
    }
    void vtx(int x, int y, int z) { cmd(0x23, {static_cast<u32>(static_cast<u16>(x)) | (static_cast<u32>(static_cast<u16>(y)) << 16), static_cast<u32>(static_cast<u16>(z))}); }
    void identity_all() {
        for (u32 mode = 0; mode < 3; ++mode) cmd(0x10, {mode}), cmd(0x15);
        cmd(0x10, {1});
    }
    gx::Frame3D swap(u32 attributes = 0) {
        cmd(0x50, {attributes});
        gx::Frame3D f;
        e.do_swap(f);
        return f;
    }
};

struct Checks {
    std::string failures;
    void eq(const std::string& what, s64 got, s64 want) {
        if (got != want) failures += std::format("{}: got {}, want {}; ", what, got, want);
    }
    void yes(const std::string& what, bool ok) {
        if (!ok) failures += what + "; ";
    }
};

void report(const CheckFn& check, const std::string& name, const Checks& c) {
    if (!c.failures.empty()) std::fprintf(stderr, "geometry case '%s': %s\n", name.c_str(), c.failures.c_str());
    check("3D geometry: " + name, c.failures.empty());
}

constexpr int kOne = 0x1000;

}  // namespace

void geometry_known_answer_tests(const CheckFn& check) {
    // ---- matrices (GBATEK, DS 3D Matrix Commands: 20.12 fixed point, M = operand * M, each sum shifted right by 12)
    {
        G g;
        g.identity_all();
        g.cmd(0x1C, {static_cast<u32>(kOne), static_cast<u32>(2 * kOne), static_cast<u32>(3 * kOne)});
        const s32* m = g.e.position_matrix();
        Checks c;
        c.eq("translation row", m[12], kOne), c.eq("y", m[13], 2 * kOne), c.eq("z", m[14], 3 * kOne), c.eq("w", m[15], kOne), c.eq("m00", m[0], kOne);
        report(check, "MTX_TRANS on the identity fills the translation row", c);
    }
    {
        G g;
        g.identity_all();
        g.cmd(0x1B, {static_cast<u32>(2 * kOne), static_cast<u32>(2 * kOne), static_cast<u32>(2 * kOne)});
        g.cmd(0x1C, {static_cast<u32>(kOne), 0, 0});
        const s32* m = g.e.position_matrix();
        Checks c;
        c.eq("m00 scaled", m[0], 2 * kOne), c.eq("m55 scaled", m[5], 2 * kOne), c.eq("m10 scaled", m[10], 2 * kOne), c.eq("w untouched", m[15], kOne);
        c.eq("a translation after a scale is scaled: 1.0 * 2.0", m[12], 2 * kOne);
        report(check, "MTX_SCALE then MTX_TRANS: the translation goes through the matrix (M = T * M)", c);
    }
    {
        G g;
        g.identity_all();
        u32 diag[16] = {};
        diag[0] = 2 * kOne, diag[5] = 3 * kOne, diag[10] = 4 * kOne, diag[15] = kOne;
        g.e.command(0x16, diag);   // (one command per call: the engine takes the whole parameter list)
        u32 t[16] = {};
        t[0] = t[5] = t[10] = t[15] = kOne;
        t[12] = t[13] = t[14] = kOne;
        g.e.command(0x18, t);
        const s32* m = g.e.position_matrix();
        Checks c;
        c.eq("row 3 x: 1.0 * 2.0", m[12], 2 * kOne), c.eq("row 3 y: 1.0 * 3.0", m[13], 3 * kOne), c.eq("row 3 z: 1.0 * 4.0", m[14], 4 * kOne), c.eq("row 3 w", m[15], kOne);
        report(check, "MTX_LOAD_4x4 then MTX_MULT_4x4 with a translation matrix", c);
    }
    {
        G g;
        g.identity_all();
        u32 p[12] = {};
        p[0] = p[4] = p[8] = kOne;
        p[9] = 5 * kOne;   // translation x
        g.e.command(0x17, p);   // MTX_LOAD_4x3
        Checks c;
        c.eq("the fourth column is (0, 0, 0, 1.0)", g.e.position_matrix()[15], kOne), c.eq("m3", g.e.position_matrix()[3], 0), c.eq("translation x", g.e.position_matrix()[12], 5 * kOne);
        u32 q[12] = {};
        q[0] = q[4] = q[8] = kOne;
        q[9] = kOne;
        g.e.command(0x19, q);   // MTX_MULT_4x3: translate by 1 more: 5 + 1
        c.eq("MTX_MULT_4x3 adds the translations", g.e.position_matrix()[12], 6 * kOne);
        u32 s9[9] = {};
        s9[0] = s9[4] = s9[8] = 2 * kOne;
        g.e.command(0x1A, s9);   // MTX_MULT_3x3 scale 2: the translation row is left alone
        c.eq("MTX_MULT_3x3 leaves the translation row", g.e.position_matrix()[12], 6 * kOne), c.eq("and scales the rotation rows", g.e.position_matrix()[0], 2 * kOne);
        report(check, "MTX_LOAD_4x3, MTX_MULT_4x3 and MTX_MULT_3x3", c);
    }
    {   // stacks (GBATEK, DS 3D Matrix Stack)
        G g;
        g.identity_all();
        Checks c;
        g.cmd(0x11);
        g.cmd(0x1C, {static_cast<u32>(kOne), 0, 0});
        c.eq("pushing moves the pointer", g.e.position_stack_level(), 1);
        g.cmd(0x12, {1});
        c.eq("popping one entry restores the matrix", g.e.position_matrix()[12], 0), c.eq("and the pointer", g.e.position_stack_level(), 0);
        c.yes("no error yet", !g.e.stack_error());
        for (int i = 0; i < 31; ++i) g.cmd(0x11);
        c.yes("31 pushes (entries 0-30) are valid", !g.e.stack_error());
        g.cmd(0x11);
        c.yes("the 32nd push overflows the stack: GXSTAT bit 15", g.e.stack_error());
        g.e.clear_stack_error();
        c.yes("writing 1 to GXSTAT bit 15 clears the error", !g.e.stack_error());
        report(check, "the position stack: push, pop, 31 entries, overflow error", c);
    }
    {
        G g;
        Checks c;
        g.cmd(0x10, {0});
        g.cmd(0x11);
        c.eq("the projection stack has one entry: the level shows 1", g.e.projection_stack_level(), 1);
        c.yes("one push is fine", !g.e.stack_error());
        g.cmd(0x11);
        c.yes("a second push without a pop is an error", g.e.stack_error());
        report(check, "the projection stack is one entry deep", c);
    }
    {
        G g;
        g.identity_all();
        g.cmd(0x1C, {static_cast<u32>(3 * kOne), 0, 0});
        g.cmd(0x13, {5});   // MTX_STORE 5
        g.cmd(0x15);
        g.cmd(0x14, {5});   // MTX_RESTORE 5
        Checks c;
        c.eq("restored translation", g.e.position_matrix()[12], 3 * kOne);
        g.cmd(0x13, {31});
        c.yes("MTX_STORE of entry 31 is an error", g.e.stack_error());
        report(check, "MTX_STORE and MTX_RESTORE address the stack directly; 31 overflows", c);
    }
    {   // mode 2: the vector matrix follows the position matrix, scale excepted
        G g;
        g.identity_all();
        g.cmd(0x10, {2});
        g.cmd(0x15);
        g.cmd(0x1C, {static_cast<u32>(kOne), 0, 0});
        g.cmd(0x1B, {static_cast<u32>(2 * kOne), static_cast<u32>(2 * kOne), static_cast<u32>(2 * kOne)});
        Checks c;
        c.eq("the position matrix is scaled", g.e.position_matrix()[0], 2 * kOne);
        c.eq("the vector matrix is not", g.e.vector_matrix()[0], kOne);
        c.eq("the vector matrix did follow the translate", g.e.vector_matrix()[12], kOne);
        report(check, "mode 2 (position and vector): the vector matrix follows every operation except scale", c);
    }
    {   // the clip matrix is the projection times the position matrix
        G g;
        g.cmd(0x10, {0});
        g.cmd(0x15);
        g.cmd(0x1C, {static_cast<u32>(kOne), 0, 0});
        g.cmd(0x10, {1});
        g.cmd(0x15);
        g.cmd(0x1B, {static_cast<u32>(2 * kOne), static_cast<u32>(kOne), static_cast<u32>(kOne)});
        const s32* clip = g.e.clip_matrix();
        Checks c;
        // a row vector times (position * projection): the vertex is scaled by 2 in x first, then translated by 1: x' = 2x + 1
        c.eq("clip m00", clip[0], 2 * kOne), c.eq("clip translation x", clip[12], kOne), c.eq("clip m55", clip[5], kOne);
        report(check, "CLIPMTX_RESULT: the position matrix through the projection matrix", c);
    }
    // ---- the test commands (GBATEK, DS 3D Test commands)
    {
        G g;
        g.identity_all();
        g.cmd(0x71, {static_cast<u32>(kOne) | (static_cast<u32>(2 * kOne) << 16), static_cast<u32>(3 * kOne)});
        Checks c;
        c.eq("POS_TEST x", g.e.pos_result()[0], kOne), c.eq("y", g.e.pos_result()[1], 2 * kOne), c.eq("z", g.e.pos_result()[2], 3 * kOne), c.eq("w", g.e.pos_result()[3], kOne);
        report(check, "POS_TEST through identity matrices returns the vertex with W = 1.0", c);
    }
    {
        G g;
        g.identity_all();
        g.cmd(0x72, {0x100u});   // x = 0x100 in 1.0.9 (0.5)
        Checks c;
        c.eq("VEC_TEST 0.5 through the identity", g.e.vec_result()[0], 0x800), c.eq("y", g.e.vec_result()[1], 0), c.eq("z", g.e.vec_result()[2], 0);
        g.cmd(0x72, {0x200u << 10});   // y = 0x200 = -1.0 (sign bit of a 10-bit field)
        c.eq("a negative component is sign extended to 16 bits", g.e.vec_result()[1] & 0xFFFF, 0xF000);
        report(check, "VEC_TEST: 1.0.9 in, 1.3.12 out", c);
    }
    {
        G g;
        g.identity_all();
        g.cmd(0x70, {0u, 0u | (0x800u << 16) | 0u, 0x800u | (0x800u << 16)});   // a box at the origin, 0.5 on each side
        Checks c;
        c.yes("a box inside the view volume tests true", g.e.box_test_result());
        g.cmd(0x70, {static_cast<u32>(5 * kOne), static_cast<u32>(kOne), static_cast<u32>(kOne) | (static_cast<u32>(kOne) << 16)});   // x = 5.0, y = 0, z = 0 (p1 = z | w << 16)
        g.cmd(0x70, {static_cast<u32>(5 * kOne), 0u | (static_cast<u32>(kOne) << 16), static_cast<u32>(kOne) | (static_cast<u32>(kOne) << 16)});
        c.yes("a box far to the right tests false", !g.e.box_test_result());
        report(check, "BOX_TEST: inside the view volume and outside it", c);
    }
    // ---- lighting (GBATEK, DS 3D Lighting; the integer widths are melonDS GPU3D.cpp CalculateLighting)
    {
        G g;
        g.identity_all();
        g.cmd(0x29, {1u});   // light 0 on
        g.cmd(0x33, {0x7FFFu});   // light 0 colour white
        g.cmd(0x30, {(31u << 16) | (31u << 21) | (31u << 26)});   // ambient white, diffuse 0
        g.cmd(0x31, {0u});
        g.cmd(0x40, {0});   // BEGIN: the polygon attributes are taken here
        g.cmd(0x21, {0u});
        Checks c;
        // ambient: (MatAmbient << 9) * LightColor = (31 << 9) * 31 = 492032; >> 14 = 30
        c.eq("ambient 31 times light 31", g.e.current_vertex_color(0), 30);
        g.cmd(0x31, {(2u << 16) | (2u << 21) | (2u << 26)});   // emission 2 adds 2 << 14 before the shift
        g.cmd(0x21, {0u});
        c.eq("plus emission 2", g.e.current_vertex_color(0), 31);
        report(check, "lighting: ambient and emission, clamped at 31", c);
    }
    {
        G g;
        g.identity_all();
        g.cmd(0x29, {1u});
        g.cmd(0x33, {0x7FFFu});
        g.cmd(0x30, {31u | (31u << 5) | (31u << 10)});   // diffuse white, ambient 0
        g.cmd(0x31, {0u});
        g.cmd(0x32, {static_cast<u32>(0x201u << 20)});   // light 0 direction (0, 0, -511): z = 0x201 sign extended? see below
        g.cmd(0x40, {0});
        Checks c;
        // The direction field z = bits 20-29: 0x201 is -511 as a 10-bit number. The light vector becomes (0, 0, 511) through the identity vector matrix.
        g.cmd(0x21, {511u << 20});   // normal (0, 0, 511)
        // normal through the vector matrix: 511; dot = (511 * 511) >> 9 = 509; diffuse = (31 * 31 * 509) & 0xFFFFF = 489149; >> 14 = 29
        c.eq("diffuse white light on a normal facing it", g.e.current_vertex_color(0), 29);
        g.cmd(0x21, {0x201u << 20});   // the opposite normal: dot is negative, no diffuse, no ambient: black
        c.eq("a normal facing away is not lit", g.e.current_vertex_color(0), 0);
        report(check, "lighting: diffuse (dot product cut to 11 bits, products to 20)", c);
    }
    // ---- vertices and polygons (GBATEK, DS 3D Geometry Commands)
    {
        G g;
        g.identity_all();
        g.cmd(0x29, {0xC0u | (31u << 16)});   // both faces
        Checks c;
        g.cmd(0x40, {0});
        g.vtx(-kOne / 2, -kOne / 2, 0), g.vtx(kOne / 2, -kOne / 2, 0), g.vtx(0, kOne / 2, 0);
        c.eq("one triangle", g.e.polygon_count(), 1), c.eq("three vertices", g.e.vertex_count(), 3);
        g.cmd(0x40, {1});
        g.vtx(-kOne / 2, -kOne / 2, 0), g.vtx(kOne / 2, -kOne / 2, 0), g.vtx(kOne / 2, kOne / 2, 0), g.vtx(-kOne / 2, kOne / 2, 0);
        c.eq("a quad adds one polygon", g.e.polygon_count(), 2), c.eq("and four vertices", g.e.vertex_count(), 7);
        g.cmd(0x40, {2});
        for (int i = 0; i < 5; ++i) g.vtx(-kOne / 2 + i * kOne / 8, (i & 1) ? kOne / 2 : -kOne / 2, 0);
        c.eq("a triangle strip of five vertices makes three triangles", g.e.polygon_count(), 5);
        c.eq("sharing two vertices each, so three new vertices after the first three: 5 more", g.e.vertex_count(), 12);
        g.cmd(0x40, {3});
        for (int i = 0; i < 6; ++i) g.vtx(-kOne / 2 + (i / 2) * kOne / 4, (i & 1) ? kOne / 2 : -kOne / 2, 0);
        c.eq("a quad strip of six vertices makes two quads", g.e.polygon_count(), 7), c.eq("with four and two new vertices", g.e.vertex_count(), 18);
        report(check, "primitive assembly: triangles, quads, strips (vertices are shared in strips)", c);
    }
    {
        G g;
        g.identity_all();
        Checks c;
        u32 drawn[4] = {};   // bit 0 original winding, bit 1 mirrored
        const u32 attrs[4] = {0u, 1u << 6, 1u << 7, (1u << 6) | (1u << 7)};
        for (int a = 0; a < 4; ++a) {
            for (int mirror = 0; mirror < 2; ++mirror) {
                g.cmd(0x29, {attrs[a] | (31u << 16)});
                g.cmd(0x40, {0});
                const u32 before = g.e.polygon_count();
                g.vtx(-kOne / 2, -kOne / 2, 0);
                if (mirror) g.vtx(0, kOne / 2, 0), g.vtx(kOne / 2, -kOne / 2, 0);
                else g.vtx(kOne / 2, -kOne / 2, 0), g.vtx(0, kOne / 2, 0);
                if (g.e.polygon_count() != before) drawn[a] |= 1u << mirror;
            }
        }
        c.eq("neither facing bit: nothing is drawn", drawn[0], 0);
        c.eq("back only draws the mirrored triangle", drawn[1], 2);
        c.eq("front only draws the original triangle", drawn[2], 1);
        c.eq("both windings", drawn[3], 3);
        report(check, "culling by the render-back (bit 6) and render-front (bit 7) polygon attributes", c);
    }
    {   // clipping against the view volume (the hardware's interpolation of the new vertices)
        const s32 in[3][4] = {{-2 * kOne, -kOne / 2, 0, kOne}, {kOne / 2, -kOne / 2, 0, kOne}, {0, kOne / 2, 0, kOne}};
        s32 out[10][4];
        Checks c;
        const int n = gx::clip_polygon_for_test(in, 3, false, out);
        c.eq("a triangle crossing the left plane clips to four vertices", n, 4);
        bool on_plane = false;
        for (int i = 0; i < n; ++i) {
            if (out[i][0] < -out[i][3]) c.yes("no vertex left of the plane", false);
            if (out[i][0] == -out[i][3] && out[i][1] == -kOne / 2) on_plane = true;
        }
        c.yes("the new vertex on the plane has y = -0.5 (the edge is horizontal)", on_plane);
        bool middle = false;
        for (int i = 0; i < n; ++i)
            if (out[i][0] == -kOne && out[i][1] == 0 && out[i][3] == kOne) middle = true;
        c.yes("the other new vertex is at (-1, 0): halfway up the slanted edge", middle);
        const s32 far_in[3][4] = {{0, 0, 2 * kOne, kOne}, {kOne / 2, 0, 0, kOne}, {0, kOne / 2, 0, kOne}};
        c.eq("a polygon crossing the far plane is dropped without attribute bit 12", gx::clip_polygon_for_test(far_in, 3, false, out), 0);
        c.yes("and drawn, clipped, with it", gx::clip_polygon_for_test(far_in, 3, true, out) >= 3);
        report(check, "the clipper: new vertices on the plane, far-plane rule", c);
    }
    {   // the viewport transform: screen = (clip + w) * size / (2 w) + origin, Y upside down
        G g;
        g.identity_all();
        g.cmd(0x29, {0xC0u | (31u << 16)});
        g.cmd(0x40, {0});
        g.vtx(0, 0, 0), g.vtx(kOne - 1, 0, 0), g.vtx(0, kOne - 1, 0);
        const gx::Frame3D f = g.swap();
        Checks c;
        c.eq("one polygon", static_cast<s64>(f.polygons.size()), 1);
        if (!f.polygons.empty()) {
            const gx::Polygon& p = f.polygons[0];
            c.eq("the origin is the centre: x", p.v[0].x, 128), c.eq("y", p.v[0].y, 96);
            c.eq("a vertex 1.0 to the right (just below it) is at the right edge: x", p.v[1].x, 255);
            c.eq("a vertex 1.0 up (just below it) is at the top: y", p.v[2].y, 0);
        }
        report(check, "the viewport transform (default viewport 0,0 to 255,191)", c);
    }
    {
        G g;
        g.identity_all();
        g.cmd(0x60, {0u | (0u << 8) | (127u << 16) | (95u << 24)});   // x 0-127, y 0-95: the bottom-left quarter (the viewport's Y is counted from the bottom, like OpenGL's)
        g.cmd(0x29, {0xC0u | (31u << 16)});
        g.cmd(0x40, {0});
        g.vtx(0, 0, 0), g.vtx(kOne - 1, 0, 0), g.vtx(0, kOne - 1, 0);
        const gx::Frame3D f = g.swap();
        Checks c;
        if (!f.polygons.empty()) c.eq("with a 128x96 viewport at the bottom left the centre is at (64, 144)", f.polygons[0].v[0].x * 1000 + f.polygons[0].v[0].y, 64 * 1000 + 144);
        else c.yes("a polygon", false);
        report(check, "VIEWPORT: the Y coordinates are counted from the bottom of the screen", c);
    }
    {   // texture coordinates
        G g;
        g.identity_all();
        g.cmd(0x10, {3});
        g.cmd(0x1B, {static_cast<u32>(2 * kOne), static_cast<u32>(2 * kOne), static_cast<u32>(kOne)});
        g.cmd(0x10, {1});
        g.cmd(0x2A, {1u << 30});   // texture coordinate source 1: TexCoord through the texture matrix
        g.cmd(0x22, {0x100u | (0x200u << 16)});
        g.cmd(0x29, {0xC0u | (31u << 16)});
        g.cmd(0x40, {0});
        g.vtx(0, 0, 0), g.vtx(kOne / 2, 0, 0), g.vtx(0, kOne / 2, 0);
        const gx::Frame3D f = g.swap();
        Checks c;
        if (!f.polygons.empty()) c.eq("TexCoord (0x100, 0x200) times a scale of 2.0", f.polygons[0].v[0].s * 0x10000 + f.polygons[0].v[0].t, 0x200 * 0x10000 + 0x400);
        else c.yes("a polygon", false);
        report(check, "texture coordinate transformation (mode 1)", c);
    }
    {   // polygon RAM limit
        G g;
        g.identity_all();
        g.cmd(0x29, {0xC0u | (31u << 16)});
        g.cmd(0x40, {0});
        for (int i = 0; i < 2100; ++i) g.vtx(-kOne / 2, -kOne / 2, 0), g.vtx(kOne / 2, -kOne / 2, 0), g.vtx(0, kOne / 2, 0);
        Checks c;
        c.eq("the list holds 2048 polygons", g.e.polygon_count(), 2048);
        c.yes("the overflow is flagged (DISP3DCNT bit 13)", g.e.ram_overflowed());
        report(check, "polygon RAM holds 2048 polygons, the rest are dropped", c);
    }
    {   // the swap: opaque first, Y-sorted
        G g;
        g.identity_all();
        Checks c;
        auto tri = [&](u32 alpha, int ytop, int ybot) {
            g.cmd(0x29, {0xC0u | (alpha << 16)});
            g.cmd(0x40, {0});
            g.vtx(-kOne / 4, ybot, 0), g.vtx(kOne / 4, ybot, 0), g.vtx(0, ytop, 0);
        };
        tri(31, kOne / 2, -kOne / 4);   // opaque, high on screen... submitted first
        tri(15, kOne / 4, -kOne / 2);   // translucent, lower bottom Y
        tri(31, kOne / 4, -kOne / 2);   // opaque, lower
        const gx::Frame3D f = g.swap(0);
        c.eq("three polygons", static_cast<s64>(f.polygons.size()), 3);
        if (f.polygons.size() == 3) {
            c.yes("opaque polygons come first", !f.polygons[0].translucent && !f.polygons[1].translucent && f.polygons[2].translucent);
            c.yes("opaque polygons are sorted by bottom Y (higher on screen = smaller Y first)", f.polygons[0].ybot <= f.polygons[1].ybot);
        }
        report(check, "SWAP_BUFFERS: opaque before translucent, Y-sorted", c);
    }
}

// ---- the rasteriser's known answers

namespace {

struct Scene {
    FrameInput in;
    G g;
    Scene() {
        in.own_vram();
        std::memset(in.maps[0].page, 0xFF, sizeof in.maps[0].page);
        for (u32 y = 0; y < kHeight; ++y) in.line[0][y].w[kLwDispcnt] = 0x10000 | 0x100 | 8;   // graphics, BG0 = the 3D layer
        in.regs3d.clear1 = 0x00000000;   // black, alpha 0: transparent
        in.regs3d.clear2 = 0x7FFF;
        g.identity_all();
    }
    void finish(u32 swap_attr = 0) {
        gx::Frame3D f = g.swap(swap_attr);
        in.polygons3d = std::make_shared<const std::vector<gx::Polygon>>(std::move(f.polygons));
    }
    void tri(u32 attr, u32 color, int x0, int y0, int x1, int y1, int x2, int y2, int z = 0) {
        g.cmd(0x29, {attr});
        g.cmd(0x20, {color});
        g.cmd(0x40, {0});
        g.vtx(x0, y0, z), g.vtx(x1, y1, z), g.vtx(x2, y2, z);
    }
};

u32 pix3d(const FrameOutput& o, u32 x, u32 y) { return o.render3d[y * 256 + x]; }
constexpr u32 k5Red = 0x001F, k5Green = 0x03E0, k5Blue = 0x7C00;
// The 3D engine widens a 5-bit colour as (c << 1) + 1 (0 stays 0); a vertex colour goes through 9 bits: (c << 4) + 0xF, then >> 3 at the pixel: 31 -> 511 -> 63.
constexpr u32 px3(u32 r, u32 g, u32 b, u32 a) { return r | (g << 8) | (b << 16) | (a << 24); }

}  // namespace

void raster_known_answer_tests(const std::string& renderer, const VideoRenderer& render, const CheckFn& check) {
    auto run = [&](const std::string& name, Scene& s, const std::function<void(const FrameOutput&, Checks&)>& verify) {
        FrameOutput out;
        render(s.in, out);
        Checks c;
        if (!out.problems.empty() || out.render3d.size() != kWidth * kHeight) c.yes("the frame has a complete 3D image", false);
        else verify(out, c);
        if (!c.failures.empty() && renderer != "control") std::fprintf(stderr, "3D case '%s' [%s]: %s\n", name.c_str(), renderer.c_str(), c.failures.c_str());
        check(std::format("3D rasteriser {}: {}", renderer, name), c.failures.empty());
    };
    constexpr int kH = 0x800;
    {
        Scene s;
        s.tri((31u << 16) | 0xC0, k5Red, -kH, -kH, kH, -kH, 0, kH);
        s.finish();
        run("a flat triangle covers its interior with the vertex colour and nothing outside", s, [](const FrameOutput& o, Checks& c) {
            c.eq("inside", pix3d(o, 128, 110), px3(63, 0, 0, 31));
            c.eq("outside: the clear colour has alpha 0", pix3d(o, 5, 5) >> 24, 0);
            c.eq("above the apex", pix3d(o, 128, 40) >> 24, 0);
        });
    }
    {
        Scene s;
        s.tri((31u << 16) | 0xC0, k5Red, -kH, -kH, kH, -kH, 0, kH, 0x400);    // far
        s.tri((31u << 16) | 0xC0, k5Blue, -kH, -kH, kH, -kH, 0, kH, 0);       // near, submitted later
        s.finish();
        run("depth ordering: the nearer polygon wins whatever the submission order", s, [](const FrameOutput& o, Checks& c) { c.eq("near over far", pix3d(o, 128, 110), px3(0, 0, 63, 31)); });
    }
    {
        Scene s;
        s.tri((31u << 16) | 0xC0, k5Blue, -kH, -kH, kH, -kH, 0, kH, 0);
        s.tri((31u << 16) | 0xC0, k5Red, -kH, -kH, kH, -kH, 0, kH, 0x400);
        s.finish();
        run("depth ordering: a farther polygon submitted later does not cover the nearer one", s, [](const FrameOutput& o, Checks& c) { c.eq("near stays", pix3d(o, 128, 110), px3(0, 0, 63, 31)); });
    }
    {
        Scene s;
        s.in.regs3d.clear1 = k5Green | (31u << 16);
        s.tri(0xC0, k5Red, -kH, -kH, kH, -kH, 0, kH);   // alpha 0: wireframe
        s.finish();
        run("alpha 0 is wireframe: the interior shows the clear plane, the edges are drawn", s, [](const FrameOutput& o, Checks& c) {
            c.eq("interior is the clear colour", pix3d(o, 128, 110), px3(0, 63, 0, 31));
            c.eq("the bottom edge is red", pix3d(o, 128, 143), px3(63, 0, 0, 31));
        });
    }
    {
        Scene s;
        s.in.regs3d.clear1 = k5Blue | (31u << 16);
        s.in.regs3d.dispcnt = 8;   // alpha blending on
        s.tri((16u << 16) | 0xC0, k5Red, -kH, -kH, kH, -kH, 0, kH);   // alpha 16 of 31
        s.finish();
        run("a translucent polygon blends with what is behind it (alpha blending enabled)", s, [](const FrameOutput& o, Checks& c) {
            // (63 * 17 + 0 * 15) >> 5 = 33 for red; blue (0 * 17 + 63 * 15) >> 5 = 29
            c.eq("blended over the clear colour", pix3d(o, 128, 110) & 0xFFFFFF, px3(33, 0, 29, 0));
        });
    }
    {
        Scene s;
        s.in.regs3d.alpha_ref = 20;
        s.in.regs3d.dispcnt = 4;
        s.tri((20u << 16) | 0xC0, k5Red, -kH, -kH, kH, -kH, 0, kH);   // alpha 20: not above the reference 20
        s.finish();
        run("the alpha test discards pixels whose alpha is not above the reference", s, [](const FrameOutput& o, Checks& c) { c.eq("discarded", pix3d(o, 128, 110) >> 24, 0); });
    }
    {
        Scene s;
        s.in.regs3d.clear1 = k5Green | (31u << 16) | (5u << 24);
        s.in.regs3d.dispcnt = 1u << 5;   // edge marking
        s.in.regs3d.edge[0] = k5Blue;
        s.tri((31u << 16) | 0xC0 | (0u << 24), k5Red, -kH, -kH, kH, -kH, 0, kH);   // polygon ID 0
        s.finish();
        run("edge marking colours the edge pixels of a polygon whose ID differs from its neighbours", s, [](const FrameOutput& o, Checks& c) {
            c.eq("a bottom edge pixel has the edge colour", pix3d(o, 128, 143) & 0xFFFFFF, px3(0, 0, 63, 0));
            c.eq("the interior keeps the polygon colour", pix3d(o, 128, 120) & 0xFFFFFF, px3(63, 0, 0, 0));
        });
    }
    {
        Scene s;
        s.in.regs3d.dispcnt = (1u << 7) | (0u << 8);   // fog on, shift 0
        s.in.regs3d.fog_color = k5Blue | (31u << 16);
        s.in.regs3d.fog_offset = 0;
        for (int i = 0; i < 34; ++i) s.in.regs3d.fog_density[i] = 127;   // full density everywhere
        s.tri((31u << 16) | 0xC0 | (1u << 15), k5Red, -kH, -kH, kH, -kH, 0, kH);   // attribute bit 15: the polygon is fogged
        s.finish();
        run("fog replaces the colour by the fog colour at full density (polygon attribute bit 15)", s, [](const FrameOutput& o, Checks& c) { c.eq("fogged", pix3d(o, 128, 110), px3(0, 0, 63, 31)); });
    }
    {
        Scene s;
        s.in.regs3d.dispcnt = 0;   // DISP3DCNT bit 1 clear: polygon mode 2 is toon shading (set: highlight)
        for (int i = 0; i < 32; ++i) s.in.regs3d.toon[i] = static_cast<u16>(k5Green);
        s.tri((31u << 16) | 0xC0 | (2u << 4), k5Red, -kH, -kH, kH, -kH, 0, kH);   // polygon mode 2: toon
        s.finish();
        run("toon shading replaces the vertex colour by the toon table's", s, [](const FrameOutput& o, Checks& c) { c.eq("toon green", pix3d(o, 128, 110), px3(0, 63, 0, 31)); });
    }
    {
        // A floor-like quad across the whole screen: W 1.0 along the left edge, 3.0 along the right. At pixel x the perspective factor is x * 1 / (x * 1 + (256 - x) * 3): 1/4 in the middle of the screen.
        auto quad = [](Scene& s) {
            s.g.cmd(0x10, {0});
            s.g.cmd(0x16, {static_cast<u32>(kOne), 0, 0, 0, 0, static_cast<u32>(kOne), 0, 0, 0, 0, 0, static_cast<u32>(kOne), 0, 0, 0, 0});   // x, y, 0 and W = z
            s.g.cmd(0x10, {1});
            s.g.cmd(0x29, {(31u << 16) | 0xC0});
            s.g.cmd(0x40, {1});
            s.g.cmd(0x20, {0u}), s.g.vtx(-kOne, -kOne, kOne);
            s.g.cmd(0x20, {k5Red}), s.g.vtx(3 * kOne, -3 * kOne, 3 * kOne), s.g.vtx(3 * kOne, 3 * kOne, 3 * kOne);
            s.g.cmd(0x20, {0u}), s.g.vtx(-kOne, kOne, kOne);
        };
        Scene s;
        quad(s);
        s.finish();
        run("vertex colours are interpolated in perspective", s, [](const FrameOutput& o, Checks& c) {
            // 9-bit red from 0 to 511: (511 * 64) >> 8 = 127, >> 3 = 15 (a linear interpolation gives 31); at x = 192 the factor is 1/2: 255 >> 3 = 31
            c.eq("the middle column", pix3d(o, 128, 96), px3(15, 0, 0, 31)), c.eq("three quarters across", pix3d(o, 192, 96), px3(31, 0, 0, 31));
        });
        Scene w;
        w.g.swap(2);   // W-buffering for the next list
        quad(w);
        w.g.cmd(0x20, {k5Blue}), w.g.cmd(0x40, {1});
        for (auto [x, y] : {std::pair{-2, -2}, {2, -2}, {2, 2}, {-2, 2}}) w.g.vtx(x * kOne, y * kOne, 2 * kOne);   // W 2.0 everywhere, over the whole screen
        w.finish(2);
        run("the W-buffer compares depths interpolated in perspective", w, [](const FrameOutput& o, Checks& c) {
            // the slanted quad's W is 1 + 2 * factor: 1.71 at x = 160 (nearer; 2.25 if it were linear), 2.4 at x = 224 (farther)
            c.eq("x = 160: the slanted quad", (pix3d(o, 160, 96) >> 16) & 0x3F, 0), c.eq("x = 224: the flat one", pix3d(o, 224, 96), px3(0, 0, 63, 31));
        });
    }
    if (renderer == "CPU reference") {
        // The shadow stencil's carry across scanlines is found from the polygon list alone (video/rasterizer.h ShadowCarry); the texture page reads are marked by the reference.
        const u32 mask_attr = (31u << 16) | 0xC0 | (3u << 4), shadow_attr = (31u << 16) | 0xC0 | (3u << 4) | (1u << 24), plain_attr = (31u << 16) | 0xC0;
        struct Case {
            const char* name;
            std::vector<u32> attrs;   // polygons in submission order, all covering the same lines
            bool carried, stale;
        };
        const Case cases[] = {
            {"a shadow mask on its own carries its flag to every later line", {mask_attr}, true, false},
            {"a mask followed by its shadow polygon on each line leaves no flag behind", {mask_attr, shadow_attr}, false, false},
            {"a shadow polygon before any mask reads a stale stencil row", {shadow_attr, mask_attr}, false, true},
            {"a plain polygon after the mask clears the flag", {mask_attr, plain_attr}, false, false},
            {"no shadows, nothing to find", {plain_attr}, false, false},
        };
        for (const Case& k : cases) {
            Scene sc;
            for (u32 a : k.attrs) sc.tri(a, k5Red, -kH, -kH, kH, -kH, 0, kH);
            sc.finish();
            Checks c;
            const ShadowCarry r = shadow_stencil_carry(*sc.in.polygons3d);
            const s32 lines = (*sc.in.polygons3d)[0].ybot - (*sc.in.polygons3d)[0].ytop;
            c.eq("lines with a carried mask", r.lines_with_carried_mask, k.carried ? static_cast<u32>(lines - 1) : 0u);
            c.eq("lines reading a stale row", r.lines_reading_stale_row, k.stale ? static_cast<u32>(lines) : 0u);
            check(std::format("3D shadow stencil carry: {}", k.name), c.failures.empty());
        }
        {
            Scene sc;
            sc.in.maps[0].page[kTex][0] = 0x10000;   // texture slot 0 at VRAM array offset 0x10000
            sc.in.regs3d.dispcnt = 1;                // DISP3DCNT bit 0: texture mapping on
            sc.g.cmd(0x29, {plain_attr});
            sc.g.cmd(0x2A, {(7u << 26) | (1u << 20) | (1u << 23)});   // direct colour, 16x16 texels, at texture offset 0
            sc.g.cmd(0x20, {k5Red});
            sc.g.cmd(0x40, {0});
            sc.g.cmd(0x22, {0});
            sc.g.vtx(-kH, -kH, 0);
            sc.g.cmd(0x22, {(0u << 16) | (16u << 4)});
            sc.g.vtx(kH, -kH, 0);
            sc.g.cmd(0x22, {(16u << 20)});
            sc.g.vtx(0, kH, 0);
            sc.finish();
            FrameOutput out;
            u64 pages[3] = {};
            render_3d_reference(*sc.in.polygons3d, sc.in.regs3d, sc.in, out.render3d, pages);
            Checks c;
            c.yes("the texture's 4 KiB pages are marked read", (pages[0] >> 16) & 1);
            c.yes("no page of another bank is marked", !(pages[1] | pages[2]));
            check("3D reference: texture reads mark the VRAM pages they touch", c.failures.empty());
        }
    }
}

// ---- the differential test

namespace {

struct Rng {
    u64 s;
    explicit Rng(u64 seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x1234567) {
        for (int i = 0; i < 4; ++i) next();
    }
    u64 next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return s;
    }
    u32 below(u32 n) { return static_cast<u32>(next() % n); }
    s32 range(s32 lo, s32 hi) { return lo + static_cast<s32>(below(static_cast<u32>(hi - lo + 1))); }
    bool chance(u32 percent) { return below(100) < percent; }
};

}  // namespace

DifferentialReport raster_differential(const VideoRenderer& a, const VideoRenderer& b, u32 scenes, u32 first_seed) {
    DifferentialReport rep;
    for (u32 sc = 0; sc < scenes; ++sc) {
        Rng rng(first_seed + sc);
        FrameInput in;
        in.own_vram();
        // VRAM as textures: banks A-D are the four texture slots, E and F and G the palettes; every byte random (compressed textures need no coherence for the two renderers to agree).
        for (u32 i = 0; i < kVramBytes; ++i) in.vram_own[i] = static_cast<u8>(rng.next() >> 11);
        // Make the texture data friendlier: runs of the same index, so that transparent pixels and wrapping show.
        for (u32 i = 0; i < 0x20000; i += 64) {
            const u8 v = static_cast<u8>(rng.below(4));
            for (u32 k = 0; k < 32; ++k) in.vram_own[kBankOffset[0] + i + k] = v;
        }
        const u8 cnt[9] = {0x83, 0x8B, 0x93, 0x9B, 0x83, 0x93, 0x9B, 0, 0};   // A-D texture slots 0-3, E palette slots 0-3, F palette slot 4, G palette slot 5
        if (const auto error = build_vram_map(cnt, in.maps[0]); !error.empty()) fail("raster fixture mapping failed ({})", error);
        for (u32 y = 0; y < kHeight; ++y) in.line[0][y].w[kLwDispcnt] = 0x10000 | 0x100 | 8;
        gx::RenderRegisters& r = in.regs3d;
        const u32 aa = rng.chance(50), edge = rng.chance(50), fog = rng.chance(40), toon_or_highlight = rng.below(3), tex = rng.chance(85), blend = rng.chance(70), alpha_test = rng.chance(30),
                  clear_image = rng.chance(10), fog_alpha_only = rng.chance(30);
        r.dispcnt = tex | ((toon_or_highlight == 2) ? 2u : 0u) | (alpha_test ? 4u : 0u) | (blend ? 8u : 0u) | (aa ? 16u : 0u) | (edge ? 32u : 0u) | (fog_alpha_only ? 64u : 0u) | (fog ? 128u : 0u) |
                    (rng.below(8) << 8) | (clear_image ? (1u << 14) : 0u);
        r.alpha_ref = alpha_test ? rng.below(20) : 0;
        r.clear1 = rng.below(0x8000) | (rng.below(32) << 16) | (rng.below(64) << 24) | (rng.chance(30) ? 0x8000u : 0u);
        r.clear2 = rng.below(0x7FFF) | (rng.below(256) << 16) | (rng.below(256) << 24);
        r.fog_color = rng.below(0x8000) | (rng.below(32) << 16);
        r.fog_offset = rng.below(0x7FFF) * 0x200;
        r.fog_shift = (r.dispcnt >> 8) & 0xF;
        for (u32 i = 0; i < 8; ++i) r.edge[i] = static_cast<u16>(rng.below(0x8000));
        u8 d = 0;
        for (u32 i = 0; i < 32; ++i) r.fog_density[1 + i] = d = static_cast<u8>(std::min<u32>(127, d + rng.below(16)));
        r.fog_density[0] = r.fog_density[1], r.fog_density[33] = r.fog_density[32];
        for (u32 i = 0; i < 32; ++i) r.toon[i] = static_cast<u16>(rng.below(0x8000));

        // The polygons: built through the geometry engine from random commands.
        G g;
        g.identity_all();
        const u32 npolys = 30 + rng.below(250);
        const bool wbuf = rng.chance(30);
        if (wbuf) g.swap(2);   // select W-buffering before building the list
        // Most scenes are seen in perspective: with W = 1.0 at every vertex the interpolator only takes its linear path and every W-buffer depth is the same.
        const bool perspective = rng.chance(85);
        if (perspective) {
            const s32 n = rng.range(0x200, 0x1200), f = n + rng.range(kOne, 40 * kOne), slope = rng.range(0x300, 0x1300);   // the near and far planes and the frustum's height over its depth
            auto ratio = [](s64 a, s64 b) { return static_cast<u32>(static_cast<s32>(a * kOne / b)); };
            g.cmd(0x10, {0});
            g.cmd(0x16, {ratio(3 * kOne / 4, slope), 0, 0, 0, 0, ratio(kOne, slope), 0, 0, 0, 0, ratio(n + f, n - f), static_cast<u32>(-kOne), 0, 0, ratio(2 * static_cast<s64>(n) * f / kOne, n - f), 0});
            g.cmd(0x10, {1});
        }
        for (u32 i = 0; i < npolys; ++i) {
            u32 alpha = rng.chance(60) ? 31 : rng.below(32);
            const u32 mode = rng.below(4) ? 0 : rng.below(4);   // polygon mode in bits 4-5: 0 modulation, 1 decal, 2 toon/highlight, 3 shadow
            u32 attr = 0xC0 | (alpha << 16) | (mode << 4) | (rng.below(64) << 24) | (rng.chance(20) ? (1u << 11) : 0u) | (rng.chance(15) ? (1u << 14) : 0u) | (rng.chance(30) ? (1u << 15) : 0u) |
                       (rng.chance(10) ? (1u << 12) : 0u) | (rng.chance(10) ? (1u << 13) : 0u);
            if (mode == 3) {   // shadow masks have alpha 1-30 and polygon ID 0; shadows other IDs
                if (rng.chance(40)) { attr = (attr & ~0x3F000000u) | (1u << 4) | (1u << 5) | (alpha ? 0 : (1u << 16)); }
            }
            g.cmd(0x29, {attr});
            if (perspective && (i == 0 || rng.chance(40))) {   // somewhere in front of the eye
                g.cmd(0x15);
                g.cmd(0x1C, {static_cast<u32>(rng.range(-kOne * 3 / 2, kOne * 3 / 2)), static_cast<u32>(rng.range(-kOne * 3 / 2, kOne * 3 / 2)), static_cast<u32>(-rng.range(kOne / 2, 8 * kOne))});
            }
            if (tex && rng.chance(70)) {
                const u32 fmt = 1 + rng.below(7);
                const u32 sizes = rng.below(8) | (rng.below(8) << 3);
                const u32 tp = (rng.below(0x4000) & ~0u) | ((sizes & 7) << 20) | ((sizes >> 3) << 23) | (fmt << 26) | (rng.below(16) << 16) | (rng.chance(30) ? (1u << 29) : 0u) | (rng.below(3) == 0 ? (1u << 30) : 0u);
                g.cmd(0x2A, {tp});
                g.cmd(0x2B, {rng.below(0x400)});
            } else {
                g.cmd(0x2A, {0});
            }
            const u32 shape = rng.below(4);
            g.cmd(0x40, {shape});
            const u32 count = shape == 0 ? 3 : shape == 1 ? 4 : shape == 2 ? 3 + rng.below(4) : 4 + 2 * rng.below(2);
            const s32 cx = rng.range(-kOne * 5 / 4, kOne * 5 / 4), cy = rng.range(-kOne * 5 / 4, kOne * 5 / 4), size = rng.range(kOne / 32, kOne / 2);
            for (u32 v = 0; v < count; ++v) {
                g.cmd(0x20, {rng.below(0x8000)});
                g.cmd(0x22, {static_cast<u32>(rng.below(0x8000)) | (static_cast<u32>(rng.below(0x8000)) << 16)});
                s32 x, y;
                if (shape >= 2) {   // strips: a zig-zag
                    x = cx - size * static_cast<s32>(count) / 4 + static_cast<s32>(v / (shape == 2 ? 1 : 2)) * size / 2 * (shape == 2 ? 1 : 2) / 2;
                    y = cy + ((v & 1) ? size : -size) + rng.range(-size / 8, size / 8);
                } else {
                    x = cx + rng.range(-size, size);
                    y = cy + rng.range(-size, size);
                }
                g.vtx(std::clamp(x, -30000, 30000), std::clamp(y, -30000, 30000), rng.range(-kOne / 2, kOne));
            }
        }
        gx::Frame3D f = g.swap();
        in.polygons3d = std::make_shared<const std::vector<gx::Polygon>>(std::move(f.polygons));
        for (const gx::Polygon& p : *in.polygons3d) {
            ++rep.polygons;
            if (((p.texparam >> 26) & 7) != 0) ++rep.textured;
            if (((p.texparam >> 26) & 7) == 5) ++rep.compressed;
            if (p.translucent) ++rep.translucent;
            if (((p.attr >> 16) & 0x1F) == 0) ++rep.wireframe;
            if (p.is_shadow) ++rep.shadow;
            if (p.is_shadow_mask) ++rep.shadow_mask;
            if (p.nverts > 4) ++rep.clipped_or_strip;
        }
        rep.wbuffer_scenes += (f.swap_attributes & 2) != 0, rep.aa_scenes += aa, rep.edge_scenes += edge, rep.fog_scenes += fog, rep.toon_scenes += toon_or_highlight == 1, rep.highlight_scenes += toon_or_highlight == 2,
            rep.clear_image_scenes += clear_image;
        FrameOutput x, y;
        a(in, x);
        b(in, y);
        ++rep.scenes;
        u32 diff = 0;
        if (!x.problems.empty() || !y.problems.empty() || x.render3d.size() != kWidth * kHeight || y.render3d.size() != kWidth * kHeight) {
            if (rep.first_difference.empty()) rep.first_difference = std::format("scene {} (seed {}) failed to render a complete image", sc, first_seed + sc);
            ++rep.differing_scenes;
            continue;
        }
        for (size_t i = 0; i < x.render3d.size(); ++i)
            if (x.render3d[i] != y.render3d[i]) {
                if (!diff && rep.first_difference.empty())
                    rep.first_difference = std::format("scene {} (seed {}): pixel ({}, {}): 0x{:08x} against 0x{:08x}", sc, first_seed + sc, i % 256, i / 256, x.render3d[i], y.render3d[i]);
                ++diff;
            }
        rep.pixels_compared += x.render3d.size();
        rep.pixels_different += diff;
        if (diff) ++rep.differing_scenes;
    }
    return rep;
}

}  // namespace ndogs::video
