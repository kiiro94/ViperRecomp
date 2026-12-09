/* The race camera at frame rates above the original 62.5.
 *
 * The race tick 0x420a10 asks 0x422ab0 (ecx = 0x50b648) how many fixed 16 ms physics steps are due by real time,
 * runs that many (0x4212a0, then inc [0x50bc3c]), and then calls the camera controller 0x421370 once (with
 * snapshot+4). The controller advances its smoothing, the countdown orbit and the F5/F6 transitions by a fixed
 * amount per call: at the original 62.5 ticks a second that is one call per physics step. With Frame rate SYNC or
 * MAX the tick runs more often, mostly with no physics step due, and the camera ran faster.
 *
 * Outside normal racing (paused, flag 0x50bc28, game mode [0x4d7028] != 1) 0x422ab0 does not look at the clock: it
 * returns one step per call, so at SYNC/MAX those would run once per tick too. There the whole call is let through
 * only once per 16 ms of real time (it returns 0 steps otherwise), as often as at the original 62.5 ticks.
 *
 * At 62 nothing changes. Otherwise the camera controller runs only on ticks where at least one physics step ran,
 * in step with the cars as in the original; on the other ticks it is skipped and the snapshot gets the camera of
 * the last step (the cars have not moved either). The camera block (arg) is 12 floats: 3x3 rotation, position. */
#include "rt.h"
#include <string.h>
#include <SDL3/SDL.h>

#define CAM_FN    0x421370u
#define STEPS_FN  0x422ab0u                         /* physics steps due this tick (returned in eax) */
#define CAM_SIZE  48
#define TICK_NS   16000000ull                       /* the original tick: 16 ms */

extern int gfx_fps_mode(void);
extern int rt_hook_skip;

static int steps;                                   /* physics steps of the current tick */
static int have;                                    /* a camera was recorded since the race (re)started */
static u8 last_cam[CAM_SIZE];
static u32 arg, ret_eax;
static u64 vt, last_call;                           /* virtual 16 ms ticks (outside normal racing); last camera call */

static int realtime(void) { return !R8(0x50bf08) && !R8(0x50bc28) && R32(0x4d7028) == 1; }

static void steps_pre(void) {
    if (!gfx_fps_mode() || realtime()) return;
    u64 t = SDL_GetTicksNS();
    if (t - vt > 6 * TICK_NS) vt = t - TICK_NS;     /* first call, or after a while: resync */
    if (t - vt >= TICK_NS) { vt += TICK_NS; return; }   /* a virtual tick: let it run */
    rt_hook_skip = 1; eax = 0; W8(0x4d6ad0, 0);         /* no step this tick */
}
static void steps_post(void) { steps = (int)eax; }

static void cam_pre(void) {
    arg = R32(esp + 4);
    u64 t = SDL_GetTicksNS();
    if (t - last_call > 500000000ull) have = 0;     /* a new race or a long pause: no stale camera */
    last_call = t;
    if (!gfx_fps_mode() || !have || steps > 0) return;   /* run the controller */
    rt_hook_skip = 1; eax = ret_eax;                       /* no physics step: keep the last camera */
}
static void cam_post(void) {
    if (!gfx_fps_mode()) { have = 0; return; }
    if (steps > 0 || !have) { memcpy(last_cam, G + arg, CAM_SIZE); ret_eax = eax; have = 1; return; }
    memcpy(G + arg, last_cam, CAM_SIZE);                   /* skipped: the snapshot gets the last camera */
}

void camera_init(void) {
    rt_hook(STEPS_FN, steps_pre, steps_post);
    rt_hook(CAM_FN, cam_pre, cam_post);
}
