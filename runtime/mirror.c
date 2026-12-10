/* The rear-view mirror in 1.0, sized like in 1.1.
 *
 * 1.0 draws the mirror at a fixed 128x32 pixels (0x45beb0: viewport x = [0x4dc1ac] = (W - 128) / 2, y 64) with a
 * frame of fixed lines around it (0x45c090). Sierra's 1.1 scales it with the screen: 128 * W / 640 by 32 * H / 480,
 * centred, still at y 64 (160x40 at 800x600, 204x51 at 1024x768). Here 1.0's viewport call (0x4487a0 x, y, w, h,
 * from 0x45beb0) and its frame's line calls (0x44c260 x1, y1, x2, y2, colour, from 0x45c090) get the 1.1 sizes:
 * frame x left of the mirror's centre moves with the left edge, right of it with the right edge; y below the top
 * edge moves with the bottom edge. */
#include "rt.h"
#include "ver.h"
#include <string.h>

#define VP_FN     0x4487a0u
#define VP_RET    0x45befbu                         /* the mirror's viewport call in 0x45beb0 */
#define LINE_FN   0x44c260u
#define LINE_LO   0x45c10au                         /* the frame's line calls in 0x45c090 (return addresses) */
#define LINE_HI   0x45c174u
#define SCR_W     0x509a4cu
#define SCR_H     0x509a2cu
#define OLD_X     0x4dc1acu                         /* (W - 128) / 2 */

static void size(int *x, int *w, int *h) {
    int W = (int)R32(SCR_W), H = (int)R32(SCR_H);
    *w = 128 * W / 640; *h = 32 * H / 480; *x = (W - *w) / 2;
}
static void vp_pre(void) {
    if (R32(esp) != VP_RET) return;
    int x, w, h; size(&x, &w, &h);
    W32(esp + 4, (u32)x); W32(esp + 12, (u32)w); W32(esp + 16, (u32)h);
}
static void line_pre(void) {
    u32 ra = R32(esp);
    if (ra < LINE_LO || ra > LINE_HI) return;
    int x0 = (int)R32(OLD_X), x, w, h; size(&x, &w, &h);
    for (int k = 0; k < 2; k++) {
        u32 px = esp + 4 + 8 * k, py = px + 4;
        int vx = (int)R32(px), vy = (int)R32(py);
        vx = vx < x0 + 64 ? vx - x0 + x : vx - (x0 + 128) + (x + w);
        if (vy > 64) vy = vy - 96 + (64 + h);
        W32(px, (u32)vx); W32(py, (u32)vy);
    }
}
void mirror_init(void) {
    if (V->stamp != 0x362dfdc2u) return;          /* 1.0 only */
    rt_hook(VP_FN, vp_pre, NULL);
    rt_hook(LINE_FN, line_pre, NULL);
}
