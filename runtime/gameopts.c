/* Options > Game: settings of the recompiled build about the game itself, in a tab of their own.
 *
 * The Options dialog (1.0 0x47b4e0) is one array of 56-byte control records handed to the dialog runner (1.0
 * 0x472b30: arg = {title, background, -2, records, 0}); the factory 0x472130 turns each record into a control. Its
 * tabs are records of their own:
 *   type 1, +4 = 0: begin a group. The dialog gives each group the next bit (1, 2, 4, ..., in record order) and
 *                   writes it to *(+0x20); the controls made until the group's end belong to it.
 *   type 1, +4 = 1: end of the group *(+0x20).
 *   type 0xc with +0x10 = -1: a tab. A radio whose value (+0x1c) is a pointer to a group's bit, read when the
 *                   radio is made; +0x20 the dialog's tab variable (saved as options_menu). A change of the tab
 *                   variable shows the group whose bit it holds and hides the others (radio update 0x4760f0).
 * Each original tab is a group holding one page control (type 0x17). Ours holds plain controls: a title (type 5,
 * style 0xb as the pages' titles), a label (type 5) and an OFF/ON cycler (type 8, style 0x15), placed like Driving
 * Aids' rows. The tab itself goes on the upper row with Hacks, half a tab to the left of it, between Sound and
 * Controls. Its group and tab are inserted before the first tab of the lower row, so the upper row is still drawn
 * behind it (as Hacks is). The array is copied with our records into guest memory and the runner's argument
 * pointed at the copy.
 *
 * Spoilers in Quick Race: a car's spoiler model (%ss.mod) is loaded by the car's model loader (1.0 0x465e20) only
 * when its third argument is set. The race car's constructor (1.0 0x463920) sets it from the career: an AI car
 * ('RACA') when [WorldGameOptions + 0x20] >= 4, the player's ('RACP') when it is >= 3 and the setup's value at
 * +0x188 is below -0.6. In a race that is not a career race (race type [WorldGameOptions + 0x10] below 4: Sprint,
 * Short, Long, Enduro; Amateur, Club, Pro and GT are the career's) the argument is replaced by the setting, for
 * every car. Career races keep the game's own choice. The community 1.1's patch that loads the spoiler for every
 * car is undone in its translation (tools/disasm.py), so all versions start from the same rule.
 *
 * New AI behaviour: the AI's pacing, see ai.c. */
#include "rt.h"
#include "ver.h"
#include "shim.h"
#include <string.h>

struct gover {
    u32 stamp;
    u32 runner, options_ret;            /* the dialog runner; return address of the Options dialog's call to it */
    u32 loader, loader_ret;             /* the car's model loader; return address of the car constructor's call */
    u32 wgo;                            /* WorldGameOptions */
};
static const struct gover gov[] = {
    {0x362dfdc2u, 0x472b30u, 0x47bafdu, 0x465e20u, 0x463aa6u, 0x53b17cu},   /* 1.0 */
    {0x36acae44u, 0x473110u, 0x47c0ddu, 0x466380u, 0x464006u, 0x53c544u},                 /* 1.1 */
    {0x40e074adu, 0x473990u, 0x47c51du, 0x466e70u, 0x464af6u, 0x53eb44u},                 /* 1.1 community */
};
static const struct gover *P;

#define REC 56u
static int spoilers = 1;                /* Spoilers in Quick Race: 1 ON (default: Quick Race cars have a tuned setup), 0 OFF (the game's own: none) */
static int spoilers_saved = -1;         /* -1: not chosen in the menu, not written to recomp.cfg */
static int new_ai = 1;                  /* New AI behaviour: 1 ON (default: the AI no longer slows down before the line), 0 OFF */
static int new_ai_saved = -1;
int gameopts_new_ai(void) { return new_ai; }
static u32 g_var, g_mask, g_list, g_title, g_label, g_tab, g_recs, g_aivar, g_ailabel;
static int dbg;

static u32 gstr(const char *s) { u32 n = (u32)strlen(s) + 1, p = gh_alloc(n, 0); memcpy(G + p, s, n); return p; }
static void rec(u32 r, u32 type, u32 a1, u32 x, u32 y, u32 a4, u32 text, u32 val, u32 var, u32 style) {
    memset(G + r, 0, REC);
    W32(r, type); W32(r + 4, a1); W32(r + 8, x); W32(r + 12, y); W32(r + 16, a4);
    W32(r + 0x18, text); W32(r + 0x1c, val); W32(r + 0x20, var); W32(r + 0x24, style);
}
static int is_tab(u32 r) { return R32(r) == 0xc && R32(r + 16) == 0xffffffffu; }

static void runner_pre(void) {
    if (R32(esp) != P->options_ret) return;
    u32 arg = R32(esp + 4), recs = R32(arg + 0xc);
    unsigned n = 0, first_low = 0; u32 lo_y = 0, up_y = ~0u, up_x = 0, tabvar = 0;
    for (; R32(recs + n * REC); n++) {
        u32 r = recs + n * REC;
        if (!is_tab(r)) continue;
        if (R32(r + 12) > lo_y) lo_y = R32(r + 12);
        if (R32(r + 12) < up_y) { up_y = R32(r + 12); up_x = R32(r + 8); }
        tabvar = R32(r + 0x20);
    }
    if (!tabvar || up_y == lo_y) { fprintf(stderr, "[gameopts] Options dialog not as expected: no Game tab\n"); return; }
    for (first_low = 0; first_low < n; first_low++) if (is_tab(recs + first_low * REC) && R32(recs + first_low * REC + 12) == lo_y) break;
    if (g_recs) gh_free(g_recs);
    g_recs = gh_alloc((n + 1 + 8) * REC, 1);
    memcpy(G + g_recs, G + recs, first_low * REC);
    u32 r = g_recs + first_low * REC;
    u32 style = R32(V->style_a) == R32(V->style_b) ? 0xb : 0xc;   /* label colour as the pages pick it */
    rec(r, 1, 0, 0, 0, 0, 0, 0, g_mask, 0); r += REC;                         /* group begin */
    rec(r, 5, 0, 0x28, 0x82, 0, g_title, 0, 0, 0xb); r += REC;               /* title, as Driving Aids' */
    rec(r, 5, 0, 0x32, 0x98, 0, g_label, 0, 0, style); r += REC;
    W32(g_var, spoilers);
    rec(r, 8, 0, 0x104, 0x98, 0, g_list, 0, g_var, 0x15); r += REC;
    rec(r, 5, 0, 0x32, 0xac, 0, g_ailabel, 0, 0, style); r += REC;           /* one row lower */
    W32(g_aivar, new_ai);
    rec(r, 8, 0, 0x104, 0xac, 0, g_list, 0, g_aivar, 0x15); r += REC;
    rec(r, 1, 1, 0, 0, 0, 0, 0, g_mask, 0); r += REC;                         /* group end */
    rec(r, 0xc, 0, up_x - 0x8c, up_y, 0xffffffffu, g_tab, g_mask, tabvar, 3); r += REC;   /* the tab */
    memcpy(G + r, G + recs + first_low * REC, (n + 1 - first_low) * REC);     /* the rest and the terminator */
    W32(arg + 0xc, g_recs);
}

/* the car constructor's call to the model loader: (name, ?, load the spoiler) */
static void loader_pre(void) {
    if (R32(esp) != P->loader_ret) return;
    u32 type = R32(P->wgo + 0x10);
    if (dbg) fprintf(stderr, "[gameopts] car model: race type %u, level %u, spoiler %u%s\n", type, R32(P->wgo + 0x20),
                     R32(esp + 12) & 0xff, type < 4 ? (spoilers ? " -> on" : " -> off") : " (career)");
    if (type < 4) W32(esp + 12, spoilers);
}

/* recomp.cfg (gfxopts.c reads and writes the file) */
int gameopts_cfg_line(const char *line) {
    char w[16];
    if (sscanf(line, "quick_race_spoilers %15s", w) == 1) { spoilers = spoilers_saved = !strcmp(w, "on"); return 1; }
    if (sscanf(line, "new_ai %15s", w) == 1) { new_ai = new_ai_saved = !strcmp(w, "on"); return 1; }
    return 0;
}
void gameopts_cfg_write(FILE *f) {
    if (spoilers_saved >= 0) fprintf(f, "quick_race_spoilers %s\n", spoilers_saved ? "on" : "off");
    if (new_ai_saved >= 0) fprintf(f, "new_ai %s\n", new_ai_saved ? "on" : "off");
}
/* every presented frame: a change in the menu is saved */
int gameopts_poll(void) {
    if (!g_var) return 0;
    u32 v = R32(g_var);
    int changed = 0;
    if (v < 2 && (int)v != spoilers) { spoilers = spoilers_saved = (int)v; changed = 1; }
    v = R32(g_aivar);
    if (v < 2 && (int)v != new_ai) { new_ai = new_ai_saved = (int)v; changed = 1; }
    return changed;
}

void gameopts_init(void) {
    for (unsigned i = 0; i < sizeof gov / sizeof *gov; i++) if (gov[i].stamp == V->stamp) P = &gov[i];
    if (!P) return;
    dbg = getenv("VIPER_GAMEOPTS_DEBUG") != NULL;
    g_var = gh_alloc(4, 1); W32(g_var, spoilers);
    g_mask = gh_alloc(4, 1);
    static const char list[] = "OFF\0" "ON\0";
    g_list = gh_alloc(sizeof list + 1, 1); memcpy(G + g_list, list, sizeof list);
    g_title = gstr("Game");
    g_label = gstr("Spoilers in Quick Race");
    g_ailabel = gstr("New AI behaviour");
    g_aivar = gh_alloc(4, 1); W32(g_aivar, new_ai);
    g_tab = gstr("GAME");                  /* the tabs' texts are upper case */
    rt_hook(P->runner, runner_pre, NULL);
    rt_hook(P->loader, loader_pre, NULL);
}
