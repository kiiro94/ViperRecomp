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
 * rectangle is uploaded into a separate texture and copied into all samples by a full-screen pass (copy.frag).
 *
 * Resolution (Options > Graphics > Resolution) draws the 3D at a chosen size above the game's own (any factor, e.g.
 * 1920x1440 for the game's 1024x768 is 1.875x):
 *   - each target has a hi-res colour image (hi, ping-ponged when MSAA resolves into it) and hi-res depth;
 *   - at the start of a batch, pixels the game's 2D code changed since the last batch (surface != last 1x result)
 *     are copied into the hi-res image, upscaled (hload.frag); the batch is drawn at the hi-res size; the 1x result
 *     for the game's memory is the box-filtered hi-res image (down.frag), read back as usual;
 *   - at presentation, gpu_compose() builds the window image: the hi-res pixel where the flipped frame still holds
 *     the GPU's 1x result, else the game's own pixel, upscaled (HUD, text: comp.frag).
 * Widescreen (a custom size wider than 4:3): the surface maps to the centre of the hi-res image (x -> ox + x * cw / w,
 * same scale vertically). Batches whose clip rectangle spans the surface's full width (the race view, not the mirror)
 * are clipped to the whole hi-res width instead, so the geometry the game sends beyond its 4:3 view fills the sides
 * (hor+); full-width colour and depth clears extend to the sides too.
 * The band above the race view: the race view is a full-width viewport that starts below the top HUD's strip
 * (1024x704 at y 64) and reaches the bottom; with a hi-res image it is also drawn up to the top (its clears too), and
 * at presentation the band shows it wherever the game's strip is background: black pixels connected to the band's
 * edges (band_mask, computed from the frame), so the HUD panels and their own black details stay. */
#include "raster.h"
#include <SDL3/SDL.h>
#include <stddef.h>
#include "gpu_shaders.h"

int renderer_want;                                     /* 0 CPU, 1 GPU */
static int renderer_on;                                /* applied value */
static int gpu_failed;
static SDL_GPUDevice *dev;
static SDL_GPUShader *vs, *fs, *fs_copy, *fs_hload, *fs_down, *fs_comp;
static SDL_GPUTexture *band_tex; static int band_tw, band_th;   /* the band mask (R8), see gpu_compose */
static SDL_GPUGraphicsPipeline *p_hload, *p_down, *p_comp;
static SDL_GPUBuffer *fsbuf;                          /* one full-screen triangle, for passes outside a batch */
static unsigned present_seq;                          /* counts presented frames */
static SDL_GPUSampler *smp;
static SDL_GPUTexture *dummy_tex, *dummy_key;
static SDL_GPUTransferBuffer *upbuf, *downbuf; static u32 upcap, downcap;
static SDL_GPUBuffer *vbuf; static u32 vcap;

struct gtex { SDL_GPUTexture *t, *k; int w, h; u32 ver; int has_key; };
#define MAXCLR 16
struct grt { SDL_GPUTexture *c, *z, *src, *ms, *zms, *hi[2], *zh, *r; struct surf *t; int w, h, n, hw, hh, ox, cw, band, hcur, hfresh; unsigned drawn_seq;
             int nclr, clr_all; int clr[MAXCLR][4]; int ncc; int cc[MAXCLR][5]; };

struct gvert { float pos[4], uv[2], col[4], spec[4]; };
#define AL(n) (((n) + 255u) & ~255u)
struct gunif { int t[4], w[4], m[4], m2[4]; float fogc[4]; };

double prof_wait;
/* Hi-res batches do not read their result back into guest memory (the CPU would wait for the GPU every frame): the
 * batch's region of guest memory is filled with KEY instead, and so is the 1x "last GPU result" texture (c) that
 * the hi-res passes compare guest memory against. Where the game's 2D code draws afterwards (HUD) the pixel is no
 * longer KEY and shows; where KEY remains, the window shows the hi-res image. The real 1x result is kept in r and
 * copied into guest memory only when the game reads the pixels as a source (Blt, BltFast, Texture::Load), when the
 * window image is not composed on the GPU (renderer or size change) and before CPU drawing: gpu_materialize. */
#define KEY 0x07F8u      /* RGB565 (0, 63, 24), bright cyan: no frame of the game uses it or any colour near it (histogram
                          * of 12e9 pixels: menus, races on 3 tracks, pause, results, all three versions). 0x0841, the
                          * first choice, is the game's own dark grey (gear box, panels). */
static struct grt *kg;                                /* the target whose batches left KEY in guest memory */
static void materialize_all(void);
static int key_mode(void) { static int m = -1; if (m < 0) m = getenv("VIPER_GPU_READBACK") == NULL; return m; }
int gpu_active(void) { return renderer_on && !gpu_failed; }
int gpu_unavailable(void) { return gpu_failed; }

static int zclear_pipeline_ok(void);
static int hires_setup(void);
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
    si.num_uniform_buffers = 1;
    si.code = (const Uint8 *)hload_frag_spv; si.code_size = sizeof hload_frag_spv; si.num_samplers = 2; fs_hload = SDL_CreateGPUShader(dev, &si);
    si.code = (const Uint8 *)down_frag_spv; si.code_size = sizeof down_frag_spv; si.num_samplers = 1; fs_down = SDL_CreateGPUShader(dev, &si);
    si.code = (const Uint8 *)comp_frag_spv; si.code_size = sizeof comp_frag_spv; si.num_samplers = 4; fs_comp = SDL_CreateGPUShader(dev, &si);
    SDL_GPUSamplerCreateInfo sci = {0};
    sci.min_filter = sci.mag_filter = SDL_GPU_FILTER_NEAREST; sci.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sci.address_mode_u = sci.address_mode_v = sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    smp = SDL_CreateGPUSampler(dev, &sci);
    if (!vs || !fs || !fs_copy || !fs_hload || !fs_down || !fs_comp || !smp || !zclear_pipeline_ok() || !hires_setup()) { fprintf(stderr, "[gpu] setup failed (%s): using the CPU renderer\n", SDL_GetError()); gpu_failed = 1; return 0; }
    SDL_GPUTextureCreateInfo ti = {0};
    ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = ti.height = 1; ti.layer_count_or_depth = 1; ti.num_levels = 1; ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM; dummy_tex = SDL_CreateGPUTexture(dev, &ti);
    ti.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM; dummy_key = SDL_CreateGPUTexture(dev, &ti);
    if (!dummy_tex || !dummy_key) { fprintf(stderr, "[gpu] setup failed (%s): using the CPU renderer\n", SDL_GetError()); gpu_failed = 1; return 0; }
    fprintf(stderr, "[gpu] Vulkan renderer on (%s)\n", SDL_GetGPUDeviceDriver(dev));
    extern void sdl_gpu_device(SDL_GPUDevice *d); sdl_gpu_device(dev);   /* present through the same device */
    return 1;
}

void gpu_apply_setting(void) {
    int want = renderer_want ? 1 : 0;
    if (want == renderer_on) return;
    if (want && !gpu_init()) { renderer_on = 0; return; }
    if (!want) materialize_all();                     /* the CPU renderer draws over guest memory */
    renderer_on = want;
    fprintf(stderr, "[gpu] renderer: %s\n", renderer_on ? "GPU (Vulkan)" : "CPU");
}

/* ---- resources ---- */
int raster_msaa_samples(void);
int raster_gpu_compare(void);
int render_res_w, render_res_h;                        /* Options > Graphics > Resolution (gfxopts.c); 0 = the game's own */
/* the hi-res image for a w x h surface: height = the chosen height (never below the surface's), the surface scaled to
 * it in the centre (cw wide), the image as wide as the chosen aspect asks (never narrower than the surface's). The
 * surface's own size in compare mode (which checks against the 1x CPU result). */
static void target_size(int w, int h, int *hw, int *hh, int *cw) {
    *hw = *cw = w; *hh = h;
    if (raster_gpu_compare() || render_res_w <= 0 || render_res_h <= 0) return;
    int H = render_res_h > h ? render_res_h : h;
    int C = (int)(((long long)w * H + h / 2) / h);
    int Wd = (int)(((long long)render_res_w * H + render_res_h / 2) / render_res_h);
    if (Wd < C) Wd = C;
    if (Wd > 8192 || H > 8192) return;
    *hw = Wd; *hh = H; *cw = C;
}
/* surface coordinate -> hi-res coordinate (pixel edges) */
static int hx(const struct grt *g, int x) { return g->ox + (int)(((long long)x * g->cw + g->w / 2) / g->w); }
static int hy(const struct grt *g, int y) { return (int)(((long long)y * g->hh + g->h / 2) / g->h); }
static SDL_Rect hrect(const struct grt *g, int x0, int y0, int x1, int y1) { SDL_Rect r = {hx(g, x0), hy(g, y0), hx(g, x1) - hx(g, x0), hy(g, y1) - hy(g, y0)}; return r; }
/* the same, but a rectangle spanning the surface's full width spans the whole hi-res width (widescreen sides), and
 * the race view's rectangle (full width, from the band down to the bottom) also covers the band */
static int is_view(const struct grt *g, int x0, int y0, int x1, int y1) { return g->band && x0 <= 0 && x1 >= g->w && y0 == g->band && y1 >= g->h; }
static SDL_Rect hrect_ext(const struct grt *g, int x0, int y0, int x1, int y1) {
    SDL_Rect r = hrect(g, x0, y0, x1, y1);
    if (x0 <= 0 && x1 >= g->w) { r.x = 0; r.w = g->hw; }
    if (is_view(g, x0, y0, x1, y1)) { r.h += r.y; r.y = 0; }
    return r;
}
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
static void rel(SDL_GPUTexture **t) { if (*t) SDL_ReleaseGPUTexture(dev, *t); *t = NULL; }
static void release_cfg(struct grt *g) { if (g == kg) materialize_all(); rel(&g->r); rel(&g->src); rel(&g->ms); rel(&g->zms); rel(&g->hi[0]); rel(&g->hi[1]); rel(&g->zh); }
static SDL_GPUTexture *mk(int w, int h, SDL_GPUTextureFormat f, SDL_GPUTextureUsageFlags u, int n) {
    SDL_GPUTextureCreateInfo ti = {0};
    ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = w; ti.height = h; ti.layer_count_or_depth = 1; ti.num_levels = 1;
    ti.format = f; ti.usage = u; ti.sample_count = sc_of(n);
    return SDL_CreateGPUTexture(dev, &ti);
}
/* the textures for n samples at hi-res size hw x hh; on failure the target falls back to 1 sample at its own size */
static int ensure_cfg(struct grt *g, int n, int hw, int hh, int cw) {
    if (n == g->n && hw == g->hw && hh == g->hh && cw == g->cw) return 1;
    release_cfg(g);
    g->clr_all = 1; g->hfresh = 1; g->ncc = 0;            /* depth and hi-res content start over */
    g->n = n; g->hw = hw; g->hh = hh; g->cw = cw; g->ox = (hw - cw) / 2;
    int hires = hw != g->w || hh != g->h;
    if (n == 1 && !hires) return 1;
    int W = hw, H = hh, ok = 1;
    const SDL_GPUTextureFormat C = SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM, D = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    ok &= !!(g->src = mk(g->w, g->h, C, SDL_GPU_TEXTUREUSAGE_SAMPLER, 1));
    if (hires) ok &= !!(g->r = mk(g->w, g->h, C, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, 1));
    if (hires) for (int i = 0; i < (n > 1 ? 2 : 1); i++) ok &= !!(g->hi[i] = mk(W, H, C, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, 1));
    if (n > 1) { ok &= !!(g->ms = mk(W, H, C, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, n)); ok &= !!(g->zms = mk(W, H, D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, n)); }
    else if (hires) ok &= !!(g->zh = mk(W, H, D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET, 1));
    if (!ok) {
        fprintf(stderr, "[gpu] %dx%d target with %dx MSAA failed (%s): drawing at 1x without MSAA\n", W, H, n, SDL_GetError());
        release_cfg(g); g->n = 1; g->hw = g->cw = g->w; g->hh = g->h; g->ox = 0; return 0;
    }
    g->hcur = 0;
    fprintf(stderr, "[gpu] %dx%d target for a %dx%d surface%s, %dx MSAA\n", W, H, g->w, g->h, g->ox ? " (widescreen)" : "", n);
    return 1;
}
static struct grt *target_of(struct surf *t, int n, int hw, int hh, int cw) {
    struct grt *g = t->grt;
    if (g && (g->w != t->w || g->h != t->h)) {
        rel(&g->c); rel(&g->z); release_cfg(g); free(g); g = t->grt = NULL;
    }
    if (g) { g->t = t; ensure_cfg(g, n, hw, hh, cw); return g; }
    g = calloc(1, sizeof *g); g->w = t->w; g->h = t->h; g->clr_all = 1; g->n = 1; g->hw = g->cw = t->w; g->hh = t->h;
    SDL_GPUTextureCreateInfo ti = {0};
    ti.type = SDL_GPU_TEXTURETYPE_2D; ti.width = t->w; ti.height = t->h; ti.layer_count_or_depth = 1; ti.num_levels = 1;
    ti.format = SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    g->c = SDL_CreateGPUTexture(dev, &ti);
    ti.format = SDL_GPU_TEXTUREFORMAT_D16_UNORM; ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    g->z = SDL_CreateGPUTexture(dev, &ti);
    if (!g->c || !g->z) {
        fprintf(stderr, "[gpu] render target %dx%d failed (%s)\n", t->w, t->h, SDL_GetError());
        if (g->c) SDL_ReleaseGPUTexture(dev, g->c); if (g->z) SDL_ReleaseGPUTexture(dev, g->z); free(g); return NULL;
    }
    t->grt = g;
    ensure_cfg(g, n, hw, hh, cw);
    return g;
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
/* a colour clear of the surface (Viewport::Clear): full-width rectangles also clear the hi-res image's side columns
 * (the centre takes the cleared surface pixels at the next batch as usual) */
void gpu_clear_c(struct surf *t, int x0, int y0, int x1, int y1, u32 pix) {
    struct grt *g = t->grt; if (!g || (!g->ox && !g->band) || x0 > 0 || x1 < g->w) return;
    if (y0 < 0) y0 = 0; if (y1 > g->h) y1 = g->h; if (y0 >= y1) return;
    if (g->ncc == MAXCLR) g->ncc = MAXCLR - 1;               /* keep the latest */
    int *r = g->cc[g->ncc++]; r[0] = 0; r[1] = y0; r[2] = g->w; r[3] = y1; r[4] = (int)(pix & 0xffff);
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
/* full-screen passes of the hi-res path: one colour target (565, or BGRA8 for the window image), no depth or blending */
static SDL_GPUGraphicsPipeline *simple_pipeline(SDL_GPUShader *f, SDL_GPUTextureFormat fmt) {
    SDL_GPUVertexAttribute at[4] = {
        {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(struct gvert, pos)}, {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(struct gvert, uv)},
        {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(struct gvert, col)}, {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(struct gvert, spec)}};
    SDL_GPUVertexBufferDescription vb = {0, sizeof(struct gvert), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
    SDL_GPUColorTargetDescription ct = {0}; ct.format = fmt;
    SDL_GPUGraphicsPipelineCreateInfo pi = {0};
    pi.vertex_shader = vs; pi.fragment_shader = f; pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pi.vertex_input_state.vertex_buffer_descriptions = &vb; pi.vertex_input_state.num_vertex_buffers = 1;
    pi.vertex_input_state.vertex_attributes = at; pi.vertex_input_state.num_vertex_attributes = 4;
    pi.target_info.color_target_descriptions = &ct; pi.target_info.num_color_targets = 1;
    SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    if (!p) fprintf(stderr, "[gpu] pipeline failed: %s\n", SDL_GetError());
    return p;
}
static const float fs_tri[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
static void fill_fs_tri(struct gvert *v) {          /* covers the whole target; depth 1 (z = w = 1) */
    for (int i = 0; i < 3; i++) { memset(&v[i], 0, sizeof v[i]); v[i].pos[0] = fs_tri[i][0]; v[i].pos[1] = fs_tri[i][1]; v[i].pos[2] = 1; v[i].pos[3] = 1; }
}
static int hires_setup(void) {
    p_hload = simple_pipeline(fs_hload, SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM); p_down = simple_pipeline(fs_down, SDL_GPU_TEXTUREFORMAT_B5G6R5_UNORM);
    p_comp = simple_pipeline(fs_comp, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM);   /* SDL's GPU renderer has no RGB565 textures */
    SDL_GPUBufferCreateInfo bi = {SDL_GPU_BUFFERUSAGE_VERTEX, 3 * sizeof(struct gvert), 0}; fsbuf = SDL_CreateGPUBuffer(dev, &bi);
    SDL_GPUTransferBufferCreateInfo ti = {SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, 3 * sizeof(struct gvert), 0};
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(dev, &ti);
    if (!p_hload || !p_down || !p_comp || !fsbuf || !tb) return 0;
    fill_fs_tri(SDL_MapGPUTransferBuffer(dev, tb, false)); SDL_UnmapGPUTransferBuffer(dev, tb);
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev); SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_GPUTransferBufferLocation src = {tb, 0}; SDL_GPUBufferRegion dst = {fsbuf, 0, 3 * sizeof(struct gvert)}; SDL_UploadToGPUBuffer(cp, &src, &dst, false);
    SDL_EndGPUCopyPass(cp); SDL_SubmitGPUCommandBuffer(cb); SDL_ReleaseGPUTransferBuffer(dev, tb);
    return 1;
}
/* one full-screen pass into target t (w x h): pipeline p, samplers, a uniform ivec4, scissor sc (NULL: all) */
static void fs_pass_u(SDL_GPUCommandBuffer *cb, SDL_GPUTexture *t, int w, int h, SDL_GPULoadOp load, SDL_GPUGraphicsPipeline *p,
                      SDL_GPUTexture **tex, int ntex, const int u[8], const SDL_Rect *sc, const int *u2) {
    SDL_GPUColorTargetInfo ct = {0}; ct.texture = t; ct.load_op = load; ct.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cb, &ct, 1, NULL);
    SDL_GPUViewport vp = {0, 0, (float)w, (float)h, 0, 1}; SDL_SetGPUViewport(rp, &vp);
    SDL_Rect all = {0, 0, w, h}; SDL_SetGPUScissor(rp, sc ? sc : &all);
    SDL_GPUBufferBinding bb = {fsbuf, 0}; SDL_BindGPUVertexBuffers(rp, 0, &bb, 1);
    SDL_BindGPUGraphicsPipeline(rp, p);
    SDL_GPUTextureSamplerBinding tsb[4]; for (int i = 0; i < ntex; i++) { tsb[i].texture = tex[i]; tsb[i].sampler = smp; }
    SDL_BindGPUFragmentSamplers(rp, 0, tsb, ntex);
    int uu[12] = {0}; memcpy(uu, u, 32); if (u2) memcpy(uu + 8, u2, 16);   /* a third ivec4 for comp.frag */
    SDL_PushGPUFragmentUniformData(cb, 0, uu, 48);
    SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
    SDL_EndGPURenderPass(rp);
}
#define fs_pass(cb, t, w, h, load, p, tex, ntex, u, sc) fs_pass_u(cb, t, w, h, load, p, tex, ntex, u, sc, NULL)

/* ---- the batch ---- */
static struct gvert *verts; static size_t vcapn;
struct run { int st, first, count; };
static struct run *runs; static size_t ncap_runs;

/* surface x -> clip x: (ox + x * kx) / HW * 2 - 1, i.e. nx = x * mx + bx */
static float map_mx = 2.0f / 640, map_bx = -1;
static inline void push_vert(struct gvert *o, const struct svx *s, const struct svx *flat, float W, float H) {
    (void)W;
    float iw = s->iw > 0 ? s->iw : 1, w = 1 / iw;
    float nx = s->x * map_mx + map_bx, ny = 1 - s->y / H * 2;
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

    /* the target and its hi-res size (needed to clip and map the triangles) */
    int ns = samples_for(raster_msaa_samples()), HW, HH, CW; target_size(W, H, &HW, &HH, &CW);
    if (ns > 1 && (!aux_pipeline(ns, 1, hasz) || (hasz && !aux_pipeline(ns, 0, 1)))) ns = 1;
    struct grt *g = target_of(T, ns, HW, HH, CW);
    if (!g) return 0;
    ns = g->n; HW = g->hw; HH = g->hh; CW = g->cw;        /* what could be created */
    int hires = HW != W || HH != H;
    map_mx = 2.0f * CW / W / HW; map_bx = 2.0f * g->ox / HW - 1;
    /* full-width clip rectangles reach the hi-res image's edges: in surface units */
    float ext0 = -(float)g->ox * W / CW, ext1 = W + (float)(HW - g->ox - CW) * W / CW;
    /* the race view: full width, from a strip at the top (at most 1/8 of the height) to the bottom */
    if (hires) for (size_t i = 0; i < nsq; i++) {
        const struct rstate *S = &sq[i];
        if (S->clx0 <= 0 && S->clx1 >= W && S->cly1 >= H && S->cly0 > 0 && S->cly0 <= H / 8) g->band = S->cly0;
    }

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
        int wide = g->ox && cx0 == 0 && cx1 == W;            /* full width: reaches the widescreen sides */
        int up = hires && is_view(g, cx0, cy0, cx1, cy1);     /* the race view: reaches up over the band */
        float fcx0 = wide ? ext0 : (float)cx0, fcx1 = wide ? ext1 : (float)cx1, fcy0 = up ? 0.0f : (float)cy0;
        int bad = 0;
        for (int k = 0; k < 3; k++) { const struct svx *v = &tq[i].v[k];
            bad |= !isfinite(v->z) || !isfinite(v->iw) || !(v->iw > 0) || !isfinite(v->uw) || !isfinite(v->vw); }
        if (bad) continue;
        float fx0 = fminf(a->x, fminf(b->x, c->x)), fx1 = fmaxf(a->x, fmaxf(b->x, c->x));
        float fy0 = fminf(a->y, fminf(b->y, c->y)), fy1 = fmaxf(a->y, fmaxf(b->y, c->y));
        if (fx1 < fcx0 || fx0 > fcx1 || fy1 < fcy0 || fy0 > cy1) continue;
        int bx0 = (int)floorf(fx0), by0 = (int)floorf(fy0), bx1 = (int)ceilf(fx1) + 1, by1 = (int)ceilf(fy1) + 1;
        if (bx0 < cx0) bx0 = cx0; if (by0 < cy0) by0 = cy0; if (bx1 > cx1) bx1 = cx1; if (by1 > cy1) by1 = cy1;
        if (bx0 >= bx1 || by0 >= by1) { if (!wide && !up) continue; }   /* only in the sides / band: no surface region */
        else { if (bx0 < rx0) rx0 = bx0; if (by0 < ry0) ry0 = by0; if (bx1 > rx1) rx1 = bx1; if (by1 > ry1) ry1 = by1; }
        struct svx flatv = *a;                       /* flat shading: the first vertex's colours, before clipping */
        const struct svx *flat = S->gour ? NULL : &flatv;
        struct svx poly[9];
        int np = clip_rect(tq[i].v, poly, fcx0, fcy0, fcx1, (float)cy1);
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
    fill_fs_tri(&verts[nv]);
    size_t nv_all = nv + 3;
    if (hires && g->hfresh) { rx0 = ry0 = 0; rx1 = W; ry1 = H; }   /* new hi-res image: load the whole surface */
    if (rx0 >= rx1 || ry0 >= ry1) { rx0 = ry0 = 0; rx1 = ry1 = 1; } /* drawn only in the sides: a token region */
    int rw = rx1 - rx0, rh = ry1 - ry0;
    /* KEY only in frames with the race view (found above: g->band, reset at each presentation; the mirror batch
     * comes after it): that view is redrawn whole every frame. Menus redraw only what changes and keep the rest of
     * the old picture, which must then hold real pixels (the race camera also runs for the menus' 3D previews once
     * a race was played, so it cannot tell). */
    int keyed = hires && !out_copy && key_mode() && g->band > 0;
    if (!keyed && kg) materialize_all();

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
      SDL_GPUTextureRegion dst = {0}; dst.texture = ns > 1 || hires ? g->src : g->c; dst.x = rx0; dst.y = ry0; dst.w = rw; dst.h = rh; dst.d = 1;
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

    SDL_Rect rk = hrect(g, rx0, ry0, rx1, ry1);
    int uu[8] = {W, H, HW, HH, 0, g->ox, CW, 0};
    if (hires) {                                          /* hi-res: take over what the game's 2D code changed */
        uu[4] = g->hfresh; SDL_GPUTexture *tx[2] = {g->src, g->c};
        fs_pass(cb, g->hi[g->hcur], HW, HH, SDL_GPU_LOADOP_LOAD, p_hload, tx, 2, uu, g->hfresh ? NULL : &rk);
        for (int i = 0; i < g->ncc; i++) {                /* full-width colour clears: the side columns, the band */
            int *r = g->cc[i]; SDL_Rect sc = hrect_ext(g, r[0], r[1], r[2], r[3]);
            uu[4] = 2; uu[7] = r[4];
            if (sc.w > 0 && sc.h > 0) fs_pass(cb, g->hi[g->hcur], HW, HH, SDL_GPU_LOADOP_LOAD, p_hload, tx, 2, uu, &sc);
            if (is_view(g, r[0], r[1], r[2], r[3])) {
                SDL_Rect bd = {0, 0, HW, hy(g, g->band)}; uu[4] = 3;
                if (bd.h > 0) fs_pass(cb, g->hi[g->hcur], HW, HH, SDL_GPU_LOADOP_LOAD, p_hload, tx, 2, uu, &bd);
            }
        }
        g->ncc = 0;
        uu[4] = 0; uu[7] = 0;
        g->hfresh = 0;
    }
    SDL_GPUTexture *base = hires ? g->hi[g->hcur] : g->c;  /* the image this batch draws over */
    SDL_GPUColorTargetInfo ct = {0};
    ct.texture = base; ct.load_op = SDL_GPU_LOADOP_LOAD; ct.store_op = SDL_GPU_STOREOP_STORE;
    if (ns > 1) {                                         /* draw multisampled, resolve into the 1x or the other hi-res image */
        ct.texture = g->ms; ct.load_op = SDL_GPU_LOADOP_DONT_CARE; ct.store_op = SDL_GPU_STOREOP_RESOLVE;
        ct.resolve_texture = hires ? g->hi[g->hcur ^ 1] : g->c;
    }
    SDL_GPUDepthStencilTargetInfo zt = {0};
    zt.texture = ns > 1 ? g->zms : hires ? g->zh : g->z; zt.load_op = g->clr_all ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD; zt.clear_depth = 1;
    zt.store_op = SDL_GPU_STOREOP_STORE; zt.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE; zt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cb, &ct, 1, hasz ? &zt : NULL);
    SDL_GPUViewport vpt = {0, 0, (float)HW, (float)HH, 0, 1}; SDL_SetGPUViewport(rp, &vpt);
    SDL_GPUBufferBinding bb = {vbuf, 0}; SDL_BindGPUVertexBuffers(rp, 0, &bb, 1);
    g->clr_all = 0;
    if (ns > 1) {                                         /* every sample starts as the surface pixel */
        SDL_BindGPUGraphicsPipeline(rp, aux_pipeline(ns, 1, hasz));
        SDL_GPUTextureSamplerBinding tsb = {hires ? base : g->src, smp}; SDL_BindGPUFragmentSamplers(rp, 0, &tsb, 1);
        SDL_Rect sc = {0, 0, HW, HH}; SDL_SetGPUScissor(rp, &sc);
        SDL_DrawGPUPrimitives(rp, 3, 1, zclear_first, 0);
    }
    if (hasz && g->nclr) {                               /* partial depth clears recorded by Viewport::Clear */
        SDL_BindGPUGraphicsPipeline(rp, aux_pipeline(ns, 0, 1));
        SDL_GPUTextureSamplerBinding tsb[2] = {{dummy_tex, smp}, {dummy_key, smp}}; SDL_BindGPUFragmentSamplers(rp, 0, tsb, 2);
        struct gunif u = {0}; SDL_PushGPUFragmentUniformData(cb, 0, &u, sizeof u);
        for (int i = 0; i < g->nclr; i++) {
            int *r = g->clr[i];
            SDL_Rect sc = hrect_ext(g, r[0], r[1], r[2], r[3]); if (sc.w <= 0 || sc.h <= 0) continue;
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
        SDL_Rect sc = hrect_ext(g, cx0, cy0, cx1, cy1); if (!hires) sc = hrect(g, cx0, cy0, cx1, cy1);
        SDL_SetGPUScissor(rp, &sc);
        struct gtex *gt = (S->tex && S->tc) ? S->tex->gtex : NULL;
        SDL_GPUTextureSamplerBinding tsb[2] = {{gt ? gt->t : dummy_tex, smp}, {gt ? gt->k : dummy_key, smp}};
        SDL_BindGPUFragmentSamplers(rp, 0, tsb, 2);
        struct gunif u = {{gt != NULL, S->filter, S->tblend, S->tex_alpha}, {S->wrapu, S->wrapv, S->tk != NULL, !S->ablend},
                          {S->spec, S->fogon, S->atest, S->afunc}, {S->aref, 0, 0, 0}, {S->fr, S->fg, S->fb, 0}};
        SDL_PushGPUFragmentUniformData(cb, 0, &u, sizeof u);
        SDL_DrawGPUPrimitives(rp, runs[r].count, 1, runs[r].first, 0);
    }
    SDL_EndGPURenderPass(rp);
    if (hires) {                                          /* the 1x result: box-filtered hi-res image */
        if (ns > 1) g->hcur ^= 1;
        SDL_GPUTexture *tx[1] = {g->hi[g->hcur]}; SDL_Rect r1 = {rx0, ry0, rw, rh};
        fs_pass(cb, keyed ? g->r : g->c, W, H, SDL_GPU_LOADOP_LOAD, p_down, tx, 1, uu, &r1);
    }
    g->drawn_seq = present_seq;
    if (keyed) {                                          /* no readback: KEY in c and in guest memory */
        SDL_GPUColorTargetInfo kt = {0}; kt.texture = g->c; kt.load_op = SDL_GPU_LOADOP_CLEAR; kt.store_op = SDL_GPU_STOREOP_STORE;
        kt.clear_color.r = (KEY >> 11) / 31.0f; kt.clear_color.g = ((KEY >> 5) & 63) / 63.0f; kt.clear_color.b = (KEY & 31) / 31.0f; kt.clear_color.a = 1;
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cb, &kt, 1, NULL));
        if (!SDL_SubmitGPUCommandBuffer(cb)) { fprintf(stderr, "[gpu] submit failed (%s): switching to the CPU renderer\n", SDL_GetError()); gpu_failed = 1; return 0; }
        for (int y = ry0; y < ry1; y++) { u16 *p = (u16 *)(G + T->data + (size_t)y * T->pitch); for (int x = rx0; x < rx1; x++) p[x] = KEY; }
        g->t = T; kg = g;
        return 1;
    }

    cp = SDL_BeginGPUCopyPass(cb);
    { SDL_GPUTextureRegion src = {0}; src.texture = g->c; src.x = rx0; src.y = ry0; src.w = rw; src.h = rh; src.d = 1;
      SDL_GPUTextureTransferInfo dst = {downbuf, 0, (Uint32)rw, (Uint32)rh}; SDL_DownloadFromGPUTexture(cp, &src, &dst); }
    SDL_EndGPUCopyPass(cp);
    SDL_GPUFence *fe = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    if (!fe) { fprintf(stderr, "[gpu] submit failed (%s): switching to the CPU renderer\n", SDL_GetError()); gpu_failed = 1; return 0; }
    { extern double prof_wait; Uint64 t0 = SDL_GetTicksNS();
    SDL_WaitForGPUFences(dev, true, &fe, 1); SDL_ReleaseGPUFence(dev, fe); prof_wait += (SDL_GetTicksNS() - t0) * 1e-9; }
    const u8 *down = SDL_MapGPUTransferBuffer(dev, downbuf, false);
    for (int y = 0; y < rh; y++) {
        u8 *dst = out_copy ? (u8 *)(out_copy + (size_t)(ry0 + y) * W + rx0) : G + T->data + (size_t)(ry0 + y) * T->pitch + rx0 * 2;
        memcpy(dst, down + (size_t)y * rw * 2, (size_t)rw * 2);
    }
    SDL_UnmapGPUTransferBuffer(dev, downbuf);
    return 1;
}

/* ---- hi-res presentation ---- */
/* The band mask: 255 where the frame's band pixel is background, i.e. black and 4-connected through black pixels to
 * the band's edges (left, right, top, and the bottom row next to the race view); 0 elsewhere (HUD art, including the
 * black details enclosed by it). */
static void band_mask(u8 *m, const u16 *f, int w, int band) {
    if (band <= 0) { memset(m, 0, (size_t)w); return; }
    memset(m, 0, (size_t)w * band);
    static int *stk; static size_t cap; size_t n = 0;
    if (cap < (size_t)w * band) { cap = (size_t)w * band; stk = realloc(stk, cap * sizeof *stk); }
    #define SEED(x, y) do { int i_ = (y) * w + (x); if (!f[i_] && !m[i_]) { m[i_] = 255; stk[n++] = i_; } } while (0)
    for (int x = 0; x < w; x++) { SEED(x, 0); SEED(x, band - 1); }
    for (int y = 0; y < band; y++) { SEED(0, y); SEED(w - 1, y); }
    while (n) {
        int i = stk[--n], x = i % w, y = i / w;
        if (x > 0) SEED(x - 1, y);
        if (x + 1 < w) SEED(x + 1, y);
        if (y > 0) SEED(x, y - 1);
        if (y + 1 < band) SEED(x, y + 1);
    }
    #undef SEED
}
static SDL_GPUTexture *comp_out; static int comp_w, comp_h; static int comp_valid;
/* Called once per presented frame, with the flipped surface (front) and the surface the frame was drawn into (back,
 * which owns the GPU target). Returns the window image at k x the game's resolution, or NULL to present the game's
 * frame as it is (1x, no 3D drawn this frame, CPU renderer, ...). */
/* KEY pixels of s's memory take the real 1x result (synchronous: waits for the GPU) */
void gpu_materialize(struct surf *s) {
    struct grt *g = kg;
    if (!g || !g->r || !dev || !s || s->bpp != 16 || s->w != g->w || s->h != g->h) return;
    int any = 0;
    for (int y = 0; y < s->h && !any; y++) { const u16 *p = (const u16 *)(G + s->data + (size_t)y * s->pitch); for (int x = 0; x < s->w; x++) if (p[x] == KEY) { any = 1; break; } }
    if (!any) return;
    u32 bytes = AL((u32)g->w * g->h * 2);
    ensure_buf(&downbuf, &downcap, bytes, SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD);
    if (!downbuf) return;
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_GPUTextureRegion src = {0}; src.texture = g->r; src.w = g->w; src.h = g->h; src.d = 1;
    SDL_GPUTextureTransferInfo dst = {downbuf, 0, (Uint32)g->w, (Uint32)g->h}; SDL_DownloadFromGPUTexture(cp, &src, &dst);
    SDL_EndGPUCopyPass(cp);
    SDL_GPUFence *fe = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    if (!fe) return;
    Uint64 t0 = SDL_GetTicksNS();
    SDL_WaitForGPUFences(dev, true, &fe, 1); SDL_ReleaseGPUFence(dev, fe);
    prof_wait += (SDL_GetTicksNS() - t0) * 1e-9;
    const u16 *d = SDL_MapGPUTransferBuffer(dev, downbuf, false); if (!d) return;
    for (int y = 0; y < s->h; y++) {
        u16 *p = (u16 *)(G + s->data + (size_t)y * s->pitch); const u16 *q = d + (size_t)y * g->w;
        for (int x = 0; x < s->w; x++) if (p[x] == KEY) p[x] = q[x];
    }
    SDL_UnmapGPUTransferBuffer(dev, downbuf);
}
/* every surface the size of the keyed target (the back buffer and the front, which Flip swaps with it) */
static void materialize_all(void) {
    struct grt *g = kg; if (!g) return;
    extern int surf_chain(struct surf **, int); struct surf *ch[8]; int n = surf_chain(ch, 8), self = 0;
    for (int i = 0; i < n; i++) { gpu_materialize(ch[i]); self |= ch[i] == g->t; }
    if (g->t && !self) gpu_materialize(g->t);
    kg = NULL;
}
void gpu_materialize_all(void) { materialize_all(); }
/* t is being collected (shim_dx.c surf_gc): its GPU resources go; its memory goes too, so nothing to materialize */
void gpu_surf_free(struct surf *t) {
    struct grt *g = t->grt;
    if (g) { if (g == kg) kg = NULL; rel(&g->c); rel(&g->z); release_cfg(g); free(g); t->grt = NULL; }
    struct gtex *x = t->gtex;
    if (x) { if (dev) { if (x->t) SDL_ReleaseGPUTexture(dev, x->t); if (x->k) SDL_ReleaseGPUTexture(dev, x->k); } free(x); t->gtex = NULL; }
}
SDL_GPUTexture *gpu_compose(struct surf *front, struct surf *back, int *w, int *h, int *ox, int *cw) {
    unsigned seq = present_seq++;
    comp_valid = 0;
    if (!gpu_active() || !dev || !front || !back || front->bpp != 16) { if (kg) materialize_all(); return NULL; }
    struct grt *g = back->grt;
    if (!g || (g->hw == g->w && g->hh == g->h) || (g->drawn_seq != seq && g != kg) || g->w != front->w || g->h != front->h) {
        if (kg) materialize_all();                   /* the window shows guest memory itself */
        return NULL;
    }
    int W = g->hw, H = g->hh;
    if (!comp_out || comp_w != W || comp_h != H) {
        rel(&comp_out);
        comp_out = mk(W, H, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, 1);
        if (!comp_out) { fprintf(stderr, "[gpu] %dx%d window image failed: %s\n", W, H, SDL_GetError()); return NULL; }
        comp_w = W; comp_h = H;
    }
    int band = g->band, bh = band > 0 ? band : 1;
    g->band = 0;                                 /* found again by the next frame's race view */
    if (!band_tex || band_tw != g->w || band_th != bh) {
        rel(&band_tex); band_tex = mk(g->w, bh, SDL_GPU_TEXTUREFORMAT_R8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, 1);
        if (!band_tex) return NULL;
        band_tw = g->w; band_th = bh;
    }
    u32 bytes = AL((u32)g->w * g->h * 2), mbytes = AL((u32)g->w * bh);
    ensure_buf(&upbuf, &upcap, bytes + mbytes, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD);
    u8 *up = upbuf ? SDL_MapGPUTransferBuffer(dev, upbuf, true) : NULL;
    if (!up) return NULL;
    for (int y = 0; y < g->h; y++) memcpy(up + (size_t)y * g->w * 2, G + front->data + (size_t)y * front->pitch, (size_t)g->w * 2);
    band_mask(up + bytes, (const u16 *)up, g->w, band);
    SDL_UnmapGPUTransferBuffer(dev, upbuf);
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    { SDL_GPUTextureTransferInfo src = {upbuf, 0, (Uint32)g->w, (Uint32)g->h};
      SDL_GPUTextureRegion dst = {0}; dst.texture = g->src; dst.w = g->w; dst.h = g->h; dst.d = 1;
      SDL_UploadToGPUTexture(cp, &src, &dst, true); }
    { SDL_GPUTextureTransferInfo src = {upbuf, bytes, (Uint32)g->w, (Uint32)bh};
      SDL_GPUTextureRegion dst = {0}; dst.texture = band_tex; dst.w = g->w; dst.h = bh; dst.d = 1;
      SDL_UploadToGPUTexture(cp, &src, &dst, true); }
    SDL_EndGPUCopyPass(cp);
    /* widescreen race view: the tachometer (the game draws it in the 4:3 frame's bottom left corner, 1024x768:
     * x 14..146, y 622..753) moves to the wide image's bottom left corner, as far from the edge as in 4:3 */
    int gauge[4] = {0}, gdx = 0;
    if (band > 0 && g->ox > 0 && g->w == 1024 && g->h == 768) {
        gauge[0] = 14; gauge[1] = 622; gauge[2] = 146; gauge[3] = 754;
        gdx = gauge[0] - (int)lround((double)g->ox * g->w / g->cw);
    }
    int u[8] = {g->w, g->h, W, H, band, g->ox, g->cw, gdx}; SDL_GPUTexture *tx[4] = {g->src, g->c, g->hi[g->hcur], band_tex};
    fs_pass_u(cb, comp_out, W, H, SDL_GPU_LOADOP_DONT_CARE, p_comp, tx, 4, u, NULL, gauge);
    if (!SDL_SubmitGPUCommandBuffer(cb)) return NULL;
    comp_valid = 1; *w = W; *h = H; *ox = g->ox; *cw = g->cw;
    return comp_out;
}
/* the last window image as ARGB8888 pixels (screenshots, and presenting without the GPU renderer); synchronous */
int gpu_compose_read(u32 *out) {
    if (!comp_valid || !comp_out) return 0;
    u32 bytes = (u32)comp_w * comp_h * 4;
    ensure_buf(&downbuf, &downcap, bytes, SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD);
    if (!downbuf) return 0;
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_GPUTextureRegion src = {0}; src.texture = comp_out; src.w = comp_w; src.h = comp_h; src.d = 1;
    SDL_GPUTextureTransferInfo dst = {downbuf, 0, (Uint32)comp_w, (Uint32)comp_h}; SDL_DownloadFromGPUTexture(cp, &src, &dst);
    SDL_EndGPUCopyPass(cp);
    SDL_GPUFence *fe = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    if (!fe) return 0;
    SDL_WaitForGPUFences(dev, true, &fe, 1); SDL_ReleaseGPUFence(dev, fe);
    const u8 *d = SDL_MapGPUTransferBuffer(dev, downbuf, false); memcpy(out, d, bytes); SDL_UnmapGPUTransferBuffer(dev, downbuf);
    return 1;
}
