/* GPU backend for the Direct3D rasterizer: SDL3 GPU API on Vulkan.
 *
 * raster.c still does everything up to screen-space triangles (vertex loading, transforms, clipping, render-state
 * snapshots). At each flush the queued batch is drawn on the GPU instead of by the CPU bands:
 *   - every render target surface gets a GPU colour texture in RGB565 (bit-identical to the game's 16-bit surfaces)
 *     and a 16-bit depth texture; depth lives only on the GPU (Viewport::Clear records pending depth clears);
 *   - the rectangle of the surface the batch can touch is uploaded from guest memory, drawn into, and read back before
 *     the flush returns, so the game's 2D code (HUD, menus, Blt, Lock) sees exactly what the CPU rasterizer would give;
 *   - textures are uploaded from the rasterizer's ARGB caches (plus a colour-key mask) when their version changes;
 *   - d3d.frag reproduces shade()/outpix() of raster.c; blending and depth testing use fixed-function GPU state.
 * Batches the GPU path cannot take (non-565 targets, several targets at once) fall back to the CPU rasterizer.
 *
 * MSAA (Options > Graphics > Anti-aliasing) follows the CPU rasterizer's rule: at the start of each batch every sample
 * of a pixel is the surface pixel; the batch draws into a multisampled target that is resolved back into the 1x target
 * and read back as usual. Only depth stays per-sample across batches (as the CPU's per-sample depth does). The surface
 * rectangle is uploaded into a separate texture and copied into all samples by a full-screen pass (copy.frag). */
#include "raster.h"
#include <SDL3/SDL.h>
#include <stddef.h>
#include "gpu_shaders.h"

int renderer_want;                                     /* 0 CPU, 1 GPU */
static int renderer_on;                                /* applied value */
static int gpu_failed;
static SDL_GPUDevice *dev;
static SDL_GPUShader *vs, *fs, *fs_copy;
static SDL_GPUSampler *smp;
static SDL_GPUTexture *dummy_tex, *dummy_key;
static SDL_GPUTransferBuffer *upbuf, *downbuf; static u32 upcap, downcap;
static SDL_GPUBuffer *vbuf; static u32 vcap;

struct gtex { SDL_GPUTexture *t, *k; int w, h; u32 ver; int has_key; };
#define MAXCLR 16
struct grt { SDL_GPUTexture *c, *z, *src, *ms, *zms; int w, h, n; int nclr, clr_all; int clr[MAXCLR][4]; };

struct gvert { float pos[4], uv[2], col[4], spec[4]; };
#define AL(n) (((n) + 255u) & ~255u)
struct gunif { int t[4], w[4], m[4], m2[4]; float fogc[4]; };

int gpu_active(void) { return renderer_on && !gpu_failed; }
int gpu_unavailable(void) { return gpu_failed; }

static int zclear_pipeline_ok(void);
static int gpu_init(void) {
    if (dev) return 1;
    if (gpu_failed) return 0;
    if (!SDL_WasInit(SDL_INIT_VIDEO)) SDL_InitSubSystem(SDL_INIT_VIDEO);
    dev = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, getenv("VIPER_GPU_DEBUG") != NULL, "vulkan");
    if (!dev) { fprintf(stderr, "[gpu] no Vulkan device (%s): using the CPU renderer\n", SDL_GetError()); gpu_failed = 1; return 0; }
    if (!SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) ||
        !SDL_GPUTextureSupportsFormat(dev, SDL_GPU_TEXTUREFORMAT_D16_UNORM, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
        fprintf(stderr, "[gpu] device lacks RGB565 or D16 render targets: using the CPU renderer\n");
        SDL_DestroyGPUDevice(dev); dev = NULL; gpu_failed = 1; return 0;
    }
    SDL_GPUShaderCreateInfo si = {0};
    si.entrypoint = "main"; si.format = SDL_GPU_SHADERFORMAT_SPIRV;
    si.code = (const Uint8 *)d3d_vert_spv; si.code_size = sizeof d3d_vert_spv; si.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    vs = SDL_CreateGPUShader(dev, &si);
    si.code = (const Uint8 *)d3d_frag_spv; si.code_size = sizeof d3d_frag_spv; si.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    si.num_samplers = 2; si.num_uniform_buffers = 1;
    fs = SDL_CreateGPUShader(dev, &si);
    si.code = (const Uint8 *)copy_frag_spv; si.code_size = sizeof copy_frag_spv; si.num_samplers = 1; si.num_uniform_buffers = 0;
    fs_copy = SDL_CreateGPUShader(dev, &si);
    SDL_GPUSamplerCreateInfo sci = {0};
    sci.min_filter = sci.mag_filter = SDL_GPU_FILTER_NEAREST; sci.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sci.address_mode_u = sci.address_mode_v = sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    smp = SDL_CreateGPUSampler(dev, &sci);
    if (!vs || !fs || !fs_copy || !smp || !zclear_pipeline_ok()) { fprintf(stderr, "[gpu] setup failed (%s): using the CPU renderer\n", SDL_GetError()); gpu_failed = 1; return 0; }
    SDL_GPUTextureCreateInfo ti = {0};
    ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = ti.height = 1; ti.layer_count_or_depth = 1; ti.num_levels = 1; ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM; dummy_tex = SDL_CreateGPUTexture(dev, &ti);
    ti.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM; dummy_key = SDL_CreateGPUTexture(dev, &ti);
    if (!dummy_tex || !dummy_key) { fprintf(stderr, "[gpu] setup failed (%s): using the CPU renderer\n", SDL_GetError()); gpu_failed = 1; return 0; }
    fprintf(stderr, "[gpu] Vulkan renderer on (%s)\n", SDL_GetGPUDeviceDriver(dev));
    return 1;
}

void gpu_apply_setting(void) {
    int want = renderer_want ? 1 : 0;
    if (want == renderer_on) return;
    if (want && !gpu_init()) { renderer_on = 0; return; }
    renderer_on = want;
    fprintf(stderr, "[gpu] renderer: %s\n", renderer_on ? "GPU (Vulkan)" : "CPU");
}

/* ---- resources ---- */
int raster_msaa_samples(void);
static SDL_GPUSampleCount sc_of(int n) { return n >= 8 ? SDL_GPU_SAMPLECOUNT_8 : n >= 4 ? SDL_GPU_SAMPLECOUNT_4 : n >= 2 ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1; }
static int ms_ok(int n) {
    return SDL_GPUTextureSupportsSampleCount(dev, SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM, sc_of(n)) &&
           SDL_GPUTextureSupportsSampleCount(dev, SDL_GPU_TEXTUREFORMAT_D16_UNORM, sc_of(n));
}
/* the requested sample count, or the nearest the device supports (higher first: lavapipe has 4x and 8x, not 2x) */
static int samples_for(int want) {
    static int last_want = -1, last = 1;
    if (want == last_want) return last;
    int n = 1;
    if (want > 1) {
        static const int order[3][3] = {{2, 4, 8}, {4, 8, 2}, {8, 4, 2}};
        const int *o = order[want >= 8 ? 2 : want >= 4 ? 1 : 0];
        for (int i = 0; i < 3 && n == 1; i++) if (ms_ok(o[i])) n = o[i];
        if (n != want) fprintf(stderr, "[gpu] %dx MSAA not supported by this device, using %s\n", want, n > 1 ? (n == 2 ? "2x" : n == 4 ? "4x" : "8x") : "none");
    }
    last_want = want; last = n;
    return n;
}
static void ensure_buf(SDL_GPUTransferBuffer **b, u32 *cap, u32 need, SDL_GPUTransferBufferUsage use) {
    if (*b && *cap >= need) return;
    if (*b) SDL_ReleaseGPUTransferBuffer(dev, *b);
    u32 n = need + need / 2 + 65536;
    SDL_GPUTransferBufferCreateInfo ci = {use, n, 0};
    *b = SDL_CreateGPUTransferBuffer(dev, &ci); *cap = n;
}
static void release_ms(struct grt *g) {
    if (g->src) SDL_ReleaseGPUTexture(dev, g->src); if (g->ms) SDL_ReleaseGPUTexture(dev, g->ms); if (g->zms) SDL_ReleaseGPUTexture(dev, g->zms);
    g->src = g->ms = g->zms = NULL;
}
static int ensure_ms(struct grt *g, int n) {
    if (n == g->n) return 1;
    release_ms(g);
    g->clr_all = 1;                                       /* depth moves between the 1x and multisampled textures */
    g->n = n;
    if (n == 1) return 1;
    SDL_GPUTextureCreateInfo ti = {0};
    ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = g->w; ti.height = g->h; ti.layer_count_or_depth = 1; ti.num_levels = 1;
    ti.format = SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    g->src = SDL_CreateGPUTexture(dev, &ti);
    ti.sample_count = sc_of(n); ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    g->ms = SDL_CreateGPUTexture(dev, &ti);
    ti.format = SDL_GPU_TEXTUREFORMAT_D16_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    g->zms = SDL_CreateGPUTexture(dev, &ti);
    if (!g->src || !g->ms || !g->zms) {
        fprintf(stderr, "[gpu] %dx multisample target failed (%s)\n", n, SDL_GetError());
        release_ms(g); g->n = 0; return 0;
    }
    fprintf(stderr, "[gpu] %dx multisample target for %dx%d\n", n, g->w, g->h);
    return 1;
}
static struct grt *target_of(struct surf *t, int n) {
    struct grt *g = t->grt;
    if (g && (g->w != t->w || g->h != t->h)) {
        SDL_ReleaseGPUTexture(dev, g->c); if (g->z) SDL_ReleaseGPUTexture(dev, g->z); release_ms(g); free(g); g = t->grt = NULL;
    }
    if (g) return ensure_ms(g, n) ? g : NULL;
    g = calloc(1, sizeof *g); g->w = t->w; g->h = t->h; g->clr_all = 1; g->n = 1;
    SDL_GPUTextureCreateInfo ti = {0};
    ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = t->w; ti.height = t->h; ti.layer_count_or_depth = 1; ti.num_levels = 1;
    ti.format = SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    g->c = SDL_CreateGPUTexture(dev, &ti);
    ti.format = SDL_GPU_TEXTUREFORMAT_D16_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    g->z = SDL_CreateGPUTexture(dev, &ti);
    if (!g->c || !g->z) {
        fprintf(stderr, "[gpu] render target %dx%d failed (%s)\n", t->w, t->h, SDL_GetError());
        if (g->c) SDL_ReleaseGPUTexture(dev, g->c); if (g->z) SDL_ReleaseGPUTexture(dev, g->z); free(g); return NULL;
    }
    t->grt = g;
    return ensure_ms(g, n) ? g : NULL;
}
void gpu_clear_z(struct surf *t, int x0, int y0, int x1, int y1) {
    struct grt *g = t->grt; if (!g) return;
    if (x0 <= 0 && y0 <= 0 && x1 >= g->w && y1 >= g->h) { g->clr_all = 1; g->nclr = 0; return; }
    if (g->clr_all) return;
    if (g->nclr == MAXCLR) { g->clr_all = 1; return; }      /* should not happen; over-clearing is the safe side */
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > g->w) x1 = g->w; if (y1 > g->h) y1 = g->h;
    if (x0 >= x1 || y0 >= y1) return;
    int *r = g->clr[g->nclr++]; r[0] = x0; r[1] = y0; r[2] = x1; r[3] = y1;
}
/* upload the texture caches of t into the copy pass when they changed; bytes are staged at *off in the upload buffer */
static struct gtex *texture_of(struct surf *t) {
    struct gtex *g = t->gtex;
    if (g && (g->w != t->w || g->h != t->h)) { SDL_ReleaseGPUTexture(dev, g->t); if (g->k) SDL_ReleaseGPUTexture(dev, g->k); free(g); g = t->gtex = NULL; }
    if (!g) {
        g = calloc(1, sizeof *g); g->w = t->w; g->h = t->h; g->ver = t->tver - 1;
        SDL_GPUTextureCreateInfo ti = {0};
        ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = t->w; ti.height = t->h; ti.layer_count_or_depth = 1; ti.num_levels = 1;
        ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER; ti.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        g->t = SDL_CreateGPUTexture(dev, &ti);
        ti.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM; g->k = SDL_CreateGPUTexture(dev, &ti);
        if (!g->t || !g->k) {
            fprintf(stderr, "[gpu] texture %dx%d failed (%s)\n", t->w, t->h, SDL_GetError());
            if (g->t) SDL_ReleaseGPUTexture(dev, g->t); if (g->k) SDL_ReleaseGPUTexture(dev, g->k); free(g); return NULL;
        }
        t->gtex = g;
    }
    return g;
}

/* ---- pipelines, keyed by the fixed-function state ---- */
struct pkey { u8 ablend, sbl, dbl, zon, zfunc, zw, hasz, n; };
static struct { struct pkey k; SDL_GPUGraphicsPipeline *p; } pipes[128]; static int npipes;
static SDL_GPUBlendFactor bf(int d3d) {
    switch (d3d) {
    case 1: return SDL_GPU_BLENDFACTOR_ZERO; case 2: return SDL_GPU_BLENDFACTOR_ONE;
    case 3: return SDL_GPU_BLENDFACTOR_SRC_COLOR; case 4: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return SDL_GPU_BLENDFACTOR_SRC_ALPHA; case 6: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return SDL_GPU_BLENDFACTOR_DST_ALPHA; case 8: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return SDL_GPU_BLENDFACTOR_DST_COLOR; case 10: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR;
    case 11: return SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE;
    default: return SDL_GPU_BLENDFACTOR_ONE;
    }
}
static SDL_GPUCompareOp cmpop(int d3d) {
    switch (d3d) {
    case 1: return SDL_GPU_COMPAREOP_NEVER; case 2: return SDL_GPU_COMPAREOP_LESS; case 3: return SDL_GPU_COMPAREOP_EQUAL;
    case 4: return SDL_GPU_COMPAREOP_LESS_OR_EQUAL; case 5: return SDL_GPU_COMPAREOP_GREATER; case 6: return SDL_GPU_COMPAREOP_NOT_EQUAL;
    case 7: return SDL_GPU_COMPAREOP_GREATER_OR_EQUAL; default: return SDL_GPU_COMPAREOP_ALWAYS;
    }
}
static SDL_GPUGraphicsPipeline *pipeline(const struct pkey *k) {
    for (int i = 0; i < npipes; i++) if (!memcmp(&pipes[i].k, k, sizeof *k)) return pipes[i].p;
    SDL_GPUVertexAttribute at[4] = {
        {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(struct gvert, pos)}, {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(struct gvert, uv)},
        {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(struct gvert, col)}, {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(struct gvert, spec)}};
    SDL_GPUVertexBufferDescription vb = {0, sizeof(struct gvert), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
    SDL_GPUColorTargetDescription ct = {0};
    ct.format = SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM;
    if (k->ablend) {
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = ct.blend_state.src_alpha_blendfactor = bf(k->sbl);
        ct.blend_state.dst_color_blendfactor = ct.blend_state.dst_alpha_blendfactor = bf(k->dbl);
        ct.blend_state.color_blend_op = ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    }
    SDL_GPUGraphicsPipelineCreateInfo pi = {0};
    pi.vertex_shader = vs; pi.fragment_shader = fs; pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pi.vertex_input_state.vertex_buffer_descriptions = &vb; pi.vertex_input_state.num_vertex_buffers = 1;
    pi.vertex_input_state.vertex_attributes = at; pi.vertex_input_state.num_vertex_attributes = 4;
    pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;             /* culled on the CPU, as in raster.c */
    pi.rasterizer_state.enable_depth_clip = false;
    pi.multisample_state.sample_count = sc_of(k->n);
    if (k->hasz) {
        pi.depth_stencil_state.enable_depth_test = k->zon || k->zw;
        pi.depth_stencil_state.compare_op = k->zon ? cmpop(k->zfunc) : SDL_GPU_COMPAREOP_ALWAYS;
        pi.depth_stencil_state.enable_depth_write = k->zw;
        pi.target_info.has_depth_stencil_target = true; pi.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    }
    pi.target_info.color_target_descriptions = &ct; pi.target_info.num_color_targets = 1;
    SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    if (!p) { fprintf(stderr, "[gpu] pipeline failed: %s\n", SDL_GetError()); return NULL; }
    if (npipes < 128) { pipes[npipes].k = *k; pipes[npipes++].p = p; }
    return p;
}
/* depth-only quad used for partial depth clears: depth test ALWAYS, write 1.0, colour writes off; one per sample
 * count. With copy != 0: the MSAA load pass instead (copy.frag, colour writes on, depth untouched). */
static SDL_GPUGraphicsPipeline *zclear_pipes[4], *copy_pipes[4][2];
static SDL_GPUGraphicsPipeline *aux_pipeline(int n, int copy, int hasz) {
    int li = n >= 8 ? 3 : n >= 4 ? 2 : n >= 2 ? 1 : 0;
    SDL_GPUGraphicsPipeline **slot = copy ? &copy_pipes[li][hasz] : &zclear_pipes[li];
    if (*slot) return *slot;
    SDL_GPUVertexAttribute at[4] = {
        {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(struct gvert, pos)}, {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(struct gvert, uv)},
        {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(struct gvert, col)}, {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(struct gvert, spec)}};
    SDL_GPUVertexBufferDescription vb = {0, sizeof(struct gvert), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
    SDL_GPUColorTargetDescription ct = {0};
    ct.format = SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM;
    if (!copy) { ct.blend_state.enable_color_write_mask = true; ct.blend_state.color_write_mask = 0; }
    SDL_GPUGraphicsPipelineCreateInfo pi = {0};
    pi.vertex_shader = vs; pi.fragment_shader = copy ? fs_copy : fs; pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pi.vertex_input_state.vertex_buffer_descriptions = &vb; pi.vertex_input_state.num_vertex_buffers = 1;
    pi.vertex_input_state.vertex_attributes = at; pi.vertex_input_state.num_vertex_attributes = 4;
    pi.multisample_state.sample_count = sc_of(n);
    if (!copy || hasz) {
        pi.depth_stencil_state.enable_depth_test = !copy; pi.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_ALWAYS; pi.depth_stencil_state.enable_depth_write = !copy;
        pi.target_info.has_depth_stencil_target = true; pi.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    }
    pi.target_info.color_target_descriptions = &ct; pi.target_info.num_color_targets = 1;
    *slot = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    if (!*slot) fprintf(stderr, "[gpu] %s pipeline (%dx) failed: %s\n", copy ? "MSAA load" : "depth-clear", n, SDL_GetError());
    return *slot;
}
static int zclear_pipeline_ok(void) { return aux_pipeline(1, 0, 1) != NULL; }

/* ---- the batch ---- */
static struct gvert *verts; static size_t vcapn;
struct run { int st, first, count; };
static struct run *runs; static size_t ncap_runs;

static inline void push_vert(struct gvert *o, const struct svx *s, const struct svx *flat, float W, float H) {
    float iw = s->iw > 0 ? s->iw : 1, w = 1 / iw;
    float nx = s->x / W * 2 - 1, ny = 1 - s->y / H * 2;
    o->pos[0] = nx * w; o->pos[1] = ny * w; o->pos[2] = s->z * w; o->pos[3] = w;
    o->uv[0] = s->uw / iw; o->uv[1] = s->vw / iw;
    const struct svx *c = flat ? flat : s;
    o->col[0] = c->r; o->col[1] = c->g; o->col[2] = c->b; o->col[3] = c->a;
    o->spec[0] = c->sr; o->spec[1] = c->sg; o->spec[2] = c->sb; o->spec[3] = c->fog;
}

/* Clip a screen-space polygon to [x0,x1]x[y0,y1]. Every svx field is linear in screen space (z, 1/w, u/w, v/w and the
 * colours), so plain linear interpolation is exact. Near-plane clipping in raster.c can leave vertices hundreds of
 * thousands of pixels off-screen; GPUs must not see those (they were dropped by lavapipe and hung a Radeon). */
static int clip_axis(const struct svx *in, int n, struct svx *out, int axis, float lim, int keep_less) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        const struct svx *a = &in[i], *b = &in[(i + 1) % n];
        float va = axis ? a->y : a->x, vb = axis ? b->y : b->x;
        int ina = keep_less ? va <= lim : va >= lim, inb = keep_less ? vb <= lim : vb >= lim;
        if (ina) out[m++] = *a;
        if (ina != inb) {
            float t = (lim - va) / (vb - va);
            const float *pa = &a->x, *pb = &b->x; float *po = &out[m].x;
            for (int k = 0; k < (int)(sizeof(struct svx) / sizeof(float)); k++) po[k] = pa[k] + (pb[k] - pa[k]) * t;
            m++;
        }
    }
    return m;
}
static int clip_rect(const struct svx *tri, struct svx *out, float x0, float y0, float x1, float y1) {
    struct svx a[9], b[9]; int n = 3;
    memcpy(a, tri, 3 * sizeof *a);
    n = clip_axis(a, n, b, 0, x0, 0); if (n < 3) return 0;
    n = clip_axis(b, n, a, 0, x1, 1); if (n < 3) return 0;
    n = clip_axis(a, n, b, 1, y0, 0); if (n < 3) return 0;
    n = clip_axis(b, n, out, 1, y1, 1);
    return n < 3 ? 0 : n;
}

/* returns 1 if the batch was drawn (and read back into guest memory, or into out_copy if given) */
int gpu_flush(const struct qtri *tq, size_t ntq, const struct rstate *sq, size_t nsq, u16 *out_copy) {
    if (!gpu_active() || !ntq || !nsq || !dev) return 0;
    struct surf *T = sq[0].T;
    for (size_t i = 0; i < nsq; i++) if (sq[i].T != T || !sq[i].is565) return 0;     /* one 565 target per batch */
    if (!T || T->bpp != 16) return 0;
    int W = T->w, H = T->h, hasz = sq[0].Z != NULL;
    for (size_t i = 0; i < nsq; i++) if ((sq[i].Z != NULL) != hasz) return 0;

    /* triangles -> vertices (culled like raster_tri_band), runs of equal state; region the batch can touch */
    if (vcapn < ntq * 15 + 3) { vcapn = ntq * 15 + 1024; verts = realloc(verts, vcapn * sizeof *verts); }   /* up to 7-gons */
    if (ncap_runs < ntq + 1) { ncap_runs = ntq + 64; runs = realloc(runs, ncap_runs * sizeof *runs); }
    size_t nv = 0, nr = 0;
    int rx0 = W, ry0 = H, rx1 = 0, ry1 = 0;
    for (size_t i = 0; i < ntq; i++) {
        const struct svx *a = &tq[i].v[0], *b = &tq[i].v[1], *c = &tq[i].v[2];
        const struct rstate *S = &sq[tq[i].st];
        float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
        if (area == 0 || !isfinite(area)) continue;
        if ((S->cull == 2 && area > 0) || (S->cull == 3 && area < 0)) continue;
        int cx0 = S->clx0 > 0 ? S->clx0 : 0, cy0 = S->cly0 > 0 ? S->cly0 : 0, cx1 = S->clx1 < W ? S->clx1 : W, cy1 = S->cly1 < H ? S->cly1 : H;
        if (cx0 >= cx1 || cy0 >= cy1) continue;
        int bad = 0;
        for (int k = 0; k < 3; k++) { const struct svx *v = &tq[i].v[k];
            bad |= !isfinite(v->z) || !isfinite(v->iw) || !(v->iw > 0) || !isfinite(v->uw) || !isfinite(v->vw); }
        if (bad) continue;
        float fx0 = fminf(a->x, fminf(b->x, c->x)), fx1 = fmaxf(a->x, fmaxf(b->x, c->x));
        float fy0 = fminf(a->y, fminf(b->y, c->y)), fy1 = fmaxf(a->y, fmaxf(b->y, c->y));
        int bx0 = (int)floorf(fx0), by0 = (int)floorf(fy0), bx1 = (int)ceilf(fx1) + 1, by1 = (int)ceilf(fy1) + 1;
        if (bx0 < cx0) bx0 = cx0; if (by0 < cy0) by0 = cy0; if (bx1 > cx1) bx1 = cx1; if (by1 > cy1) by1 = cy1;
        if (bx0 >= bx1 || by0 >= by1) continue;
        if (bx0 < rx0) rx0 = bx0; if (by0 < ry0) ry0 = by0; if (bx1 > rx1) rx1 = bx1; if (by1 > ry1) ry1 = by1;
        struct svx flatv = *a;                       /* flat shading: the first vertex's colours, before clipping */
        const struct svx *flat = S->gour ? NULL : &flatv;
        struct svx poly[9];
        int np = clip_rect(tq[i].v, poly, (float)cx0, (float)cy0, (float)cx1, (float)cy1);
        if (np < 3) continue;
        int first = (int)nv;
        for (int k = 1; k + 1 < np; k++) {
            push_vert(&verts[nv], &poly[0], flat, W, H); push_vert(&verts[nv + 1], &poly[k], flat, W, H); push_vert(&verts[nv + 2], &poly[k + 1], flat, W, H);
            nv += 3;
        }
        int cnt = (int)nv - first;
        if (nr && runs[nr - 1].st == tq[i].st && runs[nr - 1].first + runs[nr - 1].count == first) runs[nr - 1].count += cnt;
        else { runs[nr].st = tq[i].st; runs[nr].first = first; runs[nr].count = cnt; nr++; }
    }
    if (!nv) return 1;
    /* one triangle covering the whole target at depth 1 (z = w = 1), for partial depth clears */
    int zclear_first = (int)nv;
    { static const float cl[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
      for (int i = 0; i < 3; i++) { memset(&verts[nv + i], 0, sizeof verts[0]); verts[nv + i].pos[0] = cl[i][0]; verts[nv + i].pos[1] = cl[i][1]; verts[nv + i].pos[2] = 1; verts[nv + i].pos[3] = 1; } }
    size_t nv_all = nv + 3;
    int ns = samples_for(raster_msaa_samples());
    struct grt *g = target_of(T, ns);
    if (!g) return 0;
    if (g->n != ns) ns = g->n = 1;                        /* multisample target failed: draw without */
    if (ns > 1 && (!aux_pipeline(ns, 1, hasz) || (hasz && !aux_pipeline(ns, 0, 1)))) ns = 1;
    int rw = rx1 - rx0, rh = ry1 - ry0;

    /* textures that need (re)uploading */
    u32 up_tex = 0;
    for (size_t i = 0; i < nsq; i++) {
        struct surf *x = sq[i].tex; if (!x || !sq[i].tc) continue;
        struct gtex *gt = texture_of(x);
        if (!gt) return 0;
        if (gt->ver != x->tver) up_tex += AL((u32)x->w * x->h * 4) + AL((u32)x->w * x->h);
    }
    /* sections of the upload buffer start on 256-byte boundaries: Vulkan requires copy offsets aligned to the texel
     * size, and an unaligned BGRA upload made one GPU hang */
    u32 vbytes = AL(nv_all * sizeof(struct gvert)), cbytes = AL((u32)rw * rh * 2);
    ensure_buf(&upbuf, &upcap, vbytes + cbytes + up_tex, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD);
    ensure_buf(&downbuf, &downcap, cbytes, SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD);
    if (!vbuf || vcap < vbytes) {
        if (vbuf) SDL_ReleaseGPUBuffer(dev, vbuf);
        vcap = vbytes * 2 + 65536; SDL_GPUBufferCreateInfo bi = {SDL_GPU_BUFFERUSAGE_VERTEX, vcap, 0}; vbuf = SDL_CreateGPUBuffer(dev, &bi);
    }
    u8 *up = upbuf && downbuf && vbuf ? SDL_MapGPUTransferBuffer(dev, upbuf, true) : NULL;
    if (!up) { fprintf(stderr, "[gpu] buffers failed (%s): switching to the CPU renderer\n", SDL_GetError()); gpu_failed = 1; return 0; }
    memcpy(up, verts, nv_all * sizeof(struct gvert));
    u8 *crow = up + vbytes;
    for (int y = 0; y < rh; y++) memcpy(crow + (size_t)y * rw * 2, G + T->data + (size_t)(ry0 + y) * T->pitch + rx0 * 2, (size_t)rw * 2);
    u32 off = vbytes + cbytes;
    struct tupl { struct gtex *g; u32 off; };
    static struct tupl *tup; static size_t tupcap; int ntup = 0;
    if (tupcap < nsq) { tupcap = nsq + 16; tup = realloc(tup, tupcap * sizeof *tup); }
    for (size_t i = 0; i < nsq; i++) {
        struct surf *x = sq[i].tex; if (!x || !sq[i].tc) continue;
        struct gtex *gt = x->gtex;
        if (gt->ver == x->tver) continue;
        int dup = 0; for (int k = 0; k < ntup; k++) dup |= tup[k].g == gt; if (dup) continue;
        size_t n = (size_t)x->w * x->h;
        u8 *kd = up + off + AL((u32)n * 4);
        memcpy(up + off, x->tcache, n * 4);
        if (x->tkey) for (size_t p = 0; p < n; p++) kd[p] = x->tkey[p] ? 255 : 0; else memset(kd, 0, n);
        tup[ntup].g = gt; tup[ntup].off = off; ntup++;
        off += AL((u32)n * 4) + AL((u32)n);
        gt->ver = x->tver;
    }
    SDL_UnmapGPUTransferBuffer(dev, upbuf);

    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    { SDL_GPUTransferBufferLocation src = {upbuf, 0}; SDL_GPUBufferRegion dst = {vbuf, 0, vbytes}; SDL_UploadToGPUBuffer(cp, &src, &dst, false); }
    { SDL_GPUTextureTransferInfo src = {upbuf, vbytes, (Uint32)rw, (Uint32)rh};
      SDL_GPUTextureRegion dst = {0}; dst.texture = ns > 1 ? g->src : g->c; dst.x = rx0; dst.y = ry0; dst.w = rw; dst.h = rh; dst.d = 1;
      SDL_UploadToGPUTexture(cp, &src, &dst, false); }
    for (int k = 0; k < ntup; k++) {
        struct gtex *gt = tup[k].g; Uint32 n = (Uint32)gt->w * gt->h;
        SDL_GPUTextureTransferInfo src = {upbuf, tup[k].off, (Uint32)gt->w, (Uint32)gt->h};
        SDL_GPUTextureRegion dst = {0}; dst.texture = gt->t; dst.w = gt->w; dst.h = gt->h; dst.d = 1;
        SDL_UploadToGPUTexture(cp, &src, &dst, false);
        src.offset = tup[k].off + AL(n * 4); dst.texture = gt->k;
        SDL_UploadToGPUTexture(cp, &src, &dst, false);
    }
    SDL_EndGPUCopyPass(cp);

    SDL_GPUColorTargetInfo ct = {0};
    ct.texture = g->c; ct.load_op = SDL_GPU_LOADOP_LOAD; ct.store_op = SDL_GPU_STOREOP_STORE;
    if (ns > 1) {                                         /* draw multisampled, resolve into the 1x target */
        ct.texture = g->ms; ct.load_op = SDL_GPU_LOADOP_DONT_CARE; ct.store_op = SDL_GPU_STOREOP_RESOLVE; ct.resolve_texture = g->c;
    }
    SDL_GPUDepthStencilTargetInfo zt = {0};
    zt.texture = ns > 1 ? g->zms : g->z; zt.load_op = g->clr_all ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD; zt.clear_depth = 1;
    zt.store_op = SDL_GPU_STOREOP_STORE; zt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE; zt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cb, &ct, 1, hasz ? &zt : NULL);
    SDL_GPUViewport vpt = {0, 0, (float)W, (float)H, 0, 1}; SDL_SetGPUViewport(rp, &vpt);
    SDL_GPUBufferBinding bb = {vbuf, 0}; SDL_BindGPUVertexBuffers(rp, 0, &bb, 1);
    g->clr_all = 0;
    if (ns > 1) {                                         /* every sample starts as the surface pixel */
        SDL_BindGPUGraphicsPipeline(rp, aux_pipeline(ns, 1, hasz));
        SDL_GPUTextureSamplerBinding tsb = {g->src, smp}; SDL_BindGPUFragmentSamplers(rp, 0, &tsb, 1);
        SDL_Rect sc = {0, 0, W, H}; SDL_SetGPUScissor(rp, &sc);
        SDL_DrawGPUPrimitives(rp, 3, 1, zclear_first, 0);
    }
    if (hasz && g->nclr) {                               /* partial depth clears recorded by Viewport::Clear */
        SDL_BindGPUGraphicsPipeline(rp, aux_pipeline(ns, 0, 1));
        SDL_GPUTextureSamplerBinding tsb[2] = {{dummy_tex, smp}, {dummy_key, smp}}; SDL_BindGPUFragmentSamplers(rp, 0, tsb, 2);
        struct gunif u = {0}; SDL_PushGPUFragmentUniformData(cb, 0, &u, sizeof u);
        for (int i = 0; i < g->nclr; i++) {
            int *r = g->clr[i];
            SDL_Rect sc = {r[0], r[1], r[2] - r[0], r[3] - r[1]}; if (sc.w <= 0 || sc.h <= 0) continue;
            SDL_SetGPUScissor(rp, &sc);
            SDL_DrawGPUPrimitives(rp, 3, 1, zclear_first, 0);
        }
        g->nclr = 0;
    }
    SDL_GPUGraphicsPipeline *curp = NULL;
    for (size_t r = 0; r < nr; r++) {
        const struct rstate *S = &sq[runs[r].st];
        struct pkey k = {(u8)(S->ablend != 0), (u8)S->sbl, (u8)S->dbl, (u8)(S->zen != 0), (u8)S->zfunc, (u8)(S->zw != 0), (u8)hasz, (u8)ns};
        if (!hasz) { k.zon = k.zw = 0; k.zfunc = 0; }
        SDL_GPUGraphicsPipeline *p = pipeline(&k); if (!p) continue;
        if (p != curp) { SDL_BindGPUGraphicsPipeline(rp, p); curp = p; }
        int cx0 = S->clx0 > 0 ? S->clx0 : 0, cy0 = S->cly0 > 0 ? S->cly0 : 0, cx1 = S->clx1 < W ? S->clx1 : W, cy1 = S->cly1 < H ? S->cly1 : H;
        SDL_Rect sc = {cx0, cy0, cx1 - cx0, cy1 - cy0}; SDL_SetGPUScissor(rp, &sc);
        struct gtex *gt = (S->tex && S->tc) ? S->tex->gtex : NULL;
        SDL_GPUTextureSamplerBinding tsb[2] = {{gt ? gt->t : dummy_tex, smp}, {gt ? gt->k : dummy_key, smp}};
        SDL_BindGPUFragmentSamplers(rp, 0, tsb, 2);
        struct gunif u = {{gt != NULL, S->filter, S->tblend, S->tex_alpha}, {S->wrapu, S->wrapv, S->tk != NULL, !S->ablend},
                          {S->spec, S->fogon, S->atest, S->afunc}, {S->aref, 0, 0, 0}, {S->fr, S->fg, S->fb, 0}};
        SDL_PushGPUFragmentUniformData(cb, 0, &u, sizeof u);
        SDL_DrawGPUPrimitives(rp, runs[r].count, 1, runs[r].first, 0);
    }
    SDL_EndGPURenderPass(rp);

    cp = SDL_BeginGPUCopyPass(cb);
    { SDL_GPUTextureRegion src = {0}; src.texture = g->c; src.x = rx0; src.y = ry0; src.w = rw; src.h = rh; src.d = 1;
      SDL_GPUTextureTransferInfo dst = {downbuf, 0, (Uint32)rw, (Uint32)rh}; SDL_DownloadFromGPUTexture(cp, &src, &dst); }
    SDL_EndGPUCopyPass(cp);
    SDL_GPUFence *fe = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    if (!fe) { fprintf(stderr, "[gpu] submit failed (%s): switching to the CPU renderer\n", SDL_GetError()); gpu_failed = 1; return 0; }
    SDL_WaitForGPUFences(dev, true, &fe, 1); SDL_ReleaseGPUFence(dev, fe);
    const u8 *down = SDL_MapGPUTransferBuffer(dev, downbuf, false);
    for (int y = 0; y < rh; y++) {
        u8 *dst = out_copy ? (u8 *)(out_copy + (size_t)(ry0 + y) * W + rx0) : G + T->data + (size_t)(ry0 + y) * T->pitch + rx0 * 2;
        memcpy(dst, down + (size_t)y * rw * 2, (size_t)rw * 2);
    }
    SDL_UnmapGPUTransferBuffer(dev, downbuf);
    return 1;
}
