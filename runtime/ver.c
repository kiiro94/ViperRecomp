/* Per-version guest addresses (see ver.h). 1.0: the original release (21 Oct 1998). 1.1: Sierra's patch (viper11.exe,
 * race.bin of 25 Jan 1999). 1.1 community: Sierra's patch in a community-patched build (re-linked 2004 for the CGN release, labelled "v1.2.5 2016" in Options); its spoiler edit
 * is undone in the translation (tools/disasm.py). The 1.0 table
 * was derived from the 1.1 one by matching the two disassemblies (NOTES.md). */
#include "ver.h"
#include <string.h>

/* only the versions whose translation was generated are built in (Makefile: -DHAVE_v10 / -DHAVE_v11) */
#ifdef HAVE_v10
extern const struct gen_ent v10_gen_tab[]; extern const unsigned v10_gen_tab_n;
#endif
#ifdef HAVE_v11
extern const struct gen_ent v11_gen_tab[]; extern const unsigned v11_gen_tab_n;
#endif
#ifdef HAVE_v11c
extern const struct gen_ent v11c_gen_tab[]; extern const unsigned v11c_gen_tab_n;
#endif

/* The physics' step constants (camera.c: set to the frame's step length during variable steps). Not the 62.5 in the
 * lap function (1.0 0x4c84b0 in 0x43d110, 1.1 0x4c94d8, 1.1c 0x4c9830): it turns the lap time into 16 ms ticks for the
 * ghost car and the times; set to the frame rate it made laps count 1.4-3x too many ticks (no best lap saved after the
 * first, the ghost cut from the wrong part of the replay). */
static const struct dtconst dtc10[] = {
    {0x4c7c20, 1}, {0x4c7da0, 1}, {0x4c85c4, 1}, {0x4c864c, 1}, {0x4c8994, 1},                    /* 0.016 */
    {0x4c85c0, -1}, {0x4c8650, -1}, {0x4c8934, -1}, {0x4c8948, -1},              /* 62.5 = 1 / dt */
    {0x4c88dc, 0.5f},                                                                            /* 0.008 */
    {0x4c7a20, -0.5f},                                                                           /* 31.25 = 1 / (2 dt) */
    {0x4c865c, 8},                       /* 0.128: clutch travel per step while shifting (gearbox 0x43fae0) */
    {0x4c7e60, 32}, {0x4c7dc8, 8},       /* 0.512 / 0.128 ramps (0x432c80) */
};
static const struct dtconst dtc11c[] = {
    {0x4c8f88, 1}, {0x4c9108, 1}, {0x4c9580, 1}, {0x4c9944, 1}, {0x4c99cc, 1}, {0x4c9d14, 1},     /* 0.016 */
    {0x4c9940, -1}, {0x4c99d0, -1}, {0x4c9cb4, -1}, {0x4c9cc8, -1},              /* 62.5 = 1 / dt */
    {0x4c9c5c, 0.5f},                                                                            /* 0.008 */
    {0x4c8d64, -0.5f},                                                                           /* 31.25 = 1 / (2 dt) */
    {0x4c99dc, 8},                       /* 0.128: clutch travel per step while shifting (gearbox 0x43ffc0) */
    {0x4c91c4, 32}, {0x4c91c8, 16},      /* 0.512 / 0.256 ramps (0x4330c0) */
};

static const struct dtconst dtc11[] = {
    {0x4c8c30, 1}, {0x4c8db0, 1}, {0x4c9228, 1}, {0x4c95ec, 1}, {0x4c9674, 1}, {0x4c99bc, 1},     /* 0.016 */
    {0x4c95e8, -1}, {0x4c9678, -1}, {0x4c995c, -1}, {0x4c9970, -1},              /* 62.5 = 1 / dt */
    {0x4c9904, 0.5f},                                                                            /* 0.008 */
    {0x4c8a30, -0.5f},                                                                           /* 31.25 = 1 / (2 dt) */
    {0x4c9684, 8},                       /* 0.128: clutch travel per step while shifting (gearbox 0x43fe20) */
    {0x4c8e70, 32}, {0x4c8e74, 16},      /* 0.512 / 0.256 ramps (0x432f50) */
};

static const struct gamever vers[] = {
#ifdef HAVE_v10
    { .stamp = 0x362dfdc2u, .name = "1.0", .tab = v10_gen_tab, .tab_n = &v10_gen_tab_n,
      .gfx_build = 0x47cd90, .rec_ctor = 0x408f50, .page_set = 0x4783b0, .page_vt = 0x4ca400, .rec_end = 0x55fe60,
      .style_a = 0x560acc, .style_b = 0x560d4c, .mode_avail = 0x44e3e0, .set_mode = 0x447b10, .gfx_save = 0x47d9d0,
      .race_start_ret = 0x45fb35, .video_mode = 0x53c9b8,
      .cam_fn = 0x421120, .steps_fn = 0x422740, .phys_fn = 0x421050, .counter = 0x508774, .car_list = 0x507d70,
      .car_index = 0x50876c, .replay_flag = 0x508a40, .paused = 0x508760, .game_mode = 0x4d4dd8, .step_flag = 0x4d4880,
      .input_fn = 0x43b290, .poll_fn = 0x444e10, .poll_ret = 0x43b2c5, .sound_fn = 0x46dd70,
      .dtc = dtc10, .ndtc = sizeof dtc10 / sizeof *dtc10,
      .tick_loop_ret = 0x414ca4, .tick_fn = 0x4166d0, .binding_fn = 0x446980 },
#endif
#ifdef HAVE_v11
    { .stamp = 0x36acae44u, .name = "1.1", .tab = v11_gen_tab, .tab_n = &v11_gen_tab_n,
      .gfx_build = 0x47d390, .rec_ctor = 0x408f20, .page_set = 0x478990, .page_vt = 0x4cb430, .rec_end = 0x561228,
      .style_a = 0x561e94, .style_b = 0x562114, .mode_avail = 0x44e720, .set_mode = 0x447e50, .gfx_save = 0x47dfe0,
      .race_start_ret = 0x45f9ff, .video_mode = 0x53dd40,
      .cam_fn = 0x4211d0, .steps_fn = 0x422900, .phys_fn = 0x421100, .counter = 0x509aac, .car_list = 0x509090,
      .car_index = 0x509aa4, .replay_flag = 0x509d78, .paused = 0x509a98, .game_mode = 0x4d5dd0, .step_flag = 0x4d5878,
      .input_fn = 0x43b5c0, .poll_fn = 0x445170, .poll_ret = 0x43b5f5, .sound_fn = 0x46e310,
      .dtc = dtc11, .ndtc = sizeof dtc11 / sizeof *dtc11,
      .tick_loop_ret = 0x414d54, .tick_fn = 0x416780, .binding_fn = 0x446ce0 },
#endif
#ifdef HAVE_v11c
    { .stamp = 0x40e074adu, .name = "1.1 (community patched, v1.2.5)", .tab = v11c_gen_tab, .tab_n = &v11c_gen_tab_n,
      .gfx_build = 0x47d900, .rec_ctor = 0x408f30, .page_set = 0x4790c0, .page_vt = 0x4cb788, .rec_end = 0x563828,
      .style_a = 0x564494, .style_b = 0x564714, .mode_avail = 0x44f4c0, .set_mode = 0x448c10, .gfx_save = 0x47e550,
      .race_start_ret = 0x46058f, .video_mode = 0x540340,
      .cam_fn = 0x421370, .steps_fn = 0x422ab0, .phys_fn = 0x4212a0, .counter = 0x50bc3c, .car_list = 0x50b220,
      .car_index = 0x50bc34, .replay_flag = 0x50bf08, .paused = 0x50bc28, .game_mode = 0x4d7028, .step_flag = 0x4d6ad0,
      .input_fn = 0x43b720, .poll_fn = 0x4452c0, .poll_ret = 0x43b75d, .sound_fn = 0x46ec50,
      .dtc = dtc11c, .ndtc = sizeof dtc11c / sizeof *dtc11c,
      .tick_loop_ret = 0x414af4, .tick_fn = 0x416520, .binding_fn = 0x447390 },
#endif
    { 0 }
};

const struct gamever *V;
const struct gamever *ver_find(u32 stamp) {
    for (unsigned i = 0; vers[i].stamp; i++) if (vers[i].stamp == stamp) return &vers[i];
    return NULL;
}
const char *ver_names(void) {
    static char buf[256]; buf[0] = 0;
    for (unsigned i = 0; vers[i].stamp; i++) {
        if (i) strcat(buf, ", ");
        strcat(buf, vers[i].name);
    }
    return buf[0] ? buf : "none (no translation built in)";
}
