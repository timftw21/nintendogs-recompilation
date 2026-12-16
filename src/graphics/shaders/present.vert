#version 450
// The presenter's vertex shader (graphics/presenter.cpp): one quad of four vertices as a triangle strip, placed by push constants. Mode 0 draws a screen (256x192 native pixels mapped
// through origin and the two axes, all in window pixels), mode 1 the cursor (a square of half size extra.x around origin), mode 2 a plain rectangle (origin and the axes in window pixels).
layout(push_constant) uniform P {
    vec2 win;
    vec2 origin;
    vec2 axis_u;
    vec2 axis_v;
    uint mode;
    uint filt;
    uint base;       // first word of the screen in the buffer (0 engine A, 49152 engine B)
    float prescale;  // sharp bilinear: the integer prescale factor
    vec4 extra;      // cursor: half size, style, 0, 0; fill: colour
} pc;
layout(location = 0) out vec2 uv;
void main() {
    vec2 c = vec2(float(gl_VertexIndex & 1), float(gl_VertexIndex >> 1));
    vec2 w;
    if (pc.mode == 0u) {
        vec2 sp = c * vec2(256.0, 192.0);
        w = pc.origin + sp.x * pc.axis_u + sp.y * pc.axis_v;
        uv = sp;
    } else if (pc.mode == 1u) {
        vec2 l = (c * 2.0 - 1.0) * pc.extra.x;
        w = pc.origin + l;
        uv = l;
    } else {
        w = pc.origin + c.x * pc.axis_u + c.y * pc.axis_v;
        uv = c;
    }
    gl_Position = vec4(w / pc.win * 2.0 - 1.0, 0.0, 1.0);
}
