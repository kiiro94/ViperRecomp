/* The race camera and physics stepping at frame rates above the original 62.5.
 *
 * The race tick 0x4207c0 asks 0x422740 (ecx = 0x508190) how many fixed 16 ms physics steps are due by real time,
 * runs that many (input/AI 0x420d10, physics 0x421050, then inc [0x508774], the step counter that is also the race
 * clock and the replay position), and then calls the camera controller 0x421120 once (with snapshot+4). The
 * controller advances its smoothing, the countdown orbit and the F5/F6 transitions by a fixed amount per call: at
 * the original 62.5 ticks a second that is one call per physics step.
 *
 * Outside normal racing (paused, flag 0x508760, game mode [0x4d4dd8] != 1) 0x422740 does not look at the clock: it
 * returns one step per call, so at SYNC/MAX those would run once per tick too. There the whole call is let through
 * only once per 16 ms of real time (it returns 0 steps otherwise), as often as at the original 62.5 ticks.
 *
 * Fixed steps (default at SYNC/MAX): the camera controller runs only on ticks where at least one physics step ran,
 * in step with the cars as in the original; on the other ticks the snapshot gets the camera of the last step.
 *
 * Variable steps (the default at SYNC/MAX, normal racing only; VIPER_VARSTEP=0 turns them off): one physics step per frame, as long
 * as the frame's real time (split into steps of at most 16 ms). The physics' step constants (0.016, 62.5, 0.008,
 * 31.25, in the physics functions only) are set to that length for the steps and put back afterwards. The step
 * counter still advances on the 16 ms grid (0x422740's own count), so the race clock, lap times and replay
 * recording keep their timing. The camera controller runs on its own regular 16 ms clock (not the grid: the grid
 * steps are seen at irregular tick times, and blending on them jitters), and between its steps the camera is
 * interpolated relative to the followed car (or in world space for trackside views). */
#include "rt.h"
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "ver.h"
#define CAM_FN    V->cam_fn
#define STEPS_FN  V->steps_fn                       /* physics steps due this tick (returned in eax) */
#define PHYS_FN   V->phys_fn                        /* one physics step */
#define COUNTER   V->counter                        /* steps since the race start: race clock, replay position */
#define CAR_LIST  V->car_list
#define CAR_INDEX V->car_index
#define CAM_SIZE  48
#define TICK_NS   16000000ull                       /* the original tick: 16 ms */
#define MIN_NS    500000ull                         /* variable steps: at most 2000 a second */

extern int gfx_fps_mode(void);
extern int rt_hook_skip;

static int steps;                                   /* grid steps of the current tick (camera controller runs) */
static int have;                                    /* a camera was recorded since the race (re)started */
static u8 last_cam[CAM_SIZE];
static u32 arg, ret_eax;
static u64 vt, last_call;                           /* virtual 16 ms ticks (outside normal racing); last camera call */

static int realtime(void) { return !R8(V->replay_flag) && !R8(V->paused) && R32(V->game_mode) == 1; }

/* ---- variable steps ---- */
static int varstep_env = -1;
static int vs_on;                                   /* this tick runs variable steps */
static u32 vs_base;                                 /* counter before the tick */
static int vs_grid, vs_n, vs_i;                     /* grid steps due, variable steps run, index */
static u64 vs_last;                                 /* real time of the last variable step */
static u64 cam_acc, cam_last;                       /* variable steps: the camera's own regular 16 ms clock */
static int cam_ran;

/* the physics' step constants (float, .rdata; per version: ver.c): value = 0.016 * k */
#define dtc (V->dtc)
#define NDTC (V->ndtc)
static float dtc_orig[32];
static int dtc_saved, dtc_patched;

static void set_dt(float dt) {
    if (!dtc_saved) { for (unsigned i = 0; i < NDTC; i++) dtc_orig[i] = *(float *)(G + dtc[i].a); dtc_saved = 1; }
    for (unsigned i = 0; i < NDTC; i++)
        *(float *)(G + dtc[i].a) = dtc[i].k > 0 ? dt * dtc[i].k : 1.0f / (dt * -dtc[i].k);
    dtc_patched = 1;
}
static void restore_dt(void) {
    if (!dtc_patched) return;
    for (unsigned i = 0; i < NDTC; i++) *(float *)(G + dtc[i].a) = dtc_orig[i];
    dtc_patched = 0;
}
int camera_varstep(void) {
    if (varstep_env < 0) { const char *e = getenv("VIPER_VARSTEP"); varstep_env = !(e && *e == '0'); }   /* on unless VIPER_VARSTEP=0 */
    return varstep_env && gfx_fps_mode();
}

static void steps_pre(void) {
    if (!gfx_fps_mode() || realtime()) return;
    u64 t = SDL_GetTicksNS();
    if (t - vt > 6 * TICK_NS) vt = t - TICK_NS;     /* first call, or after a while: resync */
    if (t - vt >= TICK_NS) { vt += TICK_NS; return; }   /* a virtual tick: let it run */
    rt_hook_skip = 1; eax = 0; W8(V->step_flag, 0);         /* no step this tick */
}
static void steps_post(void) {
    steps = (int)eax;
    vs_on = 0;
    if (!camera_varstep() || !realtime()) { vs_last = 0; return; }
    u64 t = SDL_GetTicksNS();
    if (!vs_last || t - vs_last > 8 * TICK_NS) vs_last = t - (steps > 0 ? TICK_NS : 0);   /* start, or a stall */
    u64 d = t - vs_last;
    int n = 0;
    if (d >= MIN_NS) { n = (int)((d + TICK_NS - 1) / TICK_NS); if (n > 4) { n = 4; d = 4 * TICK_NS; } vs_last = t; }
    vs_on = 1; vs_base = R32(COUNTER); vs_grid = steps; vs_n = n; vs_i = 0;
    { static int told; if (!told) { told = 1; fprintf(stderr, "[camera] physics: one step per frame\n"); } }
    if (n) set_dt((float)(d / n) * 1e-9f);
    eax = (u32)n;
}
/* each variable step sees the counter where the grid is during it (replay recording only writes when it changes) */
static void phys_pre(void) {
    if (!vs_on) return;
    W32(COUNTER, vs_base + (u32)(vs_grid * vs_i / (vs_n ? vs_n : 1)));
    vs_i++;
}

/* ---- camera ---- */
struct xf { float r[3][3], p[3]; };                /* rows of the rotation, position */
static struct xf cam[2], rel[2], carh[2];           /* last two grid steps: world camera, in the car's frame, car */
static int nhist, world;
/* the car at the previous tick (variable steps): the controller sees the car where it was at its own 16 ms instant,
 * interpolated between the ticks around it, not where the tick happens to find it (at 90 Hz the ticks come 0.1,
 * 0.7 and 10 ms apart: the controller's smoothing saw the car move by uneven amounts and the camera wobbled when
 * the car turned quickly) */
static struct xf car_prev, car_saved; static u64 car_prev_t; static int car_prev_ok, car_moved;

static void rd(struct xf *x, u32 a) { float *f = (float *)(G + a); memcpy(x->r, f, 36); memcpy(x->p, f + 9, 12); }
static void wr(const struct xf *x, u32 a) { float *f = (float *)(G + a); memcpy(f, x->r, 36); memcpy(f + 9, x->p, 12); }
static float dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void cross(const float *a, const float *b, float *o) { o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; }
static void norm(float *v) { float l = sqrtf(dot(v, v)); if (l > 1e-12f) { v[0] /= l; v[1] /= l; v[2] /= l; } }
static int car_xf(struct xf *x) { u32 car = R32(CAR_LIST + 4 * R32(CAR_INDEX)); if (!car) return 0; rd(x, car + 0x38); return 1; }
static void to_car(const struct xf *c, const struct xf *k, struct xf *o) {
    float d[3] = {c->p[0] - k->p[0], c->p[1] - k->p[1], c->p[2] - k->p[2]};
    for (int j = 0; j < 3; j++) o->p[j] = dot(d, k->r[j]);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) o->r[i][j] = dot(c->r[i], k->r[j]);
}
static void from_car(const struct xf *c, const struct xf *k, struct xf *o) {
    for (int j = 0; j < 3; j++) o->p[j] = k->p[j] + c->p[0] * k->r[0][j] + c->p[1] * k->r[1][j] + c->p[2] * k->r[2][j];
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) o->r[i][j] = c->r[i][0] * k->r[0][j] + c->r[i][1] * k->r[1][j] + c->r[i][2] * k->r[2][j];
}
static void lerp(const struct xf *a, const struct xf *b, float t, struct xf *o) {   /* rows re-orthonormalized */
    for (int j = 0; j < 3; j++) o->p[j] = a->p[j] + (b->p[j] - a->p[j]) * t;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) o->r[i][j] = a->r[i][j] + (b->r[i][j] - a->r[i][j]) * t;
    float c[3]; cross(b->r[1], b->r[2], c); float hand = dot(c, b->r[0]) < 0 ? -1.0f : 1.0f;
    norm(o->r[2]);
    float k = dot(o->r[1], o->r[2]); for (int j = 0; j < 3; j++) o->r[1][j] -= k * o->r[2][j];
    norm(o->r[1]);
    cross(o->r[1], o->r[2], o->r[0]); for (int j = 0; j < 3; j++) o->r[0][j] *= hand;
}

static void cam_pre(void) {
    restore_dt();
    if (vs_on) W32(COUNTER, vs_base + (u32)vs_grid);   /* the counter stays on the 16 ms grid */
    arg = R32(esp + 4);
    u64 t = SDL_GetTicksNS();
    if (t - last_call > 500000000ull) { have = 0; nhist = 0; }   /* a new race or a long pause */
    last_call = t;
    if (vs_on) {                                    /* the car moves every frame: the camera keeps its own clock */
        if (!have || !cam_last || t - cam_last > 8 * TICK_NS) { cam_acc = TICK_NS; nhist = 0; }
        else cam_acc += t - cam_last;
        cam_last = t;
        cam_ran = cam_acc >= TICK_NS;
        if (cam_ran) {
            cam_acc -= TICK_NS; if (cam_acc > TICK_NS) cam_acc = TICK_NS;
            struct xf now; u32 car = R32(CAR_LIST + 4 * R32(CAR_INDEX));
            if (car && car_prev_ok && car_xf(&now) && t > car_prev_t) {
                u64 tg = t - cam_acc;                   /* the controller's instant */
                if (tg > car_prev_t) {
                    struct xf at; lerp(&car_prev, &now, (float)((double)(tg - car_prev_t) / (double)(t - car_prev_t)), &at);
                    car_saved = now; wr(&at, car + 0x38); car_moved = 1;
                }
            }
            return;
        }
        rt_hook_skip = 1; eax = ret_eax; return;
    }
    cam_last = 0;
    if (!gfx_fps_mode() || !have || steps > 0) return;   /* run the controller */
    rt_hook_skip = 1; eax = ret_eax;                       /* no grid step: keep the last camera */
}
static void cam_post(void) {
    if (!gfx_fps_mode()) { have = 0; nhist = 0; return; }
    int ran = vs_on ? cam_ran : (steps > 0 || !have);
    if (ran) { memcpy(last_cam, G + arg, CAM_SIZE); ret_eax = eax; have = 1; }
    if (!vs_on) { if (!ran) memcpy(G + arg, last_cam, CAM_SIZE); nhist = 0; return; }
    /* variable steps: the car moves every frame, the controller on the grid; interpolate between grid steps */
    struct xf car, out, gcar; int have_car = car_xf(&car);
    gcar = car;
    if (car_moved) {                                /* the controller saw the car at its instant: put it back */
        u32 c = R32(CAR_LIST + 4 * R32(CAR_INDEX)); if (c) wr(&car_saved, c + 0x38);
        car = car_saved; car_moved = 0;
    }
    if (have_car) { car_prev = car; car_prev_t = SDL_GetTicksNS(); car_prev_ok = 1; }
    if (ran) {
        cam[0] = cam[1]; rel[0] = rel[1]; carh[0] = carh[1];
        rd(&cam[1], arg);
        if (have_car) { carh[1] = gcar; to_car(&cam[1], &gcar, &rel[1]); }
        if (nhist < 2) nhist++;
        if (nhist == 2 && have_car) {               /* trackside view: the camera stays while the car moves */
            float dc[3], dk[3];
            for (int j = 0; j < 3; j++) { dc[j] = cam[1].p[j] - cam[0].p[j]; dk[j] = carh[1].p[j] - carh[0].p[j]; }
            float mc = sqrtf(dot(dc, dc)), mk = sqrtf(dot(dk, dk));
            world = mk > 0.05f && mc < 0.3f * mk;
        }
    }
    if (nhist < 2) { memcpy(G + arg, last_cam, CAM_SIZE); return; }
    float a = (float)((double)cam_acc / TICK_NS); if (a > 1) a = 1;
    if (world || !have_car) lerp(&cam[0], &cam[1], a, &out);
    else { struct xf r; lerp(&rel[0], &rel[1], a, &r); from_car(&r, &car, &out); }
    wr(&out, arg);
}

/* ---- input at SYNC/MAX ----
 * The frame loop 0x4020e0 calls 0x425920 every frame, which runs the input mapping 0x43b290(dt) with dt = the race
 * clock's advance (16 ms steps, counter-based) clamped to 0.01..0.25 s: at high frame rates most frames get the 0.01
 * floor, so keyboard steering ramps and the 1/18 s device-poll timer ran too fast. And 0x43b290 polls the game
 * controllers (0x444e10, flag = 1) only when its 1/18 s timer expires (about 16 times a second at 62 fps), so the
 * analog steering input, and the front wheels that follow it, moved in visible steps. At SYNC/MAX: dt is the real
 * time since the previous call, and the controllers are read on every call. */
#define INPUT_FN     V->input_fn
#define POLL_FN      V->poll_fn
#define POLL_RET     V->poll_ret                    /* the return address of its call in the input mapping */
static u64 in_last;
static void input_pre(void) {
    if (!gfx_fps_mode()) { in_last = 0; return; }
    u64 t = SDL_GetTicksNS();
    float dt = in_last ? (float)((t - in_last) * 1e-9) : 0.016f; in_last = t;
    if (dt < 0.0005f) dt = 0.0005f; if (dt > 0.25f) dt = 0.25f;
    *(float *)(G + esp + 4) = dt;
}
static void poll_pre(void) { if (gfx_fps_mode() && R32(esp) == POLL_RET) W8(esp + 4, 1); }

/* ---- sound at SYNC/MAX ----
 * The sound engine's update 0x46dd70 (a function pointer in the tick list, [0x4dd8e0]) runs once per race tick: it
 * advances the voices (envelopes, the engine start, the engine loop) by a fixed amount per call and then mixes ahead
 * of the play cursor (0x4708b0 keeps about 80 ms queued). At SYNC/MAX it ran hundreds of times a second: effects
 * played fast and the engine loop popped. There it runs once per 16 ms of real time, as at the original rate. */
#define SOUND_FN V->sound_fn
static u64 snd_acc, snd_last;
static void sound_pre(void) {
    if (!gfx_fps_mode()) { snd_last = 0; return; }
    u64 t = SDL_GetTicksNS();
    if (!snd_last || t - snd_last > 8 * TICK_NS) snd_acc = TICK_NS; else snd_acc += t - snd_last;
    snd_last = t;
    if (snd_acc >= TICK_NS) { snd_acc -= TICK_NS; if (snd_acc > TICK_NS) snd_acc = TICK_NS; return; }
    rt_hook_skip = 1;                               /* not yet: skip (a plain ret, no arguments) */
}

/* a race is running: its camera controller was called within the last 200 ms (sdl.c: FPS counter) */
int camera_racing(void) { return last_call && SDL_GetTicksNS() - last_call < 200000000ull; }

void camera_init(void) {
    rt_hook(SOUND_FN, sound_pre, NULL);
    rt_hook(INPUT_FN, input_pre, NULL);
    rt_hook(POLL_FN, poll_pre, NULL);
    rt_hook(STEPS_FN, steps_pre, steps_post);
    rt_hook(PHYS_FN, phys_pre, NULL);
    rt_hook(CAM_FN, cam_pre, cam_post);
}
