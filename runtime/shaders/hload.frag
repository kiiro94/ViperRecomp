#version 450
/* High-resolution rendering, start of a batch. The game's surface (w x h) maps to the centre of the hi-res image:
 * hi-res x = ox + x * cw / w, y = y * hh / h; a widescreen image has extra columns on both sides (ox > 0).
 * mode 0: hi-res pixels whose surface pixel (src, just uploaded from the game's memory) differs from the last GPU result
 *         (prev) were changed by the game's 2D code since the last batch; they take the new value (nearest). Pixels
 *         outside the surface's area keep their content.
 * mode 1: the same for every pixel (a new hi-res image); pixels outside the surface's area become black.
 * mode 2: pixels outside the surface's area take the colour b.w (RGB565), for a full-width colour clear.
 * mode 3: every pixel (in the scissor) takes the colour b.w: the band above the race view, for its colour clear. */
layout(location = 0) out vec4 o_col;
layout(set = 2, binding = 0) uniform sampler2D src;
layout(set = 2, binding = 1) uniform sampler2D prev;
layout(std140, set = 3, binding = 0) uniform U { ivec4 a; ivec4 b; };   /* a: w, h, hi-res w, h; b: mode, ox, cw, colour */
void main() {
    float qx = floor((gl_FragCoord.x - float(b.y)) * float(a.x) / float(b.z));
    ivec2 q = ivec2(int(qx), int(floor(gl_FragCoord.y * float(a.y) / float(a.w))));
    bool outside = qx < 0.0 || q.x >= a.x;
    if (b.x == 2 || b.x == 3) {
        if (b.x == 2 && !outside) discard;
        int c = b.w;
        o_col = vec4(float((c >> 11) & 31) / 31.0, float((c >> 5) & 63) / 63.0, float(c & 31) / 31.0, 1.0);
        return;
    }
    if (outside) { if (b.x == 1) { o_col = vec4(0.0, 0.0, 0.0, 1.0); return; } discard; }
    vec4 g = texelFetch(src, q, 0);
    if (b.x == 0 && g == texelFetch(prev, q, 0)) discard;
    o_col = g;
}
