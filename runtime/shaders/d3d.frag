#version 450
/* Fixed-function Direct3D 5 pixel pipeline, matching shade()/outpix() in raster.c. */
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_colw;     /* colour * w: see d3d.vert */
layout(location = 2) in vec4 v_specw;
layout(location = 0) out vec4 o_col;
layout(set = 2, binding = 0) uniform sampler2D tex;      /* texture, BGRA8 (sampled as rgba) */
layout(set = 2, binding = 1) uniform sampler2D keytex;   /* colour-key mask, R8: 1 = keyed texel */
layout(std140, set = 3, binding = 0) uniform U {
    ivec4 t;      /* x has texture, y bilinear, z texture blend mode, w texture has alpha */
    ivec4 w;      /* x wrap u, y wrap v, z has colour key, w quantize output (no alpha blending) */
    ivec4 m;      /* x specular, y fog, z alpha test, w alpha func */
    ivec4 m2;     /* x alpha ref */
    vec4 fogc;
};

int clamp255(float v) { return clamp(int(v * 255.0 + 0.5), 0, 255); }
bool cmpf(int f, int a, int r) {
    if (f == 1) return false; if (f == 2) return a < r; if (f == 3) return a == r; if (f == 4) return a <= r;
    if (f == 5) return a > r; if (f == 6) return a != r; if (f == 7) return a >= r; return true;
}
/* the final clamp keeps every texelFetch in bounds whatever the coordinate (huge, NaN): out-of-bounds fetches are
 * undefined in Vulkan and can hang a GPU */
int wrapc(int c, int n, int wrap) {
    if (wrap != 0) c = (n & (n - 1)) == 0 ? c & (n - 1) : c - n * int(floor(float(c) / float(n)));
    return clamp(c, 0, n - 1);
}
uvec4 texel(ivec2 p) { return uvec4(texelFetch(tex, p, 0) * 255.0 + 0.5); }   /* r g b a, 0..255 */
bool keyed(ivec2 p) { return w.z != 0 && texelFetch(keytex, p, 0).r > 0.5; }

void main() {
    vec4 v_col = v_colw * gl_FragCoord.w, v_spec = v_specw * gl_FragCoord.w;
    vec4 c = v_col;
    if (t.x != 0) {
        ivec2 ts = textureSize(tex, 0);
        vec4 ft;
        if (t.y != 0) {
            float fu = v_uv.x * float(ts.x) - 0.5, fv = v_uv.y * float(ts.y) - 0.5;
            float flu = floor(fu), flv = floor(fv);
            int ix = int(flu), iy = int(flv); float dx = fu - flu, dy = fv - flv;
            int x0 = wrapc(ix, ts.x, w.x), x1 = wrapc(ix + 1, ts.x, w.x), y0 = wrapc(iy, ts.y, w.y), y1 = wrapc(iy + 1, ts.y, w.y);
            ivec2 p0 = ivec2(x0, y0), p1 = ivec2(x1, y0), p2 = ivec2(x0, y1), p3 = ivec2(x1, y1);
            bool k0 = keyed(p0), k1 = keyed(p1), k2 = keyed(p2), k3 = keyed(p3);
            if (!(k0 || k1 || k2 || k3)) {
                /* integer path of raster.c: 8-bit weights, rounded lerps */
                uint wx = uint(dx * 256.0), wy = uint(dy * 256.0);
                uvec4 a = texel(p0), b = texel(p1), cc = texel(p2), d = texel(p3);
                uvec4 top = (a * (256u - wx) + b * wx + 128u) >> 8, bot = (cc * (256u - wx) + d * wx + 128u) >> 8;
                uvec4 r = (top * (256u - wy) + bot * wy + 128u) >> 8;
                ft = vec4(r) * (1.0 / 255.0);
            } else {
                /* float path: keyed texels drop out of the filter */
                float wt0 = (1.0 - dx) * (1.0 - dy), wt1 = dx * (1.0 - dy), wt2 = (1.0 - dx) * dy, wt3 = dx * dy;
                vec4 s = vec4(0.0); float sw = 0.0;
                if (!k0) { s += vec4(texel(p0)) * wt0; sw += wt0; }
                if (!k1) { s += vec4(texel(p1)) * wt1; sw += wt1; }
                if (!k2) { s += vec4(texel(p2)) * wt2; sw += wt2; }
                if (!k3) { s += vec4(texel(p3)) * wt3; sw += wt3; }
                if (sw < 0.5) discard;
                ft = s * (1.0 / (255.0 * sw));
            }
        } else {
            ivec2 p = ivec2(wrapc(int(floor(v_uv.x * float(ts.x))), ts.x, w.x), wrapc(int(floor(v_uv.y * float(ts.y))), ts.y, w.y));
            if (keyed(p)) discard;
            ft = vec4(texel(p)) * (1.0 / 255.0);
        }
        int tb = t.z;
        if (tb == 1) c = ft;                                                  /* DECAL */
        else if (tb == 3 || tb == 6) { c.rgb = ft.rgb; if (t.w != 0) c.a = ft.a; }  /* DECALALPHA / COPY */
        else if (tb == 2) { c.rgb *= ft.rgb; if (t.w != 0) c.a = ft.a; }        /* MODULATE */
        else c *= ft;                                                         /* MODULATEALPHA */
    }
    if (m.x != 0) c.rgb += v_spec.rgb;
    if (m.y != 0) { float f = clamp(v_spec.a, 0.0, 1.0); c.rgb = c.rgb * f + fogc.rgb * (1.0 - f); }
    if (m.z != 0 && !cmpf(m.w, clamp255(c.a), m2.x)) discard;
    c.a = clamp(c.a, 0.0, 1.0);
    if (w.w != 0) {
        /* no blending: quantize exactly like the CPU path (8-bit round, then truncate to 5/6/5 bits) */
        c.r = float(clamp255(c.r) >> 3) / 31.0; c.g = float(clamp255(c.g) >> 2) / 63.0; c.b = float(clamp255(c.b) >> 3) / 31.0;
    }
    o_col = c;
}
