#version 450
// The presenter's fragment shader. Mode 0: a screen, read straight from the ring slot's buffer (RGBA8 words, R in the low byte, engine A then engine B), by the nearest, sharp bilinear or
// bilinear filter; the bytes are shown as they are (the swap chain format is UNORM: no colour conversion). At an internal resolution above 1 (extra.x) the screen is 256*extra.x x
// 192*extra.x texels. Mode 1: the cursor, drawn as a signed distance field. Mode 2: a plain colour.
layout(set = 0, binding = 0, std430) readonly buffer Screens { uint px[]; };
layout(push_constant) uniform P {
    vec2 win;
    vec2 origin;
    vec2 axis_u;
    vec2 axis_v;
    uint mode;
    uint filt;
    uint base;
    float prescale;
    vec4 extra;
} pc;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

int texScale() { return max(int(pc.extra.x), 1); }
vec4 fetch(ivec2 p) {
    int s = texScale();
    p = clamp(p, ivec2(0), ivec2(256 * s - 1, 192 * s - 1));
    return unpackUnorm4x8(px[pc.base + uint(p.y) * uint(256 * s) + uint(p.x)]);
}
vec4 bilinear(vec2 t) {   // t in texel units, texel centres at +0.5
    vec2 f = fract(t - 0.5);
    ivec2 i = ivec2(floor(t - 0.5));
    return mix(mix(fetch(i), fetch(i + ivec2(1, 0)), f.x), mix(fetch(i + ivec2(0, 1)), fetch(i + ivec2(1, 1)), f.x), f.y);
}
float segment(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0);
    return length(pa - ba * h);
}
// A horizontal gust ending in a three-quarter turn with a round cap.
float gust(vec2 p, float run) {
    const float r = 2.4;
    vec2 q = p - vec2(run, -r);
    float curl = q.x < 0.0 && q.y > 0.0 ? length(q + vec2(r, 0.0)) : abs(length(q) - r);
    return min(segment(p, vec2(0.0), vec2(run, 0.0)), curl);
}
float triangle(vec2 p, vec2 a, vec2 b, vec2 c) {   // signed: negative inside
    vec2 e0 = b - a, e1 = c - b, e2 = a - c;
    vec2 v0 = p - a, v1 = p - b, v2 = p - c;
    vec2 q0 = v0 - e0 * clamp(dot(v0, e0) / dot(e0, e0), 0.0, 1.0);
    vec2 q1 = v1 - e1 * clamp(dot(v1, e1) / dot(e1, e1), 0.0, 1.0);
    vec2 q2 = v2 - e2 * clamp(dot(v2, e2) / dot(e2, e2), 0.0, 1.0);
    float s = sign(e0.x * e2.y - e0.y * e2.x);
    vec2 d = min(min(vec2(dot(q0, q0), s * (v0.x * e0.y - v0.y * e0.x)), vec2(dot(q1, q1), s * (v1.x * e1.y - v1.y * e1.x))), vec2(dot(q2, q2), s * (v2.x * e2.y - v2.y * e2.x)));
    return -sqrt(d.x) * sign(d.y);
}

void main() {
    if (pc.mode == 0u) {
        vec2 tc = uv * float(texScale());   // texel units
        if (pc.filt == 0u) {
            outColor = vec4(fetch(ivec2(floor(tc))).rgb, 1.0);
        } else if (pc.filt == 2u) {
            outColor = vec4(bilinear(tc).rgb, 1.0);
        } else {
            // Sharp bilinear: whole texels inside a region around each texel centre, a linear ramp only across the thin seam between texels (the integer prescale keeps pixels crisp).
            vec2 texel = tc;
            vec2 fl = floor(texel);
            vec2 s = fract(texel);
            float scale = max(pc.prescale, 1.0);
            float range = 0.5 - 0.5 / scale;
            vec2 d = s - 0.5;
            vec2 f = (d - clamp(d, -range, range)) * scale + 0.5;
            outColor = vec4(bilinear(fl + f).rgb, 1.0);
        }
        return;
    }
    if (pc.mode == 2u) {
        outColor = pc.extra;
        return;
    }
    // The cursor: uv is the offset from the hotspot in window pixels. extra.y is the style: 0 stylus, 1 crosshair, 2 arrow.
    float style = pc.extra.y;
    float d = 1e9;
    float body = 1e9;
    if (style > 2.5) {
        // The input indicators share a disc and a white glyph.
        float disc = length(uv) - 14.0;
        float glyph;
        vec3 base;
        if (style > 4.5) {   // 5 blowing
            float upper = gust(uv - vec2(-7.0, -4.0), 5.5);
            float middle = gust(uv - vec2(-9.0, 0.0), 15.0);
            float lower = gust(vec2(uv.x, -uv.y) - vec2(-6.0, -4.0), 8.5);
            glyph = min(upper, min(middle, lower)) - 1.0;
            base = vec3(0.02, 0.42, 0.78);
        } else {   // 3 recording, 4 waiting for push-to-talk
            float capsule = segment(uv, vec2(0.0, -5.0), vec2(0.0, 1.0)) - 3.6;
            float cradle = abs(length(uv - vec2(0.0, -1.0)) - 6.6) - 0.9;
            float arc = uv.y > -1.0 ? cradle : 1e9;
            float stand = segment(uv, vec2(0.0, 5.6), vec2(0.0, 8.5)) - 0.9;
            glyph = min(min(capsule, arc), stand);
            base = style < 3.5 ? vec3(0.86, 0.10, 0.10) : vec3(0.42, 0.42, 0.45);
        }
        float disc_a = 1.0 - smoothstep(-0.5, 0.5, disc);
        float g = 1.0 - smoothstep(-0.5, 0.5, glyph);
        outColor = vec4(mix(base, vec3(1.0), g), disc_a * 0.92);
        return;
    }
    if (style < 0.5) {
        // A pen leaning up and to the right from the tip at the hotspot.
        vec2 dir = normalize(vec2(0.38, -1.0));
        vec2 tip = vec2(0.0);
        vec2 mid = dir * 14.0, end = dir * 40.0;
        float shaft = segment(uv, mid, end) - 3.2;
        float cone = triangle(uv, tip, mid + vec2(-dir.y, dir.x) * 3.2, mid - vec2(-dir.y, dir.x) * 3.2);
        body = min(shaft, cone);
        d = body;
    } else if (style < 1.5) {
        float h = segment(uv, vec2(-14.0, 0.0), vec2(14.0, 0.0)) - 0.9;
        float v = segment(uv, vec2(0.0, -14.0), vec2(0.0, 14.0)) - 0.9;
        float ring = abs(length(uv) - 8.0) - 0.9;
        body = min(min(h, v), ring);
        d = body;
    } else {
        float head = triangle(uv, vec2(0.0), vec2(0.0, 22.0), vec2(14.5, 16.0));
        float tail = segment(uv, vec2(5.0, 14.0), vec2(12.0, 30.0)) - 2.6;
        body = min(head, tail);
        d = body;
    }
    float edge = 1.0;
    float inside = 1.0 - smoothstep(-0.5, 0.5, d + 1.6);   // the lighter fill, inset from the outline
    float outline = 1.0 - smoothstep(-0.5, 0.5, d - 0.4);
    vec3 col = mix(vec3(0.05), vec3(0.97), inside);
    float alpha = outline * 0.95;
    outColor = vec4(col, alpha);
}
