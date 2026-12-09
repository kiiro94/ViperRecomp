/* Supported versions of the game (race.bin, told apart by its PE timestamp) and, per version, every guest address the
 * runtime uses. Each version has its own translation (build/v10, build/v11: tools/lift.py) and table (ver.c). */
#pragma once
#include "rt.h"

struct dtconst { u32 a; float k; };              /* a physics step constant: value = 0.016 * k (k < 0: 1 / (0.016 * -k)) */

struct gamever {
    u32 stamp; const char *name;
    const struct gen_ent *tab; const unsigned *tab_n;   /* the translation */
    /* Options > Graphics (gfxopts.c) */
    u32 gfx_build, rec_ctor, page_set, page_vt, rec_end, style_a, style_b;
    u32 mode_avail, set_mode, gfx_save, race_start_ret, video_mode;
    /* frame rate, camera, physics steps (camera.c) */
    u32 cam_fn, steps_fn, phys_fn, counter, car_list, car_index, replay_flag, paused, game_mode, step_flag;
    u32 input_fn, poll_fn, poll_ret, sound_fn;
    const struct dtconst *dtc; unsigned ndtc;
    /* the tick thread (shim_kernel.c: Sleep) */
    u32 tick_loop_ret, tick_fn;
    /* analog binding reader (input.c) */
    u32 binding_fn;
};

extern const struct gamever *V;
const struct gamever *ver_find(u32 stamp);
const char *ver_names(void);                     /* "1.0, 1.1 (CGN)" for messages */
