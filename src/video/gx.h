#pragma once
// The 3D engine's data (DESIGN.txt section 4, step 4 phase 2): the geometry engine's output (the polygon list a SWAP_BUFFERS hands to the rendering engine, with the registers the
// renderer latches at that VBlank) and the geometry engine itself. Plain data and plain code: the machine (system/geometry.cpp), the known-answer tests and the snapshot reader all
// drive it; the CPU reference rasteriser (video/rasterizer_reference.cpp) and the GPU rasteriser (graphics/raster3d_gpu.cpp) consume the list.
//
// Where GBATEK gives no rule (the clipper, the culling normalisation, the W normalisation, the lighting's intermediate widths, W/Z buffer values) the behaviour follows melonDS 1.1
// (GPU3D.cpp, read as evidence and re-written: each function names the melonDS function it was checked against); hardware wins wherever GBATEK documents a test.

#include <vector>

#include "common/bytes.h"

namespace ndogs::gx {

inline constexpr u32 kMaxPolygons = 2048, kMaxVertices = 6144;

// One vertex of a polygon as the rasteriser sees it: screen position, 9-bit colour (the 5-bit channel widened `(c << 4) + 0xF`), texture coordinates (12.4), and the Z and W the
// polygon's own normalisation gives. hx and hy are the screen position with four fraction bits (hx >> 4 == x), read only by the internal resolution enhancement.
struct PolyVertex {
    s32 x = 0, y = 0;
    s32 r = 0, g = 0, b = 0;
    s32 s = 0, t = 0;
    s32 z = 0, w = 0;
    s32 hx = 0, hy = 0;
};

struct Polygon {
    u32 attr = 0, texparam = 0, texpal = 0;
    u32 nverts = 0, vtop = 0, vbot = 0;
    s32 ytop = 0, ybot = 0, xtop = 0, xbot = 0;
    bool facing_view = false, translucent = false, wbuffer = false, is_shadow = false, is_shadow_mask = false, degenerate = false;
    PolyVertex v[10];
};

// The registers the renderer uses are latched at the VBlank that swaps the lists (melonDS GPU3D.cpp VBlank()): DISP3DCNT, the alpha test reference (zero unless DISP3DCNT bit 2),
// the clear colour and depth, the fog colour, offset and density table, the toon table and the edge colour table.
struct RenderRegisters {
    u32 dispcnt = 0, alpha_ref = 0, clear1 = 0x3F000000, clear2 = 0x7FFF, fog_color = 0, fog_offset = 0, fog_shift = 0;   // fog_offset is already multiplied by 0x200
    u16 edge[8] = {};
    u8 fog_density[34] = {};   // [0] = table[0], [1..32] = the table, [33] = table[31]: the interpolation reads one past either end
    u16 toon[32] = {};
};

// What a SWAP_BUFFERS hands over: the polygons in drawing order (opaque first; Y-sorted unless the swap asked for manual translucent sorting) and the latched registers.
struct Frame3D {
    std::vector<Polygon> polygons;
    RenderRegisters regs;
    u32 swap_attributes = 0;   // SWAP_BUFFERS bit 0: manual translucent ordering, bit 1: W-buffering
};

// ---- the geometry engine

class GeometryEngine {
public:
    GeometryEngine();
    void reset();

    // Executes one command with all its parameters (GBATEK, DS 3D Geometry Commands: ids and parameter counts). Commands the hardware ignores are ignored.
    void command(u8 id, const u32* params);

    // ---- what the game can read
    u32 position_stack_level() const { return pos_sp_ & 0x1F; }
    u32 projection_stack_level() const { return proj_sp_ & 1; }
    bool stack_error() const { return stack_error_; }
    void clear_stack_error() { stack_error_ = false; }
    void reset_projection_stack() { proj_sp_ = 0; tex_sp_ = 0; }   // GXSTAT bit 15 written 1 (melonDS GPU3D.cpp Write32 0x04000600; the position stack pointer is not reset)
    bool box_test_result() const { return box_test_result_; }
    u32 polygon_count() const { return num_polygons_; }
    u32 vertex_count() const { return num_vertices_; }
    const s32* pos_result() const { return pos_test_; }   // X, Y, Z, W as 20.12
    const s32* vec_result() const { return vec_test_; }   // X, Y, Z, 1.3.12 sign-extended to 16 bits
    const s32* clip_matrix();                              // 4x4, position times projection
    const s32* vector_matrix() const { return vec_; }      // the 3x3 part is at [0..2], [4..6], [8..10]
    bool ram_overflowed() const { return overflow_; }
    void clear_ram_overflow() { overflow_ = false; }

    // ---- the swap
    // SWAP_BUFFERS executed: the lists swap at the next VBlank. Returns the frame to render and starts the next list.
    bool swap_requested() const { return flush_request_; }
    bool locked() const { return locked_; }
    void do_swap(Frame3D& out);
    void set_zero_dot_w_limit(u32 v) { zero_dot_w_limit_ = v; }

    // What the times of the commands depend on (system/geometry.cpp): the matrix mode, and POLYGON_ATTR as last written and as BEGIN_VTXS took it.
    u32 matrix_mode() const { return matrix_mode_; }
    u32 polygon_attr() const { return polygon_attr_; }
    u32 begun_polygon_attr() const { return cur_polygon_attr_; }

    // Test hooks.
    const s32* position_matrix() const { return pos_; }
    const s32* projection_matrix() const { return proj_; }
    const s32* texture_matrix() const { return tex_; }
    u32 current_vertex_color(int i) const { return vertex_color_[i]; }

private:
    struct Vertex {
        s32 pos[4] = {};
        s32 color[3] = {};   // 5-bit channels in 20.12 (value << 12) + 0xFFF while clipping
        s32 tex[2] = {};
        bool clipped = false;
        s32 fpos[2] = {};
        s32 hpos[2] = {};   // fpos with four fraction bits
        s32 fcolor[3] = {};
    };
    struct PolyRef {   // a polygon of the list as the strip logic needs to see it
        int nverts = 0;
        bool wide_w = false;
        int vtx[10] = {};   // indices into vertex_ram_
    };

    // matrices
    s32 proj_[16], pos_[16], vec_[16], tex_[16];
    s32 proj_stack_[16], tex_stack_[16], pos_stack_[32][16], vec_stack_[32][16];
    u32 proj_sp_ = 0, tex_sp_ = 0, pos_sp_ = 0;
    s32 clip_[16];
    bool clip_dirty_ = true;
    u32 matrix_mode_ = 0;
    bool stack_error_ = false;
    // vertex state
    s16 cur_vertex_[3] = {};
    s32 vertex_color_[3] = {}, normal_[3] = {};
    s32 raw_tex_[2] = {}, tex_coords_[2] = {};
    u32 polygon_attr_ = 0, cur_polygon_attr_ = 0, tex_param_ = 0, tex_palette_ = 0;
    s32 viewport_[6] = {0, 191, 255, 0, 256, 192};   // x0, y0, x1, y1 (Y kept upside down: 191 - the command's value), width, height
    // materials and lights
    s32 mat_diffuse_[3] = {}, mat_ambient_[3] = {}, mat_specular_[3] = {}, mat_emission_[3] = {};
    bool use_shininess_ = false;
    u8 shininess_[128] = {};
    s32 light_dir_[4][3] = {}, light_color_[4][3] = {}, spec_recip_[4] = {};
    // primitive assembly
    u32 polygon_mode_ = 0, vertex_in_poly_ = 0, consecutive_ = 0, vertex_num_ = 0;
    Vertex temp_[4];
    bool in_strip_ = false;
    PolyRef last_strip_;
    // the list being built
    std::vector<Vertex> vertex_ram_;
    std::vector<Polygon> polygon_ram_;
    u32 num_polygons_ = 0, num_vertices_ = 0, polygon_bytes_ = 0;
    bool overflow_ = false, list_full_ = false;   // clearing the status bit does not reopen a full list
    // tests
    s32 pos_test_[4] = {}, vec_test_[3] = {};
    bool box_test_result_ = false;
    // swap
    bool flush_request_ = false, locked_ = false;
    u32 list_attributes_ = 0, flush_attributes_ = 0;   // current list and the modes requested for the next one
    u32 zero_dot_w_limit_ = 0xFFFFFF;

    void update_clip();
    void submit_vertex();
    void submit_polygon();
    void calculate_lighting();
    void box_test(const u32* params);
    void matrix_op(u8 id, const u32* params);
    s32* current_matrix_for_ops();
};

// Interpolation of a clipped vertex's attributes etc. are internal; this is exposed for the tests: clips a convex polygon of `n` clip-space vertices (x, y, z, w each) against the
// view volume the way the hardware's clipper does and returns the vertex count (0 when nothing is inside); `out` receives up to 10 vertices of 4 coordinates.
int clip_polygon_for_test(const s32 (*in)[4], int n, bool far_plane_clips, s32 (*out)[4]);

}  // namespace ndogs::gx
