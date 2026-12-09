/* Recompilation-only settings, shown in the game's own Options > Graphics page and saved to Config/recomp.cfg.
 *
 * The page is built by 0x47d900 (thiscall, ecx = page): it fills an array of 56-byte control records with the record
 * constructor 0x408f30 (thiscall on the record, 14 stdcall arguments), ends it with the terminator record at 0x563828 and
 * hands it to 0x4790c0 (thiscall page, array). We hook the builder and, after it returns, add our own controls the same
 * way. Record constructor arguments:
 *   0 type (5 text, 8 cycler, 0xb checkbox, 0xc radio), 2 x, 3 y, 6 text (char*) or cycler list, 8 &variable,
 *   9 style (cycler 0x15, checkbox 7, text 0xb/0xc colour); the rest 0.
 * A cycler list is a packed multi-string ("OFF\0LOW\0HI\0\0", built by 0x475db0); its variable is the u32 index of
 * the selected entry. */
#include "shim.h"

extern int msaa_want, renderer_want;
extern char game_root[];

static const int msaa_values[4] = {1, 2, 4, 8};
static int msaa_index = -1;                      /* chosen setting (index into msaa_values), -1 = not chosen: */
#define MSAA_DEFAULT_GPU 2                       /*   then 4x with the GPU renderer, */
#define MSAA_DEFAULT_CPU 0                       /*   off with the CPU renderer (it costs a lot of CPU there) */
static int msaa_shown;                           /* value in the menu / in effect */
static int msaa_override = -1;                   /* VIPER_MSAA, this run only, never saved */
static int renderer_index = 1;                   /* 0 CPU, 1 GPU (default; falls back to CPU without Vulkan) */
static int renderer_shown;                       /* value the menu shows: CPU when the GPU is unavailable */
int gpu_unavailable(void);
static u32 g_var, g_list, g_label, g_recs;       /* guest memory for our controls */
static u32 g_rvar, g_rlist, g_rlabel;
static u32 page;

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
    }
    fclose(f);
}
static void cfg_save(void) {
    char p[1200]; cfg_path(p, sizeof p);
    FILE *f = fopen(p, "w"); if (!f) { fprintf(stderr, "[gfxopts] cannot write %s\n", p); return; }
    fprintf(f, "# Settings of the recompiled build (not read by the original game)\n");
    if (msaa_index >= 0) fprintf(f, "msaa %d\n", msaa_values[msaa_index]);   /* only once chosen in the menu */
    fprintf(f, "renderer %s\n", renderer_index ? "gpu" : "cpu");
    fclose(f);
}

static void gfx_pre(void) { page = ecx; }
static void make_record(u32 rec, u32 type, u32 x, u32 y, u32 text, u32 var, u32 style) {
    u32 s_ecx = ecx; ecx = rec;
    guest_call(0x408f30, 14, type, 0, x, y, 0, 0, text, 0, var, style, 0, 0, 0, 0);
    ecx = s_ecx;
}
static void add_records(u32 recs) {
    u32 s_ecx = ecx; ecx = page;
    guest_call(0x4790c0, 1, recs);
    ecx = s_ecx;
}
static void gfx_post(void) {
    if (!page) return;
    if (R32(page) != 0x4cb788) return;           /* not the normal graphics page (e.g. the no-3D-hardware warning) */
    W32(g_var, msaa_shown);                      /* the anti-aliasing in effect (see msaa_effective) */
    /* text colour exactly as the game picks it for its own labels */
    u32 style = R32(0x564494) == R32(0x564714) ? 0xb : 0xc;
    /* cycler + label, one row below Reflections (cycler 0x1b8,0x12c / label 0x1ed,0x12e) */
    make_record(g_recs, 8, 0x1b8, 0x140, g_list, g_var, 0x15);
    memcpy(G + g_recs + 56, G + 0x563828, 56);
    add_records(g_recs);
    make_record(g_recs, 5, 0x1ed, 0x142, g_label, 0, style);
    memcpy(G + g_recs + 56, G + 0x563828, 56);
    add_records(g_recs);
    renderer_shown = renderer_index && !gpu_unavailable();
    W32(g_rvar, renderer_shown);                 /* Renderer: CPU / GPU, one row lower */
    make_record(g_recs, 8, 0x1b8, 0x154, g_rlist, g_rvar, 0x15);
    memcpy(G + g_recs + 56, G + 0x563828, 56);
    add_records(g_recs);
    make_record(g_recs, 5, 0x1ed, 0x156, g_rlabel, 0, style);
    memcpy(G + g_recs + 56, G + 0x563828, 56);
    add_records(g_recs);
    page = 0;
}

/* the anti-aliasing in effect: the chosen one, or the default for the renderer in use */
static int msaa_effective(void) {
    if (msaa_override >= 0) return msaa_override;
    if (msaa_index >= 0) return msaa_index;
    return renderer_want && !gpu_unavailable() ? MSAA_DEFAULT_GPU : MSAA_DEFAULT_CPU;
}
static void msaa_apply(void) { msaa_shown = msaa_effective(); msaa_want = msaa_values[msaa_shown]; if (g_var) W32(g_var, msaa_shown); }

/* called once per presented frame */
void gfxopts_poll(void) {
    if (!g_var) return;
    u32 v = R32(g_var);
    if (v < 4 && (int)v != msaa_shown) {         /* only a change made in the menu is saved */
        msaa_index = v; msaa_override = -1; msaa_apply();
        cfg_save();
    }
    u32 r = R32(g_rvar);
    if (r < 2 && (int)r != renderer_shown) {
        renderer_index = renderer_shown = r; renderer_want = r;
        cfg_save();
    }
    if (msaa_effective() != msaa_shown) msaa_apply();   /* default follows the renderer */
}

void gfxopts_init(void) {
    cfg_load();
    const char *e = getenv("VIPER_MSAA");        /* override for testing; not saved */
    if (e) msaa_override = index_of(atoi(e));
    e = getenv("VIPER_RENDERER");                /* cpu | gpu, for this run only */
    if (e) renderer_index = !strcmp(e, "gpu");
    renderer_want = renderer_index;

    g_var = gh_alloc(4, 1);
    msaa_apply();
    static const char list[] = "OFF\0" "2X\0" "4X\0" "8X\0";   /* + the final empty string from the literal's NUL */
    g_list = gh_alloc(sizeof list + 1, 1); memcpy(G + g_list, list, sizeof list);
    g_label = gh_alloc(32, 1); strcpy((char *)G + g_label, "Anti-aliasing");
    g_rvar = gh_alloc(4, 1); renderer_shown = renderer_index; W32(g_rvar, renderer_shown);
    static const char rlist[] = "CPU\0" "GPU\0";
    g_rlist = gh_alloc(sizeof rlist + 1, 1); memcpy(G + g_rlist, rlist, sizeof rlist);
    g_rlabel = gh_alloc(16, 1); strcpy((char *)G + g_rlabel, "Renderer");
    g_recs = gh_alloc(2 * 56, 1);
    rt_hook(0x47d900, gfx_pre, gfx_post);
}
