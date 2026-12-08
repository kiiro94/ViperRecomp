#version 450
/* Vertices arrive already transformed, clipped and projected by raster.c: pos is the clip-space position rebuilt from
 * the screen position (x*w, y*w, z*w, w), so the GPU interpolates uv perspective-correctly like the CPU rasterizer.
 * Colours, specular and fog must be linear in screen space, also like the CPU path. Rather than `noperspective`
 * (which lavapipe's clipper gets wrong) they are sent premultiplied by w and perspective-interpolated; the fragment
 * shader multiplies by gl_FragCoord.w (= 1/w, itself screen-linear), which gives exactly the screen-linear value. */
layout(location = 0) in vec4 in_pos;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_col;
layout(location = 3) in vec4 in_spec;            /* rgb specular, a = fog factor */
layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_col;
layout(location = 2) out vec4 v_spec;
void main() { gl_Position = in_pos; v_uv = in_uv; v_col = in_col * in_pos.w; v_spec = in_spec * in_pos.w; }
