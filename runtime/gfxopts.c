/* Recompilation-only settings, shown in the game's own Options > Graphics page and saved to Config/recomp.cfg.
 *
 * The page is built by 0x47cd90 (thiscall, ecx = page): it fills an array of 56-byte control records with the record
 * constructor 0x408f50 (thiscall on the record, 14 stdcall arguments), ends it with the terminator record at 0x55fe60 and
 * hands it to 0x4783b0 (thiscall page, array). We hook the builder and, after it returns, add our own controls the same
 * way. Record constructor arguments:
 *   0 type (5 text, 8 cycler, 0xb checkbox, 0xc radio), 2 x, 3 y, 6 text (char*) or cycler list, 8 &variable,
 *   9 style (cycler 0x15, checkbox 7, text 0xb/0xc colour); the rest 0.
 * A cycler list is a packed multi-string ("OFF\0LOW\0HI\0\0", built by 0x474f50); its variable is the u32 index of
 * the selected entry. */
#include "shim.h"
#include "ver.h"
#include <SDL3/SDL.h>

extern int msaa_want, renderer_want;
extern char game_root[];

static const int msaa_values[4] = {1, 2, 4, 8};
static int msaa_index = -1;                      /* chosen setting (index into msaa_values), -1 = not chosen: */
#define MSAA_DEFAULT_GPU 2                       /*   then 4x with the GPU renderer, */
#define MSAA_DEFAULT_CPU 0                       /*   off with the CPU renderer (it costs a lot of CPU there) */
static int msaa_shown;                           /* value in the menu / in effect */
static int msaa_override = -1;                   /* VIPER_MSAA, this run only, never saved */
/* Screen Resolution > Custom (GPU renderer only): the game's own radios (640x480, 800x600, 1024x768) select its
 * video_mode 2..4; we add a "Custom" radio on the same variable with the value 1. That is the game's 512x384 mode,
 * which it never offers here (no such display mode), so the value is free. With Custom the game runs at 1024x768
 * (the mode switch is redirected) and the 3D is drawn at the size typed into the box next to the radio. */
#define VM_CUSTOM 1
static int custom_on;                            /* video_mode is Custom (game's options.cfg / last options page) */
static int game_mode = 4;                        /* the game's video_mode setting (1 = Custom) */
static int custom_w, custom_h;                   /* the custom size (recomp.cfg `custom WxH`) */
static int custom_chosen;                        /* typed in the menu or read from recomp.cfg (else the desktop's) */
static int custom_override_w, custom_override_h; /* VIPER_RESOLUTION, this run only */
static int building;                             /* inside the graphics page builder */
extern int render_res_w, render_res_h;
static u32 g_ctext, g_ebuf;
#define EBUF_MAX 11                              /* characters the size box accepts */
static int desktop_h(void);
static int desktop_w_;
/* parse "2560x1440" or "1440" (4:3); widths below 4:3 become 4:3 (the game's frames are 4:3), wider ones widescreen,
 * up to 32:9 */
static int parse_size(const char *v, int *w, int *h) {
    int a = 0, b = 0;
    if (sscanf(v, "%d%*[xX* ]%d", &a, &b) == 2) ; else if (sscanf(v, "%d", &b) == 1) a = 0; else return 0;
    if (b < 240 || b > 4320) return 0;
    int w43 = (b * 4 + 2) / 3, wmax = (b * 32 + 8) / 9;
    *h = b; *w = a < w43 ? w43 : a > wmax ? wmax : a;
    if (*w > 8192) return 0;
    return 1;
}
static int renderer_index = 1;                   /* 0 CPU, 1 GPU (default; falls back to CPU without Vulkan) */
static int renderer_shown;                       /* value the menu shows: CPU when the GPU is unavailable */
int gpu_unavailable(void);
static u32 g_var, g_list, g_label, g_recs;       /* guest memory for our controls */
static u32 g_rvar, g_rlist, g_rlabel;
/* Fullscreen (borderless, the whole monitor): OFF / ON, Alt+Enter toggles. With Custom the 3D is then drawn at the
 * monitor's size; the game's own resolutions are scaled up to the monitor's height. */
static int fullscreen;
static u32 g_fvar, g_flist, g_flabel;
/* Frame rate: 0 = 62 (the game's own 16 ms tick), 1 = vsync (ticks as fast as the display's vsync lets the frames
 * go), 2 = uncapped. The game's simulation runs on real time (QueryPerformanceCounter), not on the tick count. */
static int fps_mode = 1;                         /* default SYNC */
static u32 g_pvar, g_plist, g_plabel;
/* FPS counter during races (sdl.c): OFF / ON, default ON; saved only once chosen in the menu */
static int fpsc = 1, fpsc_saved = -1;
static u32 g_cvar, g_clabel;
/* Brighter Cars (carlight.c): checkbox under Bilinear Filtering, next to Shading; ON by default, saved once chosen */
static int bright_saved = -1;
static u32 g_bvar, g_blabel;
int carlight_get(void); void carlight_set(int);
/* the values recomp.cfg holds: the VIPER_RENDERER / VIPER_FULLSCREEN / VIPER_FPS overrides change only the live ones */
static int renderer_saved = 1, fullscreen_saved, fps_saved = -1;   /* fps_saved -1: not chosen, not saved */
static const char *const fps_names[3] = {"62", "vsync", "uncapped"};
static u32 page;
static u32 live_page;                            /* the graphics page while Options is open (built .. saved) */

static int index_of(int samples) { for (int i = 0; i < 4; i++) if (msaa_values[i] == samples) return i; return 0; }

static void cfg_path(char *out, size_t n) { snprintf(out, n, "%s/Config/recomp.cfg", game_root); }
static void cfg_load(void) {
    char p[1200]; cfg_path(p, sizeof p);
    FILE *f = fopen(p, "r"); if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        int v; char w[16];
        if (sscanf(line, "msaa %d", &v) == 1) msaa_index = index_of(v);
        if (sscanf(line, "renderer %15s", w) == 1) renderer_index = !strcmp(w, "gpu");
        if (sscanf(line, "fullscreen %15s", w) == 1) fullscreen = !strcmp(w, "on");
        if (sscanf(line, "framerate %15s", w) == 1) for (int i = 0; i < 3; i++) if (!strcmp(w, fps_names[i])) fps_mode = fps_saved = i;
        if (sscanf(line, "fps_counter %15s", w) == 1) fpsc = fpsc_saved = !strcmp(w, "on");
        if (sscanf(line, "bright_cars %15s", w) == 1) { bright_saved = !strcmp(w, "on"); carlight_set(bright_saved); }
        if (sscanf(line, "custom %15s", w) == 1) custom_chosen = parse_size(w, &custom_w, &custom_h);
        { extern int gameopts_cfg_line(const char *); gameopts_cfg_line(line); }
    }
    fclose(f);
}
static void cfg_save(void) {
    char p[1200]; cfg_path(p, sizeof p);
    FILE *f = fopen(p, "w"); if (!f) { fprintf(stderr, "[gfxopts] cannot write %s\n", p); return; }
    fprintf(f, "# Settings of the recompiled build (not read by the original game)\n");
    if (msaa_index >= 0) fprintf(f, "msaa %d\n", msaa_values[msaa_index]);   /* only once chosen in the menu */
    fprintf(f, "renderer %s\n", renderer_saved ? "gpu" : "cpu");
    fprintf(f, "fullscreen %s\n", fullscreen_saved ? "on" : "off");
    if (fps_saved >= 0) fprintf(f, "framerate %s\n", fps_names[fps_saved]);   /* only once chosen in the menu */
    if (fpsc_saved >= 0) fprintf(f, "fps_counter %s\n", fpsc_saved ? "on" : "off");
    if (bright_saved >= 0) fprintf(f, "bright_cars %s\n", bright_saved ? "on" : "off");
    if (custom_chosen) fprintf(f, "custom %dx%d\n", custom_w, custom_h);
    { extern void gameopts_cfg_write(FILE *); gameopts_cfg_write(f); }
    fclose(f);
}

static void gfx_pre(void) { page = ecx; building = 1; }
static void make_record_full(u32 rec, u32 type, u32 x, u32 y, u32 w, u32 h, u32 text, u32 a7, u32 var, u32 style) {
    u32 s_ecx = ecx; ecx = rec;
    guest_call(V->rec_ctor, 14, type, 0, x, y, w, h, text, a7, var, style, 0, 0, 0, 0);
    ecx = s_ecx;
}
static void make_record(u32 rec, u32 type, u32 x, u32 y, u32 text, u32 var, u32 style) {
    make_record_full(rec, type, x, y, 0, 0, text, 0, var, style);
}
static void add_records(u32 recs) {
    u32 s_ecx = ecx; ecx = page;
    guest_call(V->page_set, 1, recs);
    ecx = s_ecx;
}
static void gfx_post(void) {
    building = 0;
    if (!page) return;
    if (R32(page) != V->page_vt) return;           /* not the normal graphics page (e.g. the no-3D-hardware warning) */
    W32(g_var, msaa_shown);                      /* the anti-aliasing in effect (see msaa_effective) */
    /* text colour exactly as the game picks it for its own labels */
    u32 style = R32(V->style_a) == R32(V->style_b) ? 0xb : 0xc;
    /* cycler + label, one row below Reflections (cycler 0x1b8,0x12c / label 0x1ed,0x12e) */
    make_record(g_recs, 8, 0x1b8, 0x140, g_list, g_var, 0x15);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    make_record(g_recs, 5, 0x1ed, 0x142, g_label, 0, style);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    renderer_shown = renderer_index && !gpu_unavailable();
    W32(g_rvar, renderer_shown);                 /* Renderer: CPU / GPU, one row lower */
    make_record(g_recs, 8, 0x1b8, 0x154, g_rlist, g_rvar, 0x15);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    make_record(g_recs, 5, 0x1ed, 0x156, g_rlabel, 0, style);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    W32(g_fvar, fullscreen);                     /* Fullscreen: OFF / ON, one row lower */
    make_record(g_recs, 8, 0x1b8, 0x168, g_flist, g_fvar, 0x15);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    make_record(g_recs, 5, 0x1ed, 0x16a, g_flabel, 0, style);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    W32(g_pvar, fps_mode);                       /* Frame rate: 62 / SYNC / MAX, middle column under Mipmap */
    make_record(g_recs, 8, 0xfa, 0x154, g_plist, g_pvar, 0x15);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    make_record(g_recs, 5, 0x12f, 0x156, g_plabel, 0, style);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    W32(g_cvar, fpsc);                           /* FPS counter: OFF / ON, one row lower */
    make_record(g_recs, 8, 0xfa, 0x168, g_flist, g_cvar, 0x15);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    make_record(g_recs, 5, 0x12f, 0x16a, g_clabel, 0, style);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    W32(g_bvar, carlight_get());                 /* Brighter Cars: checkbox (label included) like the game's, */
    make_record(g_recs, 0xb, 0x3c, 0x136, g_blabel, g_bvar, 7);   /* under Bilinear Filtering, beside Mipmap */
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    /* Screen Resolution: "Custom" radio under 1024 x 768 (radio 0x0c: text, value, &video_mode, style 8, as the game's)
     * and the size box after it (edit 0x09 as the main menu's name box: w, h, 1, -(max+1), buffer, style 9) */
    make_record_full(g_recs, 0xc, 0xc8, 0xaa, 0, 0, g_ctext, VM_CUSTOM, page + 0x18, 8);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    snprintf((char *)G + g_ebuf, EBUF_MAX + 1, "%dx%d", custom_w, custom_h);
    make_record_full(g_recs, 9, 0x12a, 0xa8, 0x78, 0x10, 1, (u32)-(EBUF_MAX + 1), g_ebuf, 9);
    memcpy(G + g_recs + 56, G + V->rec_end, 56);
    add_records(g_recs);
    live_page = page;
    page = 0;
}

/* the anti-aliasing in effect: the chosen one, or the default for the renderer in use */
static int msaa_effective(void) {
    if (msaa_override >= 0) return msaa_override;
    if (msaa_index >= 0) return msaa_index;
    return renderer_want && !gpu_unavailable() ? MSAA_DEFAULT_GPU : MSAA_DEFAULT_CPU;
}
static int desktop_h(void) {                     /* height of the primary display's desktop mode, 0 if unknown */
    static int h = -1;
    if (h < 0) {
        h = 0;
        if (SDL_WasInit(SDL_INIT_VIDEO) || SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
            if (m) { h = m->h; desktop_w_ = m->w; }
        }
    }
    return h;
}
/* the size the 3D is drawn at: the custom size with Custom and the GPU renderer, else the game's own (0) */
static void res_apply(void) {
    /* windowed: Screen Resolution decides (Custom = the size box); fullscreen: always the monitor's size */
    int on = (custom_on || fullscreen) && renderer_want && !gpu_unavailable();
    render_res_w = on ? (custom_override_h ? custom_override_w : custom_w) : 0;
    render_res_h = on ? (custom_override_h ? custom_override_h : custom_h) : 0;
    if (on && fullscreen) {                      /* fullscreen: the monitor's size (4:3 .. 32:9) */
        extern int sdl_monitor_size(int *w, int *h); int mw, mh; char d[32];
        if (sdl_monitor_size(&mw, &mh)) { snprintf(d, sizeof d, "%dx%d", mw, mh); parse_size(d, &render_res_w, &render_res_h); }
    }
}
int gfx_fullscreen(void) { return fullscreen; }
int gfx_fps_mode(void) { return fps_mode; }
int gfx_fps_counter(void) { return fpsc; }
/* Alt+Enter, or the menu: switch and save; the menu shows the new value */
void gfx_set_fullscreen(int on) {
    fullscreen = fullscreen_saved = !!on; if (g_fvar) W32(g_fvar, fullscreen);
    cfg_save();
    extern void sdl_apply_fullscreen(void); sdl_apply_fullscreen();
    res_apply();
}
/* the resolution in effect (0 x 0: the game's own), for the window's initial size */
void gfx_resolution(int *w, int *h) { res_apply(); *w = render_res_w; *h = render_res_h; }
/* the window size for the Screen Resolution setting: the mode's size, or the custom size */
void gfx_window_size(int *w, int *h) {
    static const int mw[5] = {0, 512, 640, 800, 1024}, mh[5] = {0, 384, 480, 600, 768};
    if (game_mode == VM_CUSTOM) {
        *w = custom_override_h ? custom_override_w : custom_w; *h = custom_override_h ? custom_override_h : custom_h;
    } else if (game_mode >= 2 && game_mode <= 4) { *w = mw[game_mode]; *h = mh[game_mode]; }
    else { *w = 1024; *h = 768; }
}
/* hooks (calls routed through dispatch by tools/lift.py HOOKED_CALLS) */
static u32 avail_arg;
#define RACE_START_RET V->race_start_ret                 /* return address of the race start's 0x44e3e0(video_mode) check */
static void avail_pre(void) {
    /* fullscreen ignores Screen Resolution: the race starts in Custom (1024x768, 3D at the monitor's size) */
    if (fullscreen && R32(esp) == RACE_START_RET) { W32(V->video_mode, VM_CUSTOM); W32(esp + 4, VM_CUSTOM); }
    avail_arg = R32(esp + 4);
}
static void avail_post(void) {                   /* Custom is an available mode, except to the page builder */
    if (avail_arg == VM_CUSTOM && !building) eax = (eax & ~0xffu) | 1;
}
static void setmode_pre(void) {                  /* Custom runs the game at 1024x768 */
    if (R32(esp + 4) != VM_CUSTOM) return;
    W32(esp + 4, 4);
    const char *why = fullscreen ? "fullscreen" : "Custom";
    if (render_res_w) fprintf(stderr, "[gfxopts] video mode %s: 1024x768, 3D at %dx%d\n", why, render_res_w, render_res_h);
    else fprintf(stderr, "[gfxopts] video mode %s: 1024x768 (drawing above it needs the GPU renderer)\n", why);
}
/* take the page's video_mode and (if use_box) the size box; the window follows when either changed (a size set by
 * hand stays until then) */
static void take_page(u32 pg, int use_box) {
    int old_mode = game_mode, old_w = custom_w, old_h = custom_h;
    game_mode = R32(pg + 0x18);
    custom_on = game_mode == VM_CUSTOM;
    char t[EBUF_MAX + 1]; memcpy(t, G + g_ebuf, EBUF_MAX); t[EBUF_MAX] = 0;
    int w, h;
    if (use_box && parse_size(t, &w, &h) && (w != custom_w || h != custom_h)) { custom_w = w; custom_h = h; custom_chosen = 1; custom_override_h = 0; cfg_save(); }
    res_apply();
    if (game_mode != old_mode || (custom_on && (custom_w != old_w || custom_h != old_h))) {
        if (getenv("VIPER_GFXDBG")) fprintf(stderr, "[gfxopts] video_mode %d, size box \"%s\"\n", game_mode, t);
        extern void sdl_window_follow(void); sdl_window_follow();
    }
}
static void save_pre(void) { take_page(ecx, 1); live_page = 0; }   /* the options page closes */
/* while Options is open: a radio click applies at once; the size box once typing paused for a second, or on Enter
 * (typing "1600x1200" passes through "1600", itself a valid height) */
static void poll_page(void) {
    if (!live_page || R32(live_page) != V->page_vt) return;
    static char last[EBUF_MAX + 1]; static u64 changed_at; static unsigned enters;
    extern unsigned sdl_enter_count;
    char t[EBUF_MAX + 1]; memcpy(t, G + g_ebuf, EBUF_MAX); t[EBUF_MAX] = 0;
    u64 now = SDL_GetTicks();
    if (strcmp(t, last)) { strcpy(last, t); changed_at = now; }
    int box = (changed_at && now - changed_at >= 1000) || enters != sdl_enter_count;
    if (box) changed_at = 0;
    enters = sdl_enter_count;
    if ((int)R32(live_page + 0x18) != game_mode || box) take_page(live_page, box);
}
/* video_mode from the game's own options.cfg */
static void read_game_mode(void) {
    char p[1200]; snprintf(p, sizeof p, "%s/Config/options.cfg", game_root);
    FILE *f = fopen(p, "r"); if (!f) return;
    char line[256]; int v;
    while (fgets(line, sizeof line, f)) if (sscanf(line, "video_mode %d", &v) == 1) { game_mode = v; custom_on = v == VM_CUSTOM; }
    fclose(f);
}
static void msaa_apply(void) { msaa_shown = msaa_effective(); msaa_want = msaa_values[msaa_shown]; if (g_var) W32(g_var, msaa_shown); }

/* called once per presented frame */
void gfxopts_poll(void) {
    if (!g_var) return;
    poll_page();
    { extern int gameopts_poll(void); if (gameopts_poll()) cfg_save(); }
    u32 v = R32(g_var);
    if (v < 4 && (int)v != msaa_shown) {         /* only a change made in the menu is saved */
        msaa_index = v; msaa_override = -1; msaa_apply();
        cfg_save();
    }
    u32 pv = R32(g_pvar);
    if (pv < 3 && (int)pv != fps_mode) {
        fps_mode = fps_saved = pv; cfg_save();
        extern void sdl_apply_vsync(void); sdl_apply_vsync();
        fprintf(stderr, "[gfxopts] frame rate %s\n", fps_names[fps_mode]);
    }
    u32 cv = R32(g_cvar);
    if (cv < 2 && (int)cv != fpsc) { fpsc = fpsc_saved = cv; cfg_save(); }
    int bv = R8(g_bvar) != 0;
    if (bv != carlight_get()) { carlight_set(bv); bright_saved = bv; cfg_save(); }
    u32 fv = R32(g_fvar);
    if (fv < 2 && (int)fv != fullscreen) gfx_set_fullscreen(fv);
    u32 r = R32(g_rvar);
    if (r < 2 && (int)r != renderer_shown) {
        renderer_index = renderer_shown = r; renderer_want = r; renderer_saved = r;
        cfg_save();
    }
    if (msaa_effective() != msaa_shown) msaa_apply();   /* defaults follow the renderer */
    res_apply();                                 /* follows the renderer */
}

void gfxopts_init(void) {
    cfg_load();
    renderer_saved = renderer_index; fullscreen_saved = fullscreen;
    const char *e = getenv("VIPER_MSAA");        /* override for testing; not saved */
    if (e) msaa_override = index_of(atoi(e));
    e = getenv("VIPER_RENDERER");                /* cpu | gpu, for this run only */
    if (e) renderer_index = !strcmp(e, "gpu");
    renderer_want = renderer_index;

    read_game_mode();
    if (!custom_h) {                             /* not chosen yet: the desktop's size (4:3 at least, 32:9 at most) */
        int dh = desktop_h(); char d[32];
        snprintf(d, sizeof d, "%dx%d", dh >= 480 ? desktop_w_ : 1920, dh >= 480 ? dh : 1440);
        if (!parse_size(d, &custom_w, &custom_h)) { custom_w = 1920; custom_h = 1440; }
    }
    e = getenv("VIPER_RESOLUTION");              /* custom size for this run (WxH or height); not saved */
    if (e && !parse_size(e, &custom_override_w, &custom_override_h)) fprintf(stderr, "[gfxopts] VIPER_RESOLUTION=%s: not a size\n", e);
    g_var = gh_alloc(4, 1);
    msaa_apply();
    res_apply();
    g_ctext = gh_alloc(16, 1); strcpy((char *)G + g_ctext, "Custom");
    g_ebuf = gh_alloc(EBUF_MAX + 4, 1);
    static const char list[] = "OFF\0" "2X\0" "4X\0" "8X\0";   /* + the final empty string from the literal's NUL */
    g_list = gh_alloc(sizeof list + 1, 1); memcpy(G + g_list, list, sizeof list);
    g_label = gh_alloc(32, 1); strcpy((char *)G + g_label, "Anti-aliasing");
    g_rvar = gh_alloc(4, 1); renderer_shown = renderer_index; W32(g_rvar, renderer_shown);
    static const char rlist[] = "CPU\0" "GPU\0";
    g_rlist = gh_alloc(sizeof rlist + 1, 1); memcpy(G + g_rlist, rlist, sizeof rlist);
    g_rlabel = gh_alloc(16, 1); strcpy((char *)G + g_rlabel, "Renderer");
    e = getenv("VIPER_FULLSCREEN");              /* 0 / 1, this run only */
    if (e) fullscreen = atoi(e) != 0;
    g_fvar = gh_alloc(4, 1); W32(g_fvar, fullscreen);
    static const char flist[] = "OFF\0" "ON\0";
    g_flist = gh_alloc(sizeof flist + 1, 1); memcpy(G + g_flist, flist, sizeof flist);
    g_flabel = gh_alloc(16, 1); strcpy((char *)G + g_flabel, "Fullscreen");
    e = getenv("VIPER_FPS");                     /* 62 / vsync / uncapped, this run only */
    if (e) for (int i = 0; i < 3; i++) if (!strcmp(e, fps_names[i])) fps_mode = i;
    g_pvar = gh_alloc(4, 1); W32(g_pvar, fps_mode);
    static const char plist[] = "62\0" "SYNC\0" "MAX\0";      /* five letters overflow the box */
    g_plist = gh_alloc(sizeof plist + 1, 1); memcpy(G + g_plist, plist, sizeof plist);
    g_plabel = gh_alloc(16, 1); strcpy((char *)G + g_plabel, "Frame rate");
    g_cvar = gh_alloc(4, 1); W32(g_cvar, fpsc);
    g_clabel = gh_alloc(16, 1); strcpy((char *)G + g_clabel, "FPS counter");
    g_bvar = gh_alloc(4, 1); W32(g_bvar, carlight_get());
    g_blabel = gh_alloc(16, 1); strcpy((char *)G + g_blabel, "Brighter Cars");
    g_recs = gh_alloc(2 * 56, 1);
    { extern void camera_init(void); camera_init(); }
    { extern void input_init(void); input_init(); }
    { extern void mirror_init(void); mirror_init(); }
    { extern void paintkit_init(void); paintkit_init(); }
    { extern void lod_init(void); lod_init(); }
    { extern void gameopts_init(void); gameopts_init(); }
    { extern void ai_init(void); ai_init(); }
    { extern void carlight_init(void); carlight_init(); }
    rt_hook(V->gfx_build, gfx_pre, gfx_post);
    rt_hook(V->mode_avail, avail_pre, avail_post);
    rt_hook(V->set_mode, setmode_pre, NULL);
    rt_hook(V->gfx_save, save_pre, NULL);
}
