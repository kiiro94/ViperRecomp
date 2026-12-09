#version 450
/* High-resolution presentation: where the flipped frame (front, the game's memory) still holds what the GPU wrote
 * (prev, the 1x result of the last batch), show the hi-res image; where the game drew over it afterwards (HUD, text,
 * 2D effects), show the game's pixel, upscaled (nearest). */
layout(location = 0) out vec4 o_col;
layout(set = 2, binding = 0) uniform sampler2D front;
layout(set = 2, binding = 1) uniform sampler2D prev;
layout(set = 2, binding = 2) uniform sampler2D hi;
layout(std140, set = 3, binding = 0) uniform U { ivec4 a; ivec4 b; };   /* a: 1x w, h, hi-res w, h */
void main() {
    ivec2 h = ivec2(gl_FragCoord.xy), q = ivec2(floor(gl_FragCoord.xy * vec2(a.xy) / vec2(a.zw)));
    vec4 g = texelFetch(front, q, 0);
    o_col = g == texelFetch(prev, q, 0) ? texelFetch(hi, h, 0) : g;
}
