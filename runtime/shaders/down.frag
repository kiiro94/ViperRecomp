#version 450
/* High-resolution rendering, end of a batch: the surface pixel for the game's memory is the average of the hi-res
 * pixels whose centres fall inside it (surface x maps to ox + x * cw / w, y to y * hh / h; any scale >= 1). */
layout(location = 0) out vec4 o_col;
layout(set = 2, binding = 0) uniform sampler2D hi;
layout(std140, set = 3, binding = 0) uniform U { ivec4 a; ivec4 b; };   /* a: w, h, hi-res w, h; b: -, ox, cw, - */
void main() {
    vec2 s = vec2(float(b.z) / float(a.x), float(a.w) / float(a.y));
    vec2 o = vec2(float(b.y), 0.0);
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 lo = ivec2(ceil(o + vec2(p) * s - 0.5)), hi_ = ivec2(ceil(o + vec2(p + 1) * s - 0.5));
    hi_ = max(hi_, lo + 1);
    vec4 sum = vec4(0.0);
    for (int y = lo.y; y < hi_.y; y++) for (int x = lo.x; x < hi_.x; x++) sum += texelFetch(hi, min(ivec2(x, y), a.zw - 1), 0);
    o_col = sum / float((hi_.x - lo.x) * (hi_.y - lo.y));
}
