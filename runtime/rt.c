/* Host runtime: guest memory, PE loader, dispatch. Test driver in main() when RT_MAIN defined. */
#define _GNU_SOURCE
#include "rt.h"
#include "plat.h"
#include <stdarg.h>

u8 *G;
u32 eax, ecx, edx, ebx, esp, ebp, esi, edi;
int DF;
u32 RA;
long double fst_[8];
int ftop;
u16 fcw = 0x37f, fsw;
u8 fvalid;

#include "ver.h"

#include <setjmp.h>
void rt_dump_trace(int n);
static void *rt_jb[5]; static int rt_jb_code; static int rt_jb_set, rt_jb_saved;   /* __builtin_setjmp: no SEH unwinding on Windows */ const char *rt_err; u32 rt_err_addr;
void fatal_unimpl(u32 addr, const char *what) {
    if (rt_jb_set) { rt_err = what; rt_err_addr = addr; rt_jb_code = 70; __builtin_longjmp(rt_jb, 1); }
    fprintf(stderr, "UNIMPL at 0x%x: %s\n", addr, what);
    rt_dump_trace(40);
    exit(70);
}
int rt_set_jb_enabled(int on) { int o = rt_jb_set; if (on) rt_jb_set = rt_jb_saved; else { if (rt_jb_set) rt_jb_saved = rt_jb_set; rt_jb_set = 0; } return o; }
/* run a guest function; 0 = returned normally, else error code (70 unimpl, 71 bad dispatch) */
int rt_call(u32 fn);

void import_dispatch(unsigned idx);
#ifndef _WIN32   /* PE/COFF weak symbols are unreliable; the Windows build always links shim.c */
__attribute__((weak)) void import_dispatch(unsigned idx) { fprintf(stderr, "import %u called but no shim layer linked\n", idx); exit(72); }
#endif

/* hooks: host code run before/after a guest function reached through dispatch() (indirect calls, vtables) */
#define MAXHOOK 64
static struct { u32 a; void (*pre)(void); void (*post)(void); } hooks[MAXHOOK]; static int nhooks;
int rt_hook_skip;                     /* set by a pre hook: skip the original (a plain `ret`, the caller pops the args) */
void rt_hook(u32 a, void (*pre)(void), void (*post)(void)) { if (nhooks >= MAXHOOK) { fprintf(stderr, "[rt] too many hooks (0x%x): raise MAXHOOK\n", a); abort(); } { hooks[nhooks].a = a; hooks[nhooks].pre = pre; hooks[nhooks++].post = post; } }
void dispatch(u32 t) {
    for (int i = 0; i < nhooks; i++) if (hooks[i].a == t) {
        u32 h = hooks[i].a; void (*post)(void) = hooks[i].post;
        if (hooks[i].pre) hooks[i].pre();
        if (rt_hook_skip) { rt_hook_skip = 0; RA = R32(esp); esp += 4; }
        else { hooks[i].a = 0; dispatch(t); hooks[i].a = h; } /* run the original */
        if (post) post();
        return;
    }
    /* guest address -> translated function: a direct table over the code range (a few MB), built on first use */
    static gfn *dtab; static u32 dbase, dsize;
    if (__builtin_expect(!dtab, 0)) {
        const struct gen_ent *tab = V->tab; unsigned n = *V->tab_n;
        dbase = tab[0].a; dsize = tab[n - 1].a - dbase + 1;
        dtab = calloc(dsize, sizeof *dtab);
        for (unsigned i = 0; i < n; i++) dtab[tab[i].a - dbase] = tab[i].f;
    }
    if (t - dbase < dsize && dtab[t - dbase]) { dtab[t - dbase](); return; }
    if (t >= 0xF0000000u && t < 0xF0004000u) { import_dispatch((t - 0xF0000000u) / 4); return; }
    if (rt_jb_set) { rt_err = "dispatch to unknown address"; rt_err_addr = t; rt_jb_code = 71; __builtin_longjmp(rt_jb, 1); }
    fprintf(stderr, "dispatch to unknown guest address 0x%x\n", t);
    rt_dump_trace(40);
    exit(71);
}
int rt_call(u32 fn) {
    rt_jb_set = 1; rt_jb_code = 0;
    if (!__builtin_setjmp(rt_jb)) dispatch(fn);
    rt_jb_set = 0;
    return rt_jb_code;
}

int load_pe(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    u8 *b = malloc(n);
    if (fread(b, 1, n, f) != (size_t)n) return -1;
    fclose(f);
    u32 pe = *(u32 *)(b + 0x3c);
    u16 nsec = *(u16 *)(b + pe + 6), optsz = *(u16 *)(b + pe + 20);
    u32 base = *(u32 *)(b + pe + 24 + 28), hdrsz = *(u32 *)(b + pe + 24 + 60);
    memcpy(G + base, b, hdrsz);
    u8 *sh = b + pe + 24 + optsz;
    for (int i = 0; i < nsec; i++, sh += 40) {
        u32 vs = *(u32 *)(sh + 8), va = *(u32 *)(sh + 12), rs = *(u32 *)(sh + 16), ro = *(u32 *)(sh + 20);
        memcpy(G + base + va, b + ro, rs < vs ? rs : vs);
    }
    free(b);
    return 0;
}

#ifdef RT_TRACE
typedef struct { u32 a, r[8]; } trec;
#ifdef RT_RING
/* debugging build: keep only the last 8192 executed guest instructions */
static trec tr_ring[8192]; static unsigned tr_pos; static int tr_on = 1;
void rt_trace(u32 a) {
    trec *t = &tr_ring[tr_pos++ & 8191]; t->a = a;
    t->r[0] = eax; t->r[1] = ecx; t->r[2] = edx; t->r[3] = ebx; t->r[4] = esp; t->r[5] = ebp; t->r[6] = esi; t->r[7] = edi;
}
void rt_dump_trace(int n) {
    fprintf(stderr, "--- last %d guest instructions (oldest first) ---\n", n);
    for (int i = n; i > 0; i--) { trec *t = &tr_ring[(tr_pos - i) & 8191]; fprintf(stderr, "  %08x  eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x\n", t->a, t->r[0], t->r[1], t->r[2], t->r[3], t->r[4], t->r[5], t->r[6], t->r[7]); }
}
#else
static trec *tr_buf; static size_t tr_n, tr_cap; static int tr_on;
void rt_trace(u32 a) {
    if (!tr_on) return;
    if (tr_n == tr_cap) { tr_cap = tr_cap ? tr_cap * 2 : 4096; tr_buf = realloc(tr_buf, tr_cap * sizeof(trec)); }
    trec *t = &tr_buf[tr_n++]; t->a = a;
    t->r[0] = eax; t->r[1] = ecx; t->r[2] = edx; t->r[3] = ebx; t->r[4] = esp; t->r[5] = ebp; t->r[6] = esi; t->r[7] = edi;
}
void rt_trace_ctl(int on) { tr_on = on; if (on) tr_n = 0; }
void *rt_trace_buf(size_t *n) { *n = tr_n; return tr_buf; }
void rt_dump_trace(int n) { (void)n; }
#endif
#else
void rt_dump_trace(int n) { (void)n; }
#endif

void rt_init(const char *pe) {
    G = plat_reserve_guest();
    if (load_pe(pe)) { fprintf(stderr, "cannot load %s\n", pe); exit(1); }
    esp = 0x30000000u; fcw = 0x37f; fsw = 0; ftop = 0;
    V = ver_find(R32(0x400000 + R32(0x400000 + 0x3c) + 8));   /* NULL: unsupported version (main.c reports it) */
}

#ifdef RT_MAIN
/* usage: rt_test <race.bin> <hexaddr> [uint args... | f:float args...]  -> prints eax, edx, st0 */
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    rt_init(argv[1]);
    u32 fn = strtoul(argv[2], 0, 16);
    int na = argc - 3;
    for (int i = na - 1; i >= 0; i--) {
        u32 v;
        if (argv[3 + i][0] == 'f' && argv[3 + i][1] == ':') { float x = strtof(argv[3 + i] + 2, 0); memcpy(&v, &x, 4); }
        else v = strtoul(argv[3 + i], 0, 0);
        esp -= 4; W32(esp, v);
    }
    esp -= 4; W32(esp, 0xdeadbeef);
    u32 esp0 = esp + 4;
    dispatch(fn);
    printf("eax=0x%x edx=0x%x ecx=0x%x esp_delta=%d st0=%Lg ftop=%d\n", eax, edx, ecx, (int)(esp - esp0), ST(0), ftop);
    return 0;
}
#endif
