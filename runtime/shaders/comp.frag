#version 450
/* High-resolution presentation: where the flipped frame (front, the game's memory) still holds what the GPU wrote
 * (prev, the result of the last batch), show the hi-res image; where the game drew over it afterwards (HUD, text,
 * 2D effects), show the game's pixel (nearest). The game's frame maps to the centre (ox, cw); a widescreen image's
 * side columns show the hi-res image, or the frame's edge pixel where the game drew 2D over it. */
layout(location = 0) out vec4 o_col;
layout(set = 2, binding = 0) uniform sampler2D front;
layout(set = 2, binding = 1) uniform sampler2D prev;
layout(set = 2, binding = 2) uniform sampler2D hi;
layout(std140, set = 3, binding = 0) uniform U { ivec4 a; ivec4 b; };   /* a: w, h, hi-res w, h; b: -, ox, cw, - */
void main() {
    ivec2 h = ivec2(gl_FragCoord.xy);
    float qx = floor((gl_FragCoord.x - float(b.y)) * float(a.x) / float(b.z));
    ivec2 q = ivec2(int(qx), int(floor(gl_FragCoord.y * float(a.y) / float(a.w))));
    if (qx < 0.0 || qx >= float(a.x)) {
        /* side column: the hi-res image, unless the game's 2D covers the frame's edge pixel on this row (the black
         * band behind the HUD, fades, full-screen overlays): then that edge pixel continues sideways */
        ivec2 e = ivec2(qx < 0.0 ? 0 : a.x - 1, q.y);
        vec4 f = texelFetch(front, e, 0);
        o_col = f == texelFetch(prev, e, 0) ? texelFetch(hi, h, 0) : f;
        return;
    }
    vec4 g = texelFetch(front, q, 0);
    o_col = g == texelFetch(prev, q, 0) ? texelFetch(hi, h, 0) : g;
}
