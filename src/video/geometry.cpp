// The geometry engine's arithmetic (gx.h). Fixed-point throughout (20.12 matrices and positions, 1.3.12 and 1.0.9 normals), with the widths and truncations of the hardware as
// documented in GBATEK (DS 3D Matrix Stack, DS 3D Geometry Commands, DS 3D Lighting, DS 3D Test commands) and, where GBATEK is silent, as melonDS 1.1 GPU3D.cpp has them (named per function).

#include "video/gx.h"

#include <algorithm>
#include <cstring>

namespace ndogs::gx {

namespace {

void identity(s32* m) {
    std::memset(m, 0, 16 * 4);
    m[0] = m[5] = m[10] = m[15] = 0x1000;
}

// GBATEK, DS 3D Matrix Commands: "m = operand * m" for MTX_MULT_*: each result is the sum of four 20.12 products, shifted right by 12 (truncating, arithmetic), kept in 64 bits
// until the shift (melonDS GPU3D.cpp MatrixMult4x4 and friends). The 4x3 operand has the implicit fourth column (0, 0, 0, 1.0) and the 3x3 one also an implicit fourth row.
void mult(s32* m, const s32 op[16], int rows) {
    s32 tmp[16];
    std::memcpy(tmp, m, sizeof tmp);
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < 4; ++c) {
            u64 sum = 0;   // Keep the low 64 bits even when four full-scale products overflow a signed accumulator.
            for (int k = 0; k < 4; ++k) sum += static_cast<u64>(static_cast<s64>(op[r * 4 + k]) * tmp[k * 4 + c]);
            m[r * 4 + c] = static_cast<s32>(sum >> 12);
        }
}

// The direction is signed 1.0.9. Keep the accumulator wide until the command selects its result bits.
s64 direction_dot(const s32* v, const s32* column) {
    return static_cast<s64>(v[0]) * column[0] + static_cast<s64>(v[1]) * column[4] + static_cast<s64>(v[2]) * column[8];
}

s32 signed_bits(s64 value, int bits) {
    return static_cast<s32>(static_cast<u32>(value) << (32 - bits)) >> (32 - bits);
}

// ---- the clipper (melonDS GPU3D.cpp ClipSegment / ClipAgainstPlane / ClipPolygon: the hardware's clipper is not documented; this is the behaviour that matches it best)
struct CV {
    s32 pos[4];
    s32 color[3];
    s16 tex[2];
    bool clipped;
};

template <int comp, int plane>
void clip_segment(CV& out, const CV& vin, const CV& vout, bool attribs) {
    // vin is the outside endpoint. Both distances are non-negative. Keep the
    // division toward zero from that endpoint, even for a full-width delta.
    const u64 distance = static_cast<u64>(static_cast<s64>(plane) * vin.pos[comp] - vin.pos[3]);
    const u64 span = distance + static_cast<u64>(vout.pos[3] - static_cast<s64>(plane) * vout.pos[comp]);
    auto lerp = [&](s64 a, s64 b) {
        const u64 delta = static_cast<u64>(b < a ? a - b : b - a);
        const s64 step = static_cast<s64>(delta * distance / span);
        return static_cast<s32>(b < a ? a - step : a + step);
    };
    for (int i = 0; i < 3; ++i)
        if (i != comp) out.pos[i] = lerp(vin.pos[i], vout.pos[i]);
    out.pos[3] = lerp(vin.pos[3], vout.pos[3]);
    out.pos[comp] = static_cast<s32>(static_cast<s64>(plane) * out.pos[3]);
    if (attribs) {
        for (int i = 0; i < 3; ++i) out.color[i] = lerp(vin.color[i], vout.color[i]);
        for (int i = 0; i < 2; ++i) out.tex[i] = static_cast<s16>(lerp(vin.tex[i], vout.tex[i]));
    }
    out.clipped = true;
}

template <int comp, int plane>
int clip_side(const CV* src, CV* dst, int n, int start, bool attribs, bool far_clips) {
    auto inside = [](const CV& v) { return static_cast<s64>(plane) * v.pos[comp] <= v.pos[3]; };
    int count = start;
    for (int i = 0; i < start; ++i) dst[i] = src[i];
    for (int i = start; i < n; ++i) {
        if (inside(src[i])) {
            if (count == 10) return 0;
            dst[count++] = src[i];
            continue;
        }
        if (comp == 2 && plane == 1 && !far_clips) return 0;
        for (int j : {i ? i - 1 : n - 1, i + 1 == n ? 0 : i + 1}) {
            if (!inside(src[j])) continue;
            if (count == 10) return 0;   // a non-convex input can exceed the convex quad's six extra vertices
            clip_segment<comp, plane>(dst[count++], src[i], src[j], attribs);
        }
    }
    return count;
}

template <int comp>
int clip_plane(CV* v, int n, int start, bool attribs, bool far_clips) {
    CV temp[10] = {};
    n = clip_side<comp, 1>(v, temp, n, start, attribs, far_clips);
    if (n < 3) return 0;
    const int c = clip_side<comp, -1>(temp, v, n, start, attribs, far_clips);
    if (c < 3) return 0;
    if (!attribs) return c;
    // The colours are kept as 5-bit values with a bias of 0xFFF while clipping; the clipper re-biases them (melonDS: "checkme").
    for (int i = 0; i < c; ++i)
        for (int k = 0; k < 3; ++k) {
            v[i].color[k] &= ~0xFFF;
            v[i].color[k] += 0xFFF;
        }
    return c;
}

int clip_all(CV* v, int n, int start, bool attribs, bool far_clips) {
    n = clip_plane<2>(v, n, start, attribs, far_clips);   // Z, then Y, then X (the hardware seems to process Y before X)
    if (!n) return 0;   // a rejected strip must not reintroduce its two shared vertices
    n = clip_plane<1>(v, n, start, attribs, far_clips);
    if (!n) return 0;
    n = clip_plane<0>(v, n, start, attribs, far_clips);
    return n;
}

}  // namespace

int clip_polygon_for_test(const s32 (*in)[4], int n, bool far_plane_clips, s32 (*out)[4]) {
    if (n < 3 || n > 10) return 0;
    CV v[10] = {};
    for (int i = 0; i < n; ++i) std::memcpy(v[i].pos, in[i], 16);
    const int c = clip_all(v, n, 0, false, far_plane_clips);
    for (int i = 0; i < c; ++i) std::memcpy(out[i], v[i].pos, 16);
    return c;
}

GeometryEngine::GeometryEngine() {
    vertex_ram_.resize(kMaxVertices);
    polygon_ram_.resize(kMaxPolygons);
    reset();
}

void GeometryEngine::reset() {
    identity(proj_), identity(pos_), identity(vec_), identity(tex_);
    std::memset(proj_stack_, 0, sizeof proj_stack_), std::memset(tex_stack_, 0, sizeof tex_stack_);
    std::memset(pos_stack_, 0, sizeof pos_stack_), std::memset(vec_stack_, 0, sizeof vec_stack_);
    proj_sp_ = tex_sp_ = pos_sp_ = 0;
    clip_dirty_ = true;
    matrix_mode_ = 0;
    stack_error_ = false;
    zero_dot_w_limit_ = 0xFFFFFF;
    std::memset(cur_vertex_, 0, sizeof cur_vertex_);
    std::memset(vertex_color_, 0, sizeof vertex_color_), std::memset(normal_, 0, sizeof normal_);
    std::memset(raw_tex_, 0, sizeof raw_tex_), std::memset(tex_coords_, 0, sizeof tex_coords_);
    polygon_attr_ = cur_polygon_attr_ = tex_param_ = tex_palette_ = 0;
    viewport_[0] = 0, viewport_[1] = 191, viewport_[2] = 255, viewport_[3] = 0, viewport_[4] = 256, viewport_[5] = 192;   // the default viewport (0,0)-(255,191), kept with Y upside down
    std::memset(mat_diffuse_, 0, sizeof mat_diffuse_), std::memset(mat_ambient_, 0, sizeof mat_ambient_);
    std::memset(mat_specular_, 0, sizeof mat_specular_), std::memset(mat_emission_, 0, sizeof mat_emission_);
    use_shininess_ = false;
    std::memset(shininess_, 0, sizeof shininess_);
    std::memset(light_dir_, 0, sizeof light_dir_), std::memset(light_color_, 0, sizeof light_color_), std::memset(spec_recip_, 0, sizeof spec_recip_);
    polygon_mode_ = vertex_in_poly_ = consecutive_ = vertex_num_ = 0;
    in_strip_ = false;
    num_polygons_ = num_vertices_ = polygon_bytes_ = 0;
    overflow_ = list_full_ = false;
    std::memset(pos_test_, 0, sizeof pos_test_), std::memset(vec_test_, 0, sizeof vec_test_);
    box_test_result_ = false;
    flush_request_ = locked_ = false;
    list_attributes_ = flush_attributes_ = 0;
}

void GeometryEngine::update_clip() {
    if (!clip_dirty_) return;
    clip_dirty_ = false;
    std::memcpy(clip_, proj_, sizeof clip_);
    mult(clip_, pos_, 4);   // the clip matrix is the position matrix times the projection matrix, in the order MTX_MULT_4x4 uses
}

const s32* GeometryEngine::clip_matrix() {
    update_clip();
    return clip_;
}

// ---- matrix commands (GBATEK, DS 3D Matrix Commands). Mode 0 projection, 1 position, 2 position and vector (the vector matrix follows every operation), 3 texture.
void GeometryEngine::matrix_op(u8 id, const u32* p) {
    s32* m = matrix_mode_ == 0 ? proj_ : matrix_mode_ == 3 ? tex_ : pos_;
    s32* v = matrix_mode_ == 2 ? vec_ : nullptr;   // the vector matrix is changed with the position matrix in mode 2 only
    s32 op[16] = {};
    const int count = (id == 0x16 || id == 0x18) ? 16 : (id == 0x17 || id == 0x19) ? 12 : id == 0x1A ? 9 : 3;
    for (int i = 0; i < count; ++i) op[i] = static_cast<s32>(p[i]);
    // The 4x3 and 3x3 operands are expanded to the full matrix they stand for: rows of three entries, a zero fourth column, the translation row (4x3) with an implicit 1.0.
    s32 full[16] = {};
    if (id == 0x17 || id == 0x19) {
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 3; ++c) full[r * 4 + c] = op[r * 3 + c];
        full[15] = 0x1000;
    } else if (id == 0x1A) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) full[r * 4 + c] = op[r * 3 + c];
    }
    auto apply = [&](s32* t) {
        switch (id) {
            case 0x16: std::memcpy(t, op, 64); break;
            case 0x17:
                std::memcpy(t, full, 64);
                break;
            case 0x18: mult(t, op, 4); break;
            case 0x19: mult(t, full, 4); break;
            case 0x1A: mult(t, full, 3); break;   // only the first three rows change: the translation row stays
            case 0x1B:                            // scale: rows 0-2 are scaled by the three factors
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c) t[r * 4 + c] = static_cast<s32>((static_cast<s64>(op[r]) * t[r * 4 + c]) >> 12);
                break;
            case 0x1C:   // translate: the translation row gains the operand times the rotation rows
                for (int c = 0; c < 4; ++c) {
                    u64 sum = static_cast<u64>(t[12 + c]) << 12;
                    for (int k = 0; k < 3; ++k) sum += static_cast<u64>(static_cast<s64>(op[k]) * t[4 * k + c]);
                    t[12 + c] = static_cast<s32>(sum >> 12);
                }
                break;
        }
    };
    apply(m);
    if (m == proj_ || m == pos_) clip_dirty_ = true;
    // Scale does not touch the vector matrix (it is for directions); the others follow in mode 2.
    if (v && id != 0x1B) apply(v);
}

void GeometryEngine::command(u8 id, const u32* params) {
    if (locked_) return;
    const u32 param = params ? params[0] : 0;
    switch (id) {
        case 0x10: matrix_mode_ = param & 3; break;
        case 0x11:   // MTX_PUSH: the matrix is copied to the entry the pointer shows (GBATEK, DS 3D Matrix Stack; melonDS ExecuteCommand)
            if (matrix_mode_ == 0) {
                if (proj_sp_ > 0) stack_error_ = true;
                std::memcpy(proj_stack_, proj_, 64);
                proj_sp_ = (proj_sp_ + 1) & 1;
            } else if (matrix_mode_ == 3) {
                if (tex_sp_ > 0) stack_error_ = true;
                std::memcpy(tex_stack_, tex_, 64);
                tex_sp_ = (tex_sp_ + 1) & 1;
            } else {
                if (pos_sp_ > 30) stack_error_ = true;
                std::memcpy(pos_stack_[pos_sp_ & 0x1F], pos_, 64);   // every position matrix has its vector matrix beside it, whatever the mode
                std::memcpy(vec_stack_[pos_sp_ & 0x1F], vec_, 64);
                pos_sp_ = (pos_sp_ + 1) & 0x3F;
            }
            break;
        case 0x12:   // MTX_POP: the pointer moves down by the signed 6-bit parameter and the matrix loads from where it lands
            if (matrix_mode_ == 0) {
                if (proj_sp_ == 0) stack_error_ = true;
                proj_sp_ = (proj_sp_ - 1) & 1;
                std::memcpy(proj_, proj_stack_, 64);
                clip_dirty_ = true;
            } else if (matrix_mode_ == 3) {
                if (tex_sp_ == 0) stack_error_ = true;
                tex_sp_ = (tex_sp_ - 1) & 1;
                std::memcpy(tex_, tex_stack_, 64);
            } else {
                const s32 offset = static_cast<s32>(param << 26) >> 26;
                pos_sp_ = (pos_sp_ - offset) & 0x3F;
                if (pos_sp_ > 30) stack_error_ = true;
                std::memcpy(pos_, pos_stack_[pos_sp_ & 0x1F], 64);
                std::memcpy(vec_, vec_stack_[pos_sp_ & 0x1F], 64);
                clip_dirty_ = true;
            }
            break;
        case 0x13:   // MTX_STORE: index 0-30 (31 overflows); the projection and texture stacks ignore it
            if (matrix_mode_ == 0) std::memcpy(proj_stack_, proj_, 64);
            else if (matrix_mode_ == 3) std::memcpy(tex_stack_, tex_, 64);
            else {
                const u32 a = param & 0x1F;
                if (a > 30) stack_error_ = true;
                std::memcpy(pos_stack_[a], pos_, 64);
                std::memcpy(vec_stack_[a], vec_, 64);
            }
            break;
        case 0x14:   // MTX_RESTORE
            if (matrix_mode_ == 0) std::memcpy(proj_, proj_stack_, 64), clip_dirty_ = true;
            else if (matrix_mode_ == 3) std::memcpy(tex_, tex_stack_, 64);
            else {
                const u32 a = param & 0x1F;
                if (a > 30) stack_error_ = true;
                std::memcpy(pos_, pos_stack_[a], 64);
                std::memcpy(vec_, vec_stack_[a], 64);
                clip_dirty_ = true;
            }
            break;
        case 0x15:   // MTX_IDENTITY
            if (matrix_mode_ == 0) identity(proj_), clip_dirty_ = true;
            else if (matrix_mode_ == 3) identity(tex_);
            else {
                identity(pos_);
                if (matrix_mode_ == 2) identity(vec_);
                clip_dirty_ = true;
            }
            break;
        case 0x16: case 0x17: case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: matrix_op(id, params); break;
        case 0x20:   // COLOR: three 5-bit channels
            vertex_color_[0] = param & 0x1F, vertex_color_[1] = (param >> 5) & 0x1F, vertex_color_[2] = (param >> 10) & 0x1F;
            break;
        case 0x21:   // NORMAL: three signed 1.0.9 components; runs the lighting (GBATEK, DS 3D Lighting)
            normal_[0] = static_cast<s16>((param & 0x3FF) << 6) >> 6;
            normal_[1] = static_cast<s16>((param & 0xFFC00) >> 4) >> 6;
            normal_[2] = static_cast<s16>((param & 0x3FF00000) >> 14) >> 6;
            calculate_lighting();
            break;
        case 0x22:   // TEXCOORD: two signed 12.4 values; with texture-coordinate mode 1 they are transformed by the texture matrix at once
            raw_tex_[0] = static_cast<s16>(param & 0xFFFF), raw_tex_[1] = static_cast<s16>(param >> 16);
            if ((tex_param_ >> 30) == 1) {
                tex_coords_[0] = static_cast<s16>((static_cast<s64>(raw_tex_[0]) * tex_[0] + static_cast<s64>(raw_tex_[1]) * tex_[4] + tex_[8] + tex_[12]) >> 12);
                tex_coords_[1] = static_cast<s16>((static_cast<s64>(raw_tex_[0]) * tex_[1] + static_cast<s64>(raw_tex_[1]) * tex_[5] + tex_[9] + tex_[13]) >> 12);
            } else {
                tex_coords_[0] = static_cast<s16>(raw_tex_[0]), tex_coords_[1] = static_cast<s16>(raw_tex_[1]);
            }
            break;
        case 0x23:   // VTX_16: x, y, z as signed 4.12
            cur_vertex_[0] = static_cast<s16>(params[0] & 0xFFFF), cur_vertex_[1] = static_cast<s16>(params[0] >> 16), cur_vertex_[2] = static_cast<s16>(params[1] & 0xFFFF);
            submit_vertex();
            break;
        case 0x24:   // VTX_10: three 10-bit values, 6 fractional bits
            cur_vertex_[0] = static_cast<s16>((param & 0x3FF) << 6), cur_vertex_[1] = static_cast<s16>((param & 0xFFC00) >> 4), cur_vertex_[2] = static_cast<s16>((param & 0x3FF00000) >> 14);
            submit_vertex();
            break;
        case 0x25: cur_vertex_[0] = static_cast<s16>(param & 0xFFFF), cur_vertex_[1] = static_cast<s16>(param >> 16); submit_vertex(); break;
        case 0x26: cur_vertex_[0] = static_cast<s16>(param & 0xFFFF), cur_vertex_[2] = static_cast<s16>(param >> 16); submit_vertex(); break;
        case 0x27: cur_vertex_[1] = static_cast<s16>(param & 0xFFFF), cur_vertex_[2] = static_cast<s16>(param >> 16); submit_vertex(); break;
        case 0x28:   // VTX_DIFF: signed 10-bit deltas (1.0.9, scaled by 1/8 of a vertex unit: 3 integer bits less) added to the last vertex
            cur_vertex_[0] = static_cast<s16>(cur_vertex_[0] + (static_cast<s16>((param & 0x3FF) << 6) >> 6));
            cur_vertex_[1] = static_cast<s16>(cur_vertex_[1] + (static_cast<s16>((param & 0xFFC00) >> 4) >> 6));
            cur_vertex_[2] = static_cast<s16>(cur_vertex_[2] + (static_cast<s16>((param & 0x3FF00000) >> 14) >> 6));
            submit_vertex();
            break;
        case 0x29: polygon_attr_ = param; break;
        case 0x2A: tex_param_ = param; break;
        case 0x2B: tex_palette_ = param & 0x1FFF; break;
        case 0x30:   // DIF_AMB: diffuse (bits 0-14), set-vertex-colour flag (bit 15), ambient (16-30)
            for (int i = 0; i < 3; ++i) mat_diffuse_[i] = (param >> (5 * i)) & 0x1F, mat_ambient_[i] = (param >> (16 + 5 * i)) & 0x1F;
            if (param & 0x8000) for (int i = 0; i < 3; ++i) vertex_color_[i] = mat_diffuse_[i];
            break;
        case 0x31:   // SPE_EMI: specular, shininess-table flag, emission
            for (int i = 0; i < 3; ++i) mat_specular_[i] = (param >> (5 * i)) & 0x1F, mat_emission_[i] = (param >> (16 + 5 * i)) & 0x1F;
            use_shininess_ = (param & 0x8000) != 0;
            break;
        case 0x32: {   // LIGHT_VECTOR: direction (1.0.9 each) and the light number in bits 30-31, transformed by the vector matrix (melonDS ExecuteCommand: the order of operations is specific)
            const u32 l = param >> 30;
            const s32 dir[3] = {static_cast<s16>((param & 0x3FF) << 6) >> 6, static_cast<s16>((param & 0xFFC00) >> 4) >> 6, static_cast<s16>((param & 0x3FF00000) >> 14) >> 6};
            for (int c = 0; c < 3; ++c) light_dir_[l][c] = signed_bits(-(direction_dot(dir, vec_ + c) >> 12), 11);
            const s32 den = (1 << 9) - signed_bits(direction_dot(dir, vec_ + 2) >> 12, 11);
            spec_recip_[l] = den == 0 ? 0 : (1 << 18) / den;
            break;
        }
        case 0x33: {   // LIGHT_COLOR
            const u32 l = param >> 30;
            for (int i = 0; i < 3; ++i) light_color_[l][i] = (param >> (5 * i)) & 0x1F;
            break;
        }
        case 0x34:   // SHININESS: 128 bytes
            for (int i = 0; i < 32; ++i)
                for (int k = 0; k < 4; ++k) shininess_[i * 4 + k] = static_cast<u8>(params[i] >> (8 * k));
            break;
        case 0x40:   // BEGIN_VTXS: 0 triangles, 1 quads, 2 triangle strip, 3 quad strip
            polygon_mode_ = param & 3;
            vertex_num_ = vertex_in_poly_ = consecutive_ = 0;
            in_strip_ = false;
            cur_polygon_attr_ = polygon_attr_;
            break;
        case 0x41: break;   // END_VTXS has no effect
        case 0x50:          // SWAP_BUFFERS: bit 0 manual translucent sorting, bit 1 W-buffering; the lists swap at the next VBlank
            // GBATEK, SWAP_BUFFERS. A partial primitive locks the geometry
            // engine. A complete strip retains two vertices for its next face.
            if (vertex_in_poly_ && !(polygon_mode_ >= 2 && consecutive_ && vertex_in_poly_ == 2)) {
                locked_ = true;
                return;
            }
            flush_request_ = true;
            flush_attributes_ = param & 3;
            break;
        case 0x60:   // VIEWPORT: x1, y1, x2, y2; the Y coordinates are counted from the top and the engine keeps them upside down (melonDS ExecuteCommand)
            viewport_[0] = param & 0xFF;
            viewport_[1] = (191 - ((param >> 8) & 0xFF)) & 0xFF;
            viewport_[2] = (param >> 16) & 0xFF;
            viewport_[3] = (191 - (param >> 24)) & 0xFF;
            viewport_[4] = (viewport_[2] - viewport_[0] + 1) & 0x1FF;
            viewport_[5] = (viewport_[1] - viewport_[3] + 1) & 0xFF;
            break;
        case 0x70: box_test(params); break;
        case 0x71: {   // POS_TEST: the vertex through the clip matrix
            update_clip();
            const s64 v[4] = {static_cast<s16>(params[0] & 0xFFFF), static_cast<s16>(params[0] >> 16), static_cast<s16>(params[1] & 0xFFFF), 0x1000};
            cur_vertex_[0] = static_cast<s16>(v[0]), cur_vertex_[1] = static_cast<s16>(v[1]), cur_vertex_[2] = static_cast<s16>(v[2]);
            for (int i = 0; i < 4; ++i) pos_test_[i] = static_cast<s32>((v[0] * clip_[i] + v[1] * clip_[4 + i] + v[2] * clip_[8 + i] + v[3] * clip_[12 + i]) >> 12);
            break;
        }
        case 0x72: {   // VEC_TEST: a 1.0.9 vector through the vector matrix, result 1.3.12 (sign extended from 13 bits)
            const s32 n[3] = {static_cast<s16>((param & 0x3FF) << 6) >> 6, static_cast<s16>((param & 0xFFC00) >> 4) >> 6, static_cast<s16>((param & 0x3FF00000) >> 14) >> 6};
            for (int c = 0; c < 3; ++c) vec_test_[c] = signed_bits(direction_dot(n, vec_ + c) >> 9, 13);
            break;
        }
        default: break;
    }
}

// ---- lighting (GBATEK, DS 3D Lighting; the integer widths are melonDS GPU3D.cpp CalculateLighting, worked out by its authors against hardware)
void GeometryEngine::calculate_lighting() {
    if ((tex_param_ >> 30) == 2) {   // texture coordinate source 2: the normal through the texture matrix
        tex_coords_[0] = static_cast<s16>(raw_tex_[0] + ((static_cast<s64>(normal_[0]) * tex_[0] + static_cast<s64>(normal_[1]) * tex_[4] + static_cast<s64>(normal_[2]) * tex_[8]) >> 21));
        tex_coords_[1] = static_cast<s16>(raw_tex_[1] + ((static_cast<s64>(normal_[0]) * tex_[1] + static_cast<s64>(normal_[1]) * tex_[5] + static_cast<s64>(normal_[2]) * tex_[9]) >> 21));
    }
    s32 nt[3];   // the normal through the vector matrix: 1 sign bit, 10 fractional bits
    for (int c = 0; c < 3; ++c) nt[c] = signed_bits(direction_dot(normal_, vec_ + c) >> 12, 11);
    u32 buf[3] = {static_cast<u32>(mat_emission_[0]) << 14, static_cast<u32>(mat_emission_[1]) << 14, static_cast<u32>(mat_emission_[2]) << 14};
    for (int i = 0; i < 4; ++i) {
        if (!(cur_polygon_attr_ & (1u << i))) continue;
        s32 dot = ((light_dir_[i][0] * nt[0]) >> 9) + ((light_dir_[i][1] * nt[1]) >> 9) + ((light_dir_[i][2] * nt[2]) >> 9);
        s32 shine;
        if (dot > 0) {
            // diffuse: the dot product as a signed 11-bit number; each product is cut to an unsigned 20 bits before it is added
            const s32 diffdot = (dot << 21) >> 21;
            for (int c = 0; c < 3; ++c) buf[c] += static_cast<u32>((mat_diffuse_[c] * light_color_[i][c] * diffdot) & 0xFFFFF);
            // specular: reuse the dot product; to signed 11 bits, squared, cut to 10 bits, times the reciprocal, minus one
            dot += nt[2];
            dot = (dot << 21) >> 21;
            dot = ((dot * dot) >> 10) & 0x3FF;
            shine = ((dot * spec_recip_[i]) >> 8) - (1 << 9);
            if (shine < 0) shine = 0;
            else {
                shine = (shine << 18) >> 18;
                if (shine < 0) shine = 0;
                else if (shine > 0x1FF) shine = 0x1FF;
            }
        } else {
            shine = 0;
        }
        if (use_shininess_) shine = shininess_[shine >> 2] << 1;
        for (int c = 0; c < 3; ++c) buf[c] += static_cast<u32>(((mat_specular_[c] * shine) + (mat_ambient_[c] << 9)) * light_color_[i][c]);   // ambient is a plain shift
    }
    for (int c = 0; c < 3; ++c) vertex_color_[c] = (buf[c] >> 14 > 31) ? 31 : static_cast<s32>(buf[c] >> 14);
}

// ---- vertices and polygons (GBATEK, DS 3D Geometry Commands; melonDS GPU3D.cpp SubmitVertex and SubmitPolygon)
void GeometryEngine::submit_vertex() {
    update_clip();
    const s64 v[4] = {cur_vertex_[0], cur_vertex_[1], cur_vertex_[2], 0x1000};
    Vertex& t = temp_[vertex_in_poly_];
    for (int i = 0; i < 4; ++i) t.pos[i] = static_cast<s32>((v[0] * clip_[i] + v[1] * clip_[4 + i] + v[2] * clip_[8 + i] + v[3] * clip_[12 + i]) >> 12);
    // The colour is kept in 20.12 with a bias so that clipping interpolates it (melonDS: "this probably shouldn't be").
    for (int i = 0; i < 3; ++i) t.color[i] = (vertex_color_[i] << 12) + 0xFFF;
    if ((tex_param_ >> 30) == 3) {   // texture coordinate source 3: the vertex through the texture matrix
        t.tex[0] = static_cast<s16>(((v[0] * tex_[0] + v[1] * tex_[4] + v[2] * tex_[8]) >> 24) + raw_tex_[0]);
        t.tex[1] = static_cast<s16>(((v[0] * tex_[1] + v[1] * tex_[5] + v[2] * tex_[9]) >> 24) + raw_tex_[1]);
    } else {
        t.tex[0] = tex_coords_[0], t.tex[1] = tex_coords_[1];
    }
    t.clipped = false;
    ++vertex_num_;
    ++vertex_in_poly_;
    switch (polygon_mode_) {
        case 0:
            if (vertex_in_poly_ == 3) { vertex_in_poly_ = 0; submit_polygon(); ++consecutive_; }
            break;
        case 1:
            if (vertex_in_poly_ == 4) { vertex_in_poly_ = 0; submit_polygon(); ++consecutive_; }
            break;
        case 2:   // triangle strip: odd triangles swap their first two vertices
            if (consecutive_ & 1) {
                std::swap(temp_[0], temp_[1]);
                vertex_in_poly_ = 2;
                submit_polygon();
                ++consecutive_;
                temp_[1] = temp_[2];
            } else if (vertex_in_poly_ == 3) {
                vertex_in_poly_ = 2;
                submit_polygon();
                ++consecutive_;
                temp_[0] = temp_[1];
                temp_[1] = temp_[2];
            }
            break;
        case 3:   // quad strip
            if (vertex_in_poly_ == 4) {
                std::swap(temp_[2], temp_[3]);
                vertex_in_poly_ = 2;
                submit_polygon();
                ++consecutive_;
                temp_[0] = temp_[3];
                temp_[1] = temp_[2];
            }
            break;
    }
}

void GeometryEngine::submit_polygon() {
    if (list_full_) return;   // DISP3DCNT.GBO stops admission until the next swap
    CV clipped[10];
    int reused[2] = {-1, -1};
    int clipstart = 0, lastpolyverts = 0;
    int nverts = polygon_mode_ & 1 ? 4 : 3;
    auto to_cv = [](const Vertex& s) {
        CV c;
        std::memcpy(c.pos, s.pos, 16), std::memcpy(c.color, s.color, 12);
        c.tex[0] = static_cast<s16>(s.tex[0]), c.tex[1] = static_cast<s16>(s.tex[1]);
        c.clipped = s.clipped;
        return c;
    };
    // Culling: the polygon's normal from the clip-space positions (x, y, w), scaled down until it fits 32 bits, then the facing from its dot product with a vertex (melonDS: "the
    // normalization part is a wild guess"; GBATEK documents the render-front/render-back bits (polygon attributes 6 and 7) and no more).
    const Vertex &v0 = temp_[0], &v1 = temp_[1], &v2 = temp_[2];
    // Subtract before narrowing. Two 33-bit differences can overflow a signed 64-bit product.
    auto cross = [&](int a, int b) {
        auto delta = [&](const Vertex& v, int i) { return static_cast<__int128>(v.pos[i]) - v1.pos[i]; };
        return delta(v0, a) * delta(v2, b) - delta(v0, b) * delta(v2, a);
    };
    auto nx = cross(1, 3), ny = cross(3, 0), nz = cross(0, 1);
    while (nx != static_cast<s32>(nx) || ny != static_cast<s32>(ny) || nz != static_cast<s32>(nz)) nx >>= 4, ny >>= 4, nz >>= 4;
    const auto dot = v1.pos[0] * nx + v1.pos[1] * ny + v1.pos[3] * nz;
    const bool facing_view = dot <= 0;
    if (dot < 0) {
        if (!(cur_polygon_attr_ & (1u << 7))) { in_strip_ = false; return; }
    } else if (dot > 0) {
        if (!(cur_polygon_attr_ & (1u << 6))) { in_strip_ = false; return; }
    }
    // A strip polygon attaches to the previous one when two original vertices are shared and unclipped and the polygons are of the same type.
    if (polygon_mode_ >= 2 && in_strip_) {
        int id0, id1;
        if (polygon_mode_ == 2) {
            if (consecutive_ & 1) id0 = 2, id1 = 1;
            else id0 = 0, id1 = 2;
            lastpolyverts = 3;
        } else {
            id0 = 3, id1 = 2;
            lastpolyverts = 4;
        }
        if (last_strip_.nverts == lastpolyverts && !vertex_ram_[last_strip_.vtx[id0]].clipped && !vertex_ram_[last_strip_.vtx[id1]].clipped) {
            reused[0] = last_strip_.vtx[id0], reused[1] = last_strip_.vtx[id1];
            for (int k = 0; k < 2; ++k) {
                const Vertex& s = vertex_ram_[reused[k]];
                clipped[k] = to_cv(s);
            }
            clipstart = 2;
        }
    }
    for (int i = clipstart; i < nverts; ++i) clipped[i] = to_cv(temp_[i]);
    nverts = clip_all(clipped, nverts, clipstart, true, (cur_polygon_attr_ & (1u << 12)) != 0);
    if (nverts == 0) { in_strip_ = false; return; }
    // Screen coordinates. W is cut to 24 bits; a zero W puts the vertex at (0, 0); the divide is 32 bits wide, so a W above 0xFFFF loses a bit (melonDS: "the DS performs these divisions
    // using a 32-bit divider").
    struct Screen {
        s32 fpos[2];
        s32 hpos[2];   // the same position with four fraction bits (the internal resolution enhancement)
        s32 fcolor[3];
    } fin[10];
    for (int i = clipstart; i < nverts; ++i) {
        CV& c = clipped[i];
        c.pos[3] &= 0x00FFFFFF;
        u32 px, py;
        u64 hx = 0, hy = 0;
        const u32 w = static_cast<u32>(c.pos[3]);
        if (w == 0) {
            px = py = 0;
        } else {
            px = static_cast<u32>(c.pos[0]) + w;
            py = w - static_cast<u32>(c.pos[1]);
            u32 den = w;
            if (w > 0xFFFF) px >>= 1, py >>= 1, den >>= 1;
            den <<= 1;
            hx = (static_cast<u64>(px) * static_cast<u32>(viewport_[4]) << 4) / den;
            hy = (static_cast<u64>(py) * static_cast<u32>(viewport_[5]) << 4) / den;
            px = ((px * static_cast<u32>(viewport_[4])) / den) + static_cast<u32>(viewport_[0]);
            py = ((py * static_cast<u32>(viewport_[5])) / den) + static_cast<u32>(viewport_[3]);
        }
        fin[i].fpos[0] = static_cast<s32>(px & 0x1FF);
        fin[i].fpos[1] = static_cast<s32>(py & 0xFF);
        // Only the fraction is added: the whole pixel stays the hardware's, even where its 32-bit product wraps.
        fin[i].hpos[0] = (fin[i].fpos[0] << 4) | static_cast<s32>(hx & 15);
        fin[i].hpos[1] = (fin[i].fpos[1] << 4) | static_cast<s32>(hy & 15);
    }
    // Zero-dot polygons: all vertices at one screen point and all W above the limit in register 0x04000610 are dropped unless attribute bit 13 says to draw them.
    auto screen_of = [&](int i, int k) { return i < clipstart ? vertex_ram_[reused[i]].fpos[k] : fin[i].fpos[k]; };
    if (!(cur_polygon_attr_ & (1u << 13))) {
        bool zerodot = true, allbehind = true;
        for (int i = 0; i < nverts; ++i) {
            if (screen_of(i, 0) != screen_of(0, 0) || screen_of(i, 1) != screen_of(0, 1)) { zerodot = false; break; }
            if (static_cast<u32>(clipped[i].pos[3]) <= zero_dot_w_limit_) { allbehind = false; break; }
        }
        if (zerodot && allbehind) { in_strip_ = false; return; }
    }
    // NITRO Programming Manual, pp. 221-222. Clipping breaks strip sharing.
    // Z-buffered neighbours also need separate vertices if their stored W
    // values (twice clip W) need different halves of the 24-bit range.
    bool was_clipped = false, wide_w = false;
    for (int i = 0; i < nverts; ++i) {
        was_clipped |= clipped[i].clipped;
        wide_w |= clipped[i].pos[3] >= 0x8000;
    }
    const bool wbuffer = (list_attributes_ & 2) != 0;
    const bool share = clipstart == 2 && !was_clipped && (wbuffer || wide_w == last_strip_.wide_w);
    const u32 needed = static_cast<u32>(nverts) - (share ? 2u : 0u);
    // In addition to 2048 order entries, there are 40 KiB for 12-byte headers
    // and the vertex indices (8 bytes for a triangle, 4 more per extra vertex).
    const u32 bytes = 12 + 4 * (static_cast<u32>(nverts) - 1);
    if (num_polygons_ >= kMaxPolygons || num_vertices_ + needed > kMaxVertices || polygon_bytes_ + bytes > 40 * 1024) {
        in_strip_ = false;
        overflow_ = list_full_ = true;
        return;
    }
    polygon_bytes_ += bytes;
    Polygon& poly = polygon_ram_[num_polygons_++];
    poly = Polygon{};
    poly.attr = cur_polygon_attr_;
    poly.texparam = tex_param_;
    poly.texpal = tex_palette_;
    poly.facing_view = facing_view;
    const u32 texfmt = (tex_param_ >> 26) & 7, polyalpha = (cur_polygon_attr_ >> 16) & 0x1F;
    poly.translucent = texfmt == 1 || texfmt == 6 || (polyalpha > 0 && polyalpha < 31);
    poly.is_shadow_mask = (cur_polygon_attr_ & 0x3F000030) == 0x00000030;
    poly.is_shadow = (cur_polygon_attr_ & 0x30) == 0x30 && !poly.is_shadow_mask;
    poly.wbuffer = wbuffer;
    // A detached strip needs its own copy of both shared vertices.
    int vidx[10];
    if (in_strip_ && clipstart > 0) {
        if (share) {
            vidx[0] = reused[0], vidx[1] = reused[1];
        } else {
            vertex_ram_[num_vertices_] = vertex_ram_[reused[0]];
            vidx[0] = static_cast<int>(num_vertices_);
            vertex_ram_[num_vertices_ + 1] = vertex_ram_[reused[1]];
            vidx[1] = static_cast<int>(num_vertices_ + 1);
            num_vertices_ += 2;
        }
    }
    for (int i = clipstart; i < nverts; ++i) {
        Vertex& s = vertex_ram_[num_vertices_];
        const CV& c = clipped[i];
        std::memcpy(s.pos, c.pos, 16), std::memcpy(s.color, c.color, 12);
        s.tex[0] = c.tex[0], s.tex[1] = c.tex[1];
        s.clipped = c.clipped;
        s.fpos[0] = fin[i].fpos[0], s.fpos[1] = fin[i].fpos[1];
        s.hpos[0] = fin[i].hpos[0], s.hpos[1] = fin[i].hpos[1];
        // The 5-bit colour becomes 9 bits: (x << 4) + 0xF, and zero stays zero (melonDS: "the added bias affects interpolation").
        for (int k = 0; k < 3; ++k) {
            s32 f = s.color[k] >> 12;
            s.fcolor[k] = f ? (f << 4) + 0xF : 0;
        }
        vidx[i] = static_cast<int>(num_vertices_);
        ++num_vertices_;
    }
    poly.nverts = static_cast<u32>(nverts);
    // Bounds, and the W shift: all the polygon's W values are brought to 16 bits (a W-buffer uses the normalised W, the viewport transform used the original).
    u32 vtop = 0, vbot = 0, wsize = 0;
    s32 ytop = 192, ybot = 0, xtop = 256, xbot = 0;
    for (int i = 0; i < nverts; ++i) {
        const Vertex& s = vertex_ram_[vidx[i]];
        if (s.fpos[1] < ytop) { xtop = s.fpos[0], ytop = s.fpos[1], vtop = i; }
        if (s.fpos[1] > ybot || (s.fpos[1] == ybot && s.fpos[0] > xbot)) { xbot = s.fpos[0], ybot = s.fpos[1], vbot = i; }
        const u32 w = static_cast<u32>(s.pos[3]);
        if (w == 0) poly.degenerate = true;
        while (wsize < 32 && (w >> wsize)) wsize += 4;
    }
    poly.vtop = vtop, poly.vbot = vbot, poly.ytop = ytop, poly.ybot = ybot, poly.xtop = xtop, poly.xbot = xbot;
    if (ybot > 192) poly.degenerate = true;
    for (int i = 0; i < nverts; ++i) {
        const Vertex& s = vertex_ram_[vidx[i]];
        PolyVertex& pv = poly.v[i];
        pv.x = s.fpos[0], pv.y = s.fpos[1];
        pv.hx = s.hpos[0], pv.hy = s.hpos[1];
        pv.r = s.fcolor[0], pv.g = s.fcolor[1], pv.b = s.fcolor[2];
        pv.s = s.tex[0], pv.t = s.tex[1];
        s32 w, wshifted;
        if (wsize < 16) {
            w = s.pos[3] << (16 - wsize);
            wshifted = w >> (16 - wsize);
        } else {
            w = s.pos[3] >> (wsize - 16);
            wshifted = w << (wsize - 16);
        }
        s64 z = 0x7FFE00;
        if (wbuffer) z = wshifted;
        else if (s.pos[3]) z = (((static_cast<s64>(s.pos[2]) * 0x4000) / s.pos[3]) + 0x3FFF) * 0x200;
        pv.z = static_cast<s32>(std::clamp<s64>(z, 0, 0xFFFFFF));
        pv.w = w;
    }
    PolyRef ref;
    ref.nverts = nverts;
    ref.wide_w = wide_w;
    for (int i = 0; i < nverts; ++i) ref.vtx[i] = vidx[i];
    last_strip_ = ref;
    in_strip_ = polygon_mode_ >= 2 && !was_clipped;
}

// ---- BOX_TEST (GBATEK, DS 3D Test commands; melonDS BoxTest): the box's eight corners through the clip matrix; the result is set when any face survives clipping
void GeometryEngine::box_test(const u32* p) {
    update_clip();
    box_test_result_ = false;
    s32 x0 = static_cast<s16>(p[0] & 0xFFFF), y0 = static_cast<s16>(p[0] >> 16), z0 = static_cast<s16>(p[1] & 0xFFFF);
    s32 x1 = static_cast<s16>(p[1] >> 16), y1 = static_cast<s16>(p[2] & 0xFFFF), z1 = static_cast<s16>(p[2] >> 16);
    x1 += x0, y1 += y0, z1 += z0;
    const s32 c[8][3] = {{x0, y0, z0}, {x1, y0, z0}, {x1, y1, z0}, {x0, y1, z0}, {x0, y1, z1}, {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}};
    s32 cube[8][4];
    for (int i = 0; i < 8; ++i)
        for (int k = 0; k < 4; ++k)
            cube[i][k] = static_cast<s32>((static_cast<s64>(c[i][0]) * clip_[k] + static_cast<s64>(c[i][1]) * clip_[4 + k] + static_cast<s64>(c[i][2]) * clip_[8 + k] + static_cast<s64>(0x1000) * clip_[12 + k]) >> 12);
    static const int faces[6][4] = {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 3, 4, 5}, {1, 2, 7, 6}, {0, 1, 6, 5}, {2, 3, 4, 7}};
    for (const auto& f : faces) {
        s32 in[4][4], out[10][4];
        for (int i = 0; i < 4; ++i) std::memcpy(in[i], cube[f[i]], 16);
        if (clip_polygon_for_test(in, 4, (cur_polygon_attr_ & (1u << 12)) != 0, out) > 0) {
            box_test_result_ = true;
            return;
        }
    }
}

// ---- the swap (melonDS GPU3D.cpp VBlank)
void GeometryEngine::do_swap(Frame3D& out) {
    if (locked_) return;
    out.polygons.clear();
    // The swap hands off the completed list. Its parameters configure the
    // geometry engine for the next list (NITRO Programming Manual, SwapBuffers).
    out.swap_attributes = list_attributes_;
    if (num_polygons_) {
        out.polygons.reserve(num_polygons_);
        // opaque polygons first, then the translucent ones; each part keeps its order until the sort
        std::vector<u32> order;
        order.reserve(num_polygons_);
        for (u32 i = 0; i < num_polygons_; ++i)
            if (!polygon_ram_[i].translucent) order.push_back(i);
        const size_t opaque = order.size();
        for (u32 i = 0; i < num_polygons_; ++i)
            if (polygon_ram_[i].translucent) order.push_back(i);
        auto key = [&](u32 i) {
            const Polygon& p = polygon_ram_[i];
            u32 k = (static_cast<u32>(p.ybot) << 8) | static_cast<u32>(p.ytop);
            if (p.translucent) k |= 0x10000;
            return k;
        };
        // Y-sorting: lower bottom Y first, then lower top Y, then submission order; with manual sorting (bit 0) only the opaque polygons are sorted.
        std::stable_sort(order.begin(), order.begin() + ((list_attributes_ & 1) ? opaque : order.size()), [&](u32 a, u32 b) { return key(a) < key(b); });
        for (u32 i : order) out.polygons.push_back(polygon_ram_[i]);
    }
    list_attributes_ = flush_attributes_;
    list_full_ = false;
    flush_request_ = false;
    num_polygons_ = num_vertices_ = polygon_bytes_ = 0;
    in_strip_ = false;
}

}  // namespace ndogs::gx
