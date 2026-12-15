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
 * Variable steps (the default at SYNC/MAX, normal racing only, not in multiplayer; VIPER_VARSTEP=0 turns them off): one physics step per frame, as long
 * as the frame's real time (split into steps of at most 16 ms). The physics' step constants (0.016, 62.5, 0.008,
 * 31.25, in the physics functions only) are set to that length for the steps and put back afterwards. The step
 * counter still advances in 16 ms steps, counted from the time the physics ran (not 0x422740's count, which drops
 * time after a stall), so the race clock, lap times, replay recording and ghost car stay in step with the cars. The camera controller runs on its own regular 16 ms clock (not the grid: the grid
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
static u64 vs_acc;                                  /* physics time not yet counted in 16 ms steps */
static s64 vs_carry;                                /* physics time owed to real time (a frame ended on a sample) */
static u64 vs_p1;                                   /* physics time at the end of this tick (ns, counter * 16 ms scale) */
static u64 st_end[16], st_len[16];                  /* this tick's variable steps: end time and length */
#define CUT_NS    (MIN_NS / 2)                      /* a frame ending this close to a sample time ends on it */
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
    extern int net_active(void);
    return varstep_env && gfx_fps_mode() && !net_active();   /* multiplayer: fixed steps (net.c) */
}

static void steps_pre(void) {
    if (!gfx_fps_mode() || realtime()) return;
    u64 t = SDL_GetTicksNS();
    if (t - vt > 6 * TICK_NS) vt = t - TICK_NS;     /* first call, or after a while: resync */
    if (t - vt >= TICK_NS) { vt += TICK_NS; return; }   /* a virtual tick: let it run */
    rt_hook_skip = 1; eax = 0; W8(V->step_flag, 0);         /* no step this tick */
}
static void mp_debug(void) {                       /* VIPER_MP_DEBUG=1: mode, steps and every car's position per tick */
    static int on = -1; if (on < 0) on = getenv("VIPER_MP_DEBUG") != NULL;
    if (!on) return;
    fprintf(stderr, "[mp] t %.2f mode %u steps %u ctr %u idx %u", SDL_GetTicksNS() / 1e6, R32(V->game_mode), eax, R32(COUNTER), R32(CAR_INDEX));
    for (int i = 0; i < 8; i++) { u32 c = R32(CAR_LIST + 4 * i); if (!c) break; float *f = (float *)(G + c + 0x38 + 36); fprintf(stderr, " | %.3f %.3f %.3f", f[0], f[1], f[2]); }
    fputc('\n', stderr);
}
static void steps_post(void) {
    mp_debug();
    steps = (int)eax;
    vs_on = 0;
    if (!camera_varstep() || !realtime()) { vs_last = 0; return; }
    u64 t = SDL_GetTicksNS();
    if (!vs_last || t - vs_last > 8 * TICK_NS) { vs_last = t - (steps > 0 ? TICK_NS : 0); vs_acc = 0; vs_carry = 0; }   /* start, or a stall */
    u64 d = t - vs_last;
    int n = 0, g = 0;
    u32 c0 = R32(COUNTER);
    u64 p0 = (u64)c0 * TICK_NS + vs_acc, p1 = p0;
    if (d >= MIN_NS) {
        if (d > 4 * TICK_NS) d = 4 * TICK_NS;
        vs_last = t;
        /* The replay (and the ghost cut from it) takes a sample when the counter reaches a multiple of 6: in the
         * original that is the state after the step 6j, at (6j + 1) * 16 ms exactly. A frame that contains such a
         * time is split there into two steps, so the sample is taken at that time (not at the end of whichever
         * frame crosses it: up to a frame late, which made the ghost surge and sag). A frame ending within CUT_NS
         * of it ends on it, the difference carried to the next frame (no tiny steps). */
        s64 tgt = (s64)(p0 + d) + vs_carry;
        if (tgt < (s64)(p0 + CUT_NS)) tgt = (s64)(p0 + CUT_NS);
        u64 cut = TICK_NS;
        if (p0 >= TICK_NS) cut = ((p0 - TICK_NS) / (6 * TICK_NS) + 1) * 6 * TICK_NS + TICK_NS;   /* next sample time after p0 */
        p1 = (u64)tgt;
        if (cut + CUT_NS >= p1 && cut <= p1 + CUT_NS) p1 = cut;
        vs_carry = tgt - (s64)p1;
        u64 seg[2][2]; int ns = 0;
        if (cut > p0 + CUT_NS && cut < p1) { seg[ns][0] = p0; seg[ns++][1] = cut; seg[ns][0] = cut; seg[ns++][1] = p1; }
        else { seg[ns][0] = p0; seg[ns++][1] = p1; }
        for (int k = 0; k < ns; k++) {                      /* each part in steps of at most 16 ms */
            u64 a = seg[k][0], b = seg[k][1]; int m = (int)((b - a + TICK_NS - 1) / TICK_NS); if (m < 1) m = 1;
            for (int i = 1; i <= m && n < 16; i++) { u64 e = a + (b - a) * (u64)i / (u64)m; st_end[n] = e; st_len[n] = e - (n ? st_end[n - 1] : p0); n++; }
        }
        u64 cn = p1 / TICK_NS; g = (int)(cn - c0); vs_acc = p1 - cn * TICK_NS;
    }
    /* the counter (race clock, lap times, replay and ghost position) advances by the time the physics ran, not by
     * 0x422740's count: that one runs at most 2 steps after a stall and drops the rest, while the physics catches up
     * on up to 4 steps' time, so the race clock fell behind the cars (ghost slow, lap times short) */
    vs_on = 1; vs_base = c0; vs_grid = g; vs_n = n; vs_i = 0; vs_p1 = p1;
    { static int told; if (!told) { told = 1; fprintf(stderr, "[camera] physics: one step per frame\n"); } }
    if (n) set_dt((float)st_len[0] * 1e-9f);
    eax = (u32)n;
}
/* each variable step sees the counter where the grid is during it (replay recording only writes when it changes) */
/* during a step the counter is the 16 ms step it finishes in (as in the original, where step k runs with counter k
 * and ends at (k + 1) * 16 ms); after the step the next step's length is set, before its input and AI run */
static void phys_pre(void) {
    if (!vs_on || vs_i >= vs_n) return;
    u64 e = st_end[vs_i];
    W32(COUNTER, e >= TICK_NS ? (u32)(e / TICK_NS) - 1 : 0u);
}
static void phys_post(void) {
    if (!vs_on || vs_i >= vs_n) return;
    vs_i++;
    if (vs_i < vs_n) set_dt((float)st_len[vs_i] * 1e-9f);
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

/* ---- ghost car ----
 * The ghost car (Time Trial) is played back by the race clock: 0x427c90 takes the sample (counter - lap start) / 6
 * and 0x427630 blends it with the next by (counter % 6) / 6 through 0x427b10 (this = ghost, current sample, next
 * sample, blend). The counter moves in whole 16 ms steps, so with variable steps the ghost moved only on the frames
 * where a step completed and stood still in between, while the cars move every frame: it stuttered. Here the blend
 * is moved to the physics time at the end of the frame (the counter plus the part of a step not yet counted). */
static u32 ghost_fn(void) {
    switch (V->stamp) { case 0x362dfdc2u: return 0x427b10u; case 0x36acae44u: return 0x427d10u; case 0x40e074adu: return 0x427db0u; }
    return 0;
}
static void ghost_pre(void) {
    if (!vs_on) return;
    u32 data = R32(ecx + 0xef4); int cnt = (int)R32(ecx + 0xef8);   /* the ghost's samples (60 bytes) and their count */
    u32 a = R32(esp + 4); float t = *(float *)(G + esp + 12);
    if (!data || cnt < 2 || a < data || (a - data) % 60) return;
    double end = (double)vs_p1 / TICK_NS - 1.0;          /* the counter the original would have at this frame's end */
    double ahead = end - (double)R32(COUNTER);
    if (ahead <= 0 || ahead > 8) return;
    double f = 6.0 * ((a - data) / 60) + 6.0 * t + ahead;                  /* steps into the ghost's lap */
    int s = (int)(f / 6.0);
    if (s >= cnt - 1) { s = cnt - 2; t = 1.0f; } else t = (float)((f - 6.0 * s) / 6.0);
    W32(esp + 4, data + 60u * (u32)s); W32(esp + 8, data + 60u * (u32)(s + 1)); *(float *)(G + esp + 12) = t;
}

void camera_init(void) {
    if (ghost_fn()) rt_hook(ghost_fn(), ghost_pre, NULL);
    rt_hook(SOUND_FN, sound_pre, NULL);
    rt_hook(INPUT_FN, input_pre, NULL);
    rt_hook(POLL_FN, poll_pre, NULL);
    rt_hook(STEPS_FN, steps_pre, steps_post);
    rt_hook(PHYS_FN, phys_pre, phys_post);
    rt_hook(CAM_FN, cam_pre, cam_post);
}
