/* Brighter Cars (Options > Graphics, next to Shading): the cars' lighting without the black side.
 *
 * With Shading (the game's "lighting") on, the game lights the cars itself, in software (1.0 0x456230 and its
 * variants, chosen by 0x455c80): each vertex's colour is ramp[0x80 + 255 * N.L], N.L the cosine between the surface
 * and the sun (light vector pre-scaled by 255 in 0x454d00), and the texture is modulated by it. The ramp (1.0
 * 0x50c890, 512 entries) is built by 0x455bd0(scale) as grey(min(i, 255) x scale), scale always 1.0. So a panel
 * facing the sun is white, one side-on to it 50 % grey and one turned 120 degrees or more away black: most of a car
 * is drawn at half brightness or less. With Shading off every vertex is white (0x455d90).
 *
 * ON (default): the ramp is rebuilt as grey((FLOOR x 255 + (1 - FLOOR) x min(i, 255)) x scale): the side facing the
 * sun is unchanged, side-on panels become ~68 %, the darkest 35 %. Rewritten after each build of the game (hook on
 * the builder) and when the setting changes. OFF: the game's own ramp. */
#include "rt.h"
#include "ver.h"
#include "shim.h"
#include <string.h>

#define FLOOR 0.35f

struct clver { u32 stamp, builder, ramp; };
static const struct clver clv[] = {
    {0x362dfdc2u, 0x455bd0u, 0x50c890u},          /* 1.0 */
    {0x36acae44u, 0x455f10u, 0x50dbd8u},          /* 1.1 */
    {0x40e074adu, 0x456c60u, 0x5101d8u},          /* 1.1 community */
};
static const struct clver *P;
static int bright = 1;                          /* Brighter Cars: 1 ON (default), 0 OFF (the original) */
static float scale = 1.0f;                      /* the builder's argument, last seen */
static float pre_scale;

static void ramp_write(void) {
    if (!P) return;
    for (int i = 0; i < 512; i++) {
        float v = (float)(i < 255 ? i : 255);
        if (bright) v = FLOOR * 255.0f + (1.0f - FLOOR) * v;
        int g = (int)(v * scale);               /* the game truncates (_ftol) */
        if (g < 0) g = 0;
        if (g > 255) g = 255;
        W32(P->ramp + 4u * (u32)i, (u32)g << 16 | (u32)g << 8 | (u32)g);
    }
}
static void builder_pre(void) { u32 v = R32(esp + 4); memcpy(&pre_scale, &v, 4); }
static void builder_post(void) {
    scale = pre_scale; if (bright) ramp_write();
    if (getenv("VIPER_CARLIGHT_DEBUG")) fprintf(stderr, "[carlight] ramp built, scale %g, brighter %d\n", scale, bright);
}

int carlight_get(void) { return bright; }
void carlight_set(int on) {
    if (on == bright) return;
    bright = on;
    ramp_write();                               /* takes effect at once, also for a race in progress */
}
void carlight_init(void) {
    for (unsigned i = 0; i < sizeof clv / sizeof *clv; i++) if (clv[i].stamp == V->stamp) P = &clv[i];
    if (P) rt_hook(P->builder, builder_pre, builder_post);
}
