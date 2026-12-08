/* Boot the recompiled game: viper <game dir> [-t] */
#define _GNU_SOURCE
#include "shim.h"
#include <unistd.h>

void rt_init(const char *pe);
void bind_imports(u32 base);
void rt_dump_trace(int n);
void list_unimplemented(void);
void shim_precreate_named(const char *);

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : "Viper Racing";
    for (int i = 2; i < argc; i++) if (!strcmp(argv[i], "-t")) trace_imports = 1;
    char buf[1100];
    if (!realpath(root, game_root)) { perror(root); return 1; }
    snprintf(buf, sizeof buf, "%s/Data/race.bin", game_root);
    rt_init(buf);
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
