/* Boot the recompiled game: viper [game dir] [-t]
 * Without a game dir: "Viper Racing" next to the executable, else "Viper Racing" in the current directory. */
#define _GNU_SOURCE
#include "ver.h"
#include "shim.h"
#include <unistd.h>
#include <SDL3/SDL.h>
#include "plat.h"

void rt_init(const char *pe);
void bind_imports(u32 base);
void rt_dump_trace(int n);
void list_unimplemented(void);
void shim_precreate_named(const char *);

int main(int argc, char **argv) {
    plat_console_init();
    const char *root = NULL;
    for (int i = 1; i < argc; i++) { if (!strcmp(argv[i], "-t")) trace_imports = 1; else if (!root) root = argv[i]; }
    char buf[1100];
    if (!root) {
        static char def[1100]; const char *base = SDL_GetBasePath();
        /* in an AppImage the program runs from its read-only mount: look next to the .AppImage file instead */
        static char aibase[1024]; const char *ai = getenv("APPIMAGE");
        if (ai && strlen(ai) < sizeof aibase) {
            strcpy(aibase, ai); char *sl = strrchr(aibase, '/');
            if (sl) { sl[1] = 0; base = aibase; }
        }
        snprintf(def, sizeof def, "%sViper Racing", base ? base : "");
        snprintf(buf, sizeof buf, "%s/Data/race.bin", def);
        FILE *t = fopen(buf, "rb"); if (t) fclose(t);
        root = t ? def : "Viper Racing";
    }
    if (plat_realpath(root, game_root, sizeof game_root)) {
        fprintf(stderr, "Game folder not found: %s\nPut your copy of Viper Racing in a folder named \"Viper Racing\" next to the program, or pass its path.\n", root);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Viper Racing", "Game folder not found.\n\nPut your copy of Viper Racing in a folder named \"Viper Racing\" next to the program, or pass its path as an argument.", NULL);
        return 1;
    }
    snprintf(buf, sizeof buf, "%s/Data/race.bin", game_root);
    rt_init(buf);
    /* pick the translation (and the runtime's addresses) for this race.bin, by its PE timestamp (ver.c) */
    u32 stamp = R32(0x400000 + R32(0x400000 + 0x3c) + 8);
    if (!V) {
        fprintf(stderr, "[boot] %s: unsupported version of Viper Racing (PE timestamp 0x%08x); supported: %s\n", buf, stamp, ver_names());
        char msg[512];
        snprintf(msg, sizeof msg, "This version of Viper Racing is not supported (race.bin PE timestamp 0x%08x).\n\nSupported versions: %s.", stamp, ver_names());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Viper Racing", msg, NULL);
        return 1;
    }
    fprintf(stderr, "[boot] Viper Racing %s\n", V->name);
    snprintf(buf, sizeof buf, "%s/Data", game_root);
    win_set_cwd(buf);
    snprintf(buf, sizeof buf, "%s/viper.reg", game_root);
    shim_init_registry(buf);

    /* fake TEB/PEB */
    memset(G + FS_BASE, 0, 0x2000);
    W32(FS_BASE + 0, 0xffffffff); W32(FS_BASE + 4, 0x30000000); W32(FS_BASE + 8, 0x2ff00000);
    W32(FS_BASE + 0x18, FS_BASE); W32(FS_BASE + 0x30, FS_BASE + 0x1000);
    shim_precreate_named("MGI Viper Racing 1998 Canary");   /* the launcher normally creates this */
    bind_imports(0x400000);
    extern void gfxopts_init(void); gfxopts_init();
    if (trace_imports) list_unimplemented();

    u32 entry = 0x400000 + R32(0x400000 + R32(0x400000 + 0x3c) + 24 + 16);
    esp = 0x2fff0000u;
    esp -= 4; W32(esp, 0x7f000000u);
    fprintf(stderr, "[boot] entry 0x%x\n", entry);
    int rc = rt_call(entry);
    rt_dump_trace(1500);
    fprintf(stderr, "[boot] last ret target RA=0x%x esp=0x%x\n", RA, esp);
    fprintf(stderr, "[boot] returned rc=%d eax=0x%x err=%s @0x%x\n", rc, eax, rt_err ? rt_err : "-", rt_err_addr);
    return rc;
}
