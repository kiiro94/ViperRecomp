#version 450
/* High-resolution rendering, start of a batch: hi-res pixels whose 1x surface pixel (src, just uploaded from the
 * game's memory) differs from the last GPU result at 1x (prev) were changed by the game's 2D code since the last
 * batch; they take the new value (upscaled, nearest). The others keep their hi-res content. */
layout(location = 0) out vec4 o_col;
layout(set = 2, binding = 0) uniform sampler2D src;
layout(set = 2, binding = 1) uniform sampler2D prev;
layout(std140, set = 3, binding = 0) uniform U { ivec4 a; ivec4 b; };   /* a: 1x w, h, hi-res w, h; b.x: copy every pixel */
void main() {
    ivec2 q = ivec2(floor(gl_FragCoord.xy * vec2(a.xy) / vec2(a.zw)));
    vec4 g = texelFetch(src, q, 0);
    if (b.x == 0 && g == texelFetch(prev, q, 0)) discard;
    o_col = g;
}
