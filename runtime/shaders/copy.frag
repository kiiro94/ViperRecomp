#version 450
/* MSAA load pass: every sample of the multisampled target starts as the surface pixel (uploaded into src), like the
 * first touch of a pixel in the CPU rasterizer's MSAA path. */
layout(location = 0) out vec4 o_col;
layout(set = 2, binding = 0) uniform sampler2D src;
void main() { o_col = texelFetch(src, ivec2(gl_FragCoord.xy), 0); }
