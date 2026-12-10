/* Shared between the CPU rasterizer (raster.c) and the GPU backend (gpu.c). */
#pragma once
#include "com.h"

struct pf { int rs, rb, gs, gb, bs, bb, as, ab; };        /* shift and bit count per channel */
/* screen-space vertex: x, y in pixels, z in [0,1], iw = 1/w; colours linear in screen space, uw/vw = u/w, v/w */
struct svx { float x, y, z, iw; float r, g, b, a, sr, sg, sb, fog; float uw, vw; };
struct msbuf;
/* render state snapshot of a draw call */
struct rstate {
    struct surf *T, *Z; struct pf tpf; u32 *tc; u8 *tk; int tw, th, tpow2, tex_alpha, filter;
    int zen, zw, zfunc, ablend, sbl, dbl, atest, afunc, aref, tblend, spec, fogon, wrapu, wrapv, gour, cull, is565, bp;
    float fr, fg, fb; int clx0, cly0, clx1, cly1;
    struct msbuf *ms;
    struct surf *tex;                                  /* bound texture surface (tc/tk are its caches) */
};
struct qtri { struct svx v[3]; int st; };              /* queued triangle, st = index into the state list */

/* GPU backend (gpu.c) */
int gpu_unavailable(void);                             /* Vulkan could not be set up (or failed): CPU fallback */
int gpu_active(void);                                  /* GPU renderer selected and working */
void gpu_materialize(struct surf *s);                   /* KEY placeholders in s's memory -> the real GPU pixels */
void gpu_materialize_all(void);
int gpu_flush(const struct qtri *tq, size_t ntq, const struct rstate *sq, size_t nsq, u16 *out_copy);
void gpu_clear_z(struct surf *t, int x0, int y0, int x1, int y1);
void gpu_clear_c(struct surf *t, int x0, int y0, int x1, int y1, u32 pix);
void gpu_apply_setting(void);
extern int renderer_want;                              /* 0 CPU, 1 GPU (settings) */
