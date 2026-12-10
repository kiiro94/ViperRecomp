#version 450
/* High-resolution presentation: where the flipped frame (front, the game's memory) still holds what the GPU wrote
 * (prev, the result of the last batch), show the hi-res image; where the game drew over it afterwards (HUD, text,
 * 2D effects), show the game's pixel (nearest). The game's frame maps to the centre (ox, cw).
 *  - widescreen side columns show the hi-res image, or the frame's edge pixel where the game drew 2D over it;
 *  - the band above the race view (rows < band, the top HUD's strip): the hi-res image where the band mask says
 *    the game's pixel is background (black, connected to the band's edges), else the game's pixel. */
layout(location = 0) out vec4 o_col;
layout(set = 2, binding = 0) uniform sampler2D front;
layout(set = 2, binding = 1) uniform sampler2D prev;
layout(set = 2, binding = 2) uniform sampler2D hi;
layout(set = 2, binding = 3) uniform sampler2D bandmask;
layout(std140, set = 3, binding = 0) uniform U { ivec4 a; ivec4 b; ivec4 c; };
/* a: w, h, hi-res w, h; b: band, ox, cw, gauge's new left edge (frame x, < 0 in the side column); c: the gauge's
 * rectangle in the frame (x0, y0, x1, y1; empty: not moved) */
void main() {
    ivec2 h = ivec2(gl_FragCoord.xy);
    float qx = floor((gl_FragCoord.x - float(b.y)) * float(a.x) / float(b.z));
    ivec2 q = ivec2(int(qx), int(floor(gl_FragCoord.y * float(a.y) / float(a.w))));
    bool side = qx < 0.0 || qx >= float(a.x);
    if (c.z > c.x && q.y >= c.y && q.y < c.w) {        /* the tachometer, moved to the wide image's left corner */
        if (qx >= float(b.w) && qx < float(b.w + c.z - c.x)) {
            ivec2 s = ivec2(int(qx) - b.w + c.x, q.y);
            vec4 f = texelFetch(front, s, 0);
            if (f != texelFetch(prev, s, 0)) { o_col = f; return; }
        }
        if (!side && q.x >= c.x && q.x < c.z) { o_col = texelFetch(hi, h, 0); return; }   /* its old place: the 3D */
    }
    if (q.y < b.x) {                                   /* the band above the race view */
        if (side || texelFetch(bandmask, q, 0).r > 0.5) { o_col = texelFetch(hi, h, 0); return; }
        o_col = texelFetch(front, q, 0);
        return;
    }
    if (side) {
        /* side column: the hi-res image, unless the game's 2D covers both edge pixels of the frame on this row
         * (fades, full-screen overlays): then this side's edge pixel continues sideways. One edge alone is a sprite
         * touching it (the mouse cursor), which must not smear across the side column. */
        ivec2 e = ivec2(qx < 0.0 ? 0 : a.x - 1, q.y), e2 = ivec2(qx < 0.0 ? a.x - 1 : 0, q.y);
        vec4 f = texelFetch(front, e, 0);
        bool both = f != texelFetch(prev, e, 0) && texelFetch(front, e2, 0) != texelFetch(prev, e2, 0);
        o_col = both ? f : texelFetch(hi, h, 0);
        return;
    }
    vec4 g = texelFetch(front, q, 0);
    o_col = g == texelFetch(prev, q, 0) ? texelFetch(hi, h, 0) : g;
}
