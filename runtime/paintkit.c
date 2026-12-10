/* Paint Kit: Export and Import (Quick Race > Paint).
 *
 * The original has no file picker and says nothing when they work: Export writes the paint job to one fixed file,
 * Config\paint\paint.tga, Import reads it back; only a failure shows a dialog (and a missing file is reported as
 * "Must be 24-bit Targa file"). Export also fails if Config\paint does not exist. Here Export creates the folder
 * (shim_create_dirs: CreateFileA makes a missing parent folder), and both show the game's dialog (1.0 0x472f00:
 * title, text) with the file's path when they worked: they show one when they failed, so none shown means success. */
#include "rt.h"
#include "ver.h"
#include "shim.h"
#include <string.h>

extern int shim_create_dirs;


struct pkver { u32 stamp, exp, imp, dlg; };
static const struct pkver pkv[] = {
    {0x362dfdc2u, 0x4b6800u, 0x4b6920u, 0x472f00u},     /* 1.0 */
    {0x36acae44u, 0x4b6d40u, 0x4b6e60u, 0x4734e0u},     /* 1.1 */
    {0x40e074adu, 0x4b7030u, 0x4b7150u, 0x473d60u},     /* 1.1 community */
};
static const struct pkver *P;
static int active, shown;                               /* 1 export, 2 import; a dialog was shown */
static u32 s_title[2], s_text[2];

static u32 gstr(const char *s) { u32 n = (u32)strlen(s) + 1, p = gh_alloc(n, 0); memcpy(G + p, s, n); return p; }
static void dlg_pre(void) { if (active) shown = 1; }
static void begin(int k) { active = k; shown = 0; if (k == 1) shim_create_dirs = 1; }
static void end(void) {
    int k = active; active = 0; shim_create_dirs = 0;
    if (!k || shown) return;
    if (!s_title[0]) {
        s_title[0] = gstr("Export"); s_text[0] = gstr("Paint job exported to\nConfig\\paint\\paint.tga");
        s_title[1] = gstr("Import"); s_text[1] = gstr("Paint job imported from\nConfig\\paint\\paint.tga");
    }
    guest_call(P->dlg, 2, s_title[k - 1], s_text[k - 1]);
}
static void exp_pre(void) { begin(1); }
static void imp_pre(void) { begin(2); }

void paintkit_init(void) {
    for (unsigned i = 0; i < sizeof pkv / sizeof *pkv; i++) if (pkv[i].stamp == V->stamp) P = &pkv[i];
    if (!P) return;
    rt_hook(P->exp, exp_pre, end);
    rt_hook(P->imp, imp_pre, end);
    rt_hook(P->dlg, dlg_pre, NULL);
}
