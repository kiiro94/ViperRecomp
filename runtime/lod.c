/* Draw distance and level of detail: the full sliders go 4x beyond the original's maximum.
 *
 * The game reads two options (1.0 0x45fbf0, from options.cfg through the float reader 0x46ae70):
 *   draw_distance v: far plane (and object culling) 300 + 1700 v, at most 2000 (v = 1, the full slider);
 *   detail_level v: LOD factor F = 2 - v. Scenery LOD nodes are drawn when B <= (d^2 + c) * F^2 < A (0x467b10; A, B
 *   per node, c set by 0x467ad0 as x^2).
 * Opponent cars pick their model from a per-car distance table times a factor (1.0 0x4d11d4, 1.0; changed only by a
 * developer key). Every slider step below full is left as in the original. Trees, lampposts and other billboards
 * (0x467790) are drawn within a fixed 300 units (distance^2 against 90000, set by 0x467af0); 4 times that at the full
 * Draw Distance slider. With the full Draw Distance slider the far
 * plane is 4 times 2000; with the full Detail Level slider F is 1/4, so scenery switches to simpler
 * models 4 times farther away, and the cars' factor 1/16: a car's reflective parts are on its detailed models only
 * (its levels up to 20 units), so cars keep them up to 320 units. c is then divided by F^2 so that (d^2 + c / F^2) * F^2 = d^2 F^2 + c: near
 * the camera the value stays at its original minimum c (the nearest pieces, the road's, start at B = c and were not
 * drawn otherwise). Only the setup's own reads are changed: the Options menu reads the same keys through the same
 * reader (1.0 0x47bbf0, 0x47cbc0, 0x47d9d0) and saves what it shows. */
#include "rt.h"
#include "ver.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* reader, cars' LOD factor, race graphics setup, c's setter and c, billboards' range setter and range^2 */
struct lodver { u32 stamp, reader, carlod, setup, cset, c, bbset, bb, fade; };
static const struct lodver lv[] = {
    {0x362dfdc2u, 0x46ae70u, 0x4d11d4u, 0x45fbf0u, 0x467ad0u, 0x4dd0ccu, 0x467af0u, 0x4dd0d4u, 0x4c8a60u},    /* 1.0 */
    {0x36acae44u, 0x46b3d0u, 0x4d2174u, 0x45fac0u, 0x467590u, 0x4ddfc8u, 0x4675b0u, 0x4ddfd0u, 0x4c9a88u},    /* 1.1 */
    {0x40e074adu, 0x46bdf0u, 0x4d3174u, 0x460650u, 0x468020u, 0x4df6f0u, 0x468040u, 0x4df6f8u, 0x4c9de0u},    /* 1.1 community */
};
#define RANGE 4.0f
#define CAR_RANGE 16.0f                         /* cars: their reflective parts are on the detailed models only */
static const struct lodver *L;
static u32 r_key, r_out;
static float F = 1.0f;                                  /* the scenery LOD factor in use */
static int far_full;                                    /* Draw Distance at full */
static void c_apply(void);

static void reader_pre(void) {
    u32 ra = R32(esp);
    int ours = ra > L->setup && ra < L->setup + 0x80;
    r_key = ours ? R32(esp + 8) : 0; r_out = R32(esp + 12);
}
static void reader_post(void) {
    if (!r_key || !r_out) return;
    const char *key = (const char *)G + r_key;
    float *v = (float *)(G + r_out);
    int full = *v >= 0.999f;                            /* the full slider (values above it count as full) */
    if (!strcmp(key, "draw_distance")) {
        if (full) *v = (RANGE * 2000.0f - 300.0f) / 1700.0f;
        far_full = full;
    } else if (!strcmp(key, "detail_level")) {
        if (full) *v = 2.0f - 1.0f / RANGE;
        F = 2.0f - (*v < 0.5f ? 0.5f : *v);
        *(float *)(G + L->carlod) = full ? 1.0f / CAR_RANGE : 1.0f;
        /* The reflective pass fades the reflection out over 20 units (opacity 1 - 0.05 (d - near)), the end of
         * the detailed models at the original factor. Its opacity goes through _ftol to a byte, so past 20 units
         * it wraps: with the detailed models out to 320 units the reflections faded in and vanished every 20
         * units. The fade is stretched with the models. */
        *(float *)(G + L->fade) = full ? -0.05f / CAR_RANGE : -0.05f;
        if (getenv("VIPER_LOD_DEBUG")) fprintf(stderr, "[lod] reflection fade %g per unit, near %g\n", *(float *)(G + L->fade), *(float *)(G + 0x509ed0u));
        c_apply();
    }
}
static float c_orig = -1.0f;                            /* c as the game last set it */
static void c_apply(void) { if (c_orig >= 0.0f) *(float *)(G + L->c) = F < 1.0f ? c_orig / (F * F) : c_orig; }
static void bbset_post(void) {                          /* billboards: 300 units, 4x at the full slider */
    float r = far_full ? 300.0f * RANGE : 300.0f;
    *(float *)(G + L->bb) = r * r;
}
static void cset_post(void) { c_orig = *(float *)(G + L->c); c_apply(); }   /* c = x^2 just stored */

void lod_init(void) {
    for (unsigned i = 0; i < sizeof lv / sizeof *lv; i++) if (lv[i].stamp == V->stamp) L = &lv[i];
    if (!L) return;
    rt_hook(L->reader, reader_pre, reader_post);
    rt_hook(L->cset, NULL, cset_post);
    rt_hook(L->bbset, NULL, bbset_post);
}
