/* Import binding, shim registry, guest heap, guest_call. */
#define _GNU_SOURCE
#include "shim.h"
#include <stdarg.h>
#include <strings.h>

u32 last_error;
int trace_imports;

struct shim { const char *name; int nargs; shim_fn fn; };
static struct shim shims[1024]; static int nshims;
void shim_register(const char *name, int nargs, shim_fn fn) { shims[nshims++] = (struct shim){name, nargs, fn}; }

struct import { const char *dll, *name; const struct shim *s; u32 (*cfn)(void *); void *ctx; int nargs; };
static struct import imports[IMPORT_MAX]; static int nimports;

static const struct shim *find_shim(const char *n) {
    for (int i = 0; i < nshims; i++) if (!strcmp(shims[i].name, n)) return &shims[i];
    return NULL;
}

void import_dispatch(unsigned idx) {
    if (idx >= (unsigned)nimports) { fprintf(stderr, "bad import index %u\n", idx); exit(72); }
    struct import *im = &imports[idx];
    if (im->cfn) {                                   /* context-carrying host function (COM methods) */
        if (trace_imports > 1) fprintf(stderr, "[imp] %s\n", im->name);
        u32 r = im->cfn(im->ctx);
        eax = r; RA = R32(esp); esp += 4 + 4 * im->nargs;
        return;
    }
    if (!im->s) {
        fprintf(stderr, "UNIMPLEMENTED IMPORT %s!%s (ret=0x%x, args %x %x %x %x)\n", im->dll, im->name, R32(esp), R32(esp + 4), R32(esp + 8), R32(esp + 12), R32(esp + 16));
        exit(72);
    }
    if (trace_imports)
        fprintf(stderr, "[imp] %s(%x, %x, %x, %x%s)\n", im->name, R32(esp + 4), R32(esp + 8), R32(esp + 12), R32(esp + 16), im->s->nargs > 4 ? ", ..." : "");
    u32 r = im->s->fn();
    eax = r;
    RA = R32(esp);
    esp += 4 + 4 * im->s->nargs;
    if (trace_imports) fprintf(stderr, "[imp]   -> %x\n", r);
}

/* Walk the guest PE import directory, point every IAT slot at a unique stub address. */
void bind_imports(u32 base) {
    u32 pe = base + R32(base + 0x3c);
    u32 impdir = R32(pe + 24 + 96 + 8);              /* DataDirectory[1].VirtualAddress */
    if (!impdir) return;
    for (u32 d = base + impdir; R32(d + 12); d += 20) {
        const char *dll = GS(base + R32(d + 12));
        u32 oft = R32(d), ft = R32(d + 16);
        if (!oft) oft = ft;
        for (int k = 0; R32(base + oft + 4 * k); k++) {
            u32 thunk = R32(base + oft + 4 * k);
            static char ord[32];
            const char *name;
            if (thunk & 0x80000000u) {
                static const struct { int o; const char *n; } wsock[] = { {2,"bind"},{3,"closesocket"},{7,"getsockopt"},{9,"htons"},{10,"inet_addr"},{12,"ioctlsocket"},
                    {15,"ntohs"},{17,"recvfrom"},{20,"sendto"},{21,"setsockopt"},{23,"socket"},{52,"gethostbyname"},{57,"gethostname"},{103,"WSAAsyncGetHostByName"},
                    {108,"WSACancelAsyncRequest"},{111,"WSAGetLastError"},{115,"WSAStartup"},{116,"WSACleanup"} };
                name = NULL;
                if (!strcasecmp(dll, "WSOCK32.dll")) for (unsigned w = 0; w < sizeof wsock / sizeof *wsock; w++) if (wsock[w].o == (int)(thunk & 0xffff)) name = wsock[w].n;
                if (!name) { snprintf(ord, sizeof ord, "ord%u", thunk & 0xffff); name = strdup(ord); }
            }
            else name = GS(base + thunk + 2);
            struct import *im = &imports[nimports];
            im->dll = dll; im->name = name; im->s = find_shim(name); im->cfn = NULL; if (im->s) im->nargs = im->s->nargs;
            W32(base + ft + 4 * k, IMPORT_BASE + 4 * nimports);
            nimports++;
        }
    }
}

void list_unimplemented(void) {
    for (int i = 0; i < nimports; i++) if (!imports[i].s && !imports[i].cfn) fprintf(stderr, "  missing: %s!%s\n", imports[i].dll, imports[i].name);
}

/* ---- guest heap: first-fit free list over a dedicated guest region ----
 * Above the main thread's stack (0x2ff00000-0x30000000, main.c): the heap used to start at 0x20000000 and, with every
 * race's surfaces leaked, reached the stack after about 7 races, overwrote return addresses and crashed the game. */
#define GH_BASE 0x30000000u
#define GH_END  0x60000000u
static u32 gh_top = GH_BASE;
struct gh_free { u32 addr, size; };
static struct gh_free freelist[8192]; static int nfree;
#define HDR 16

/* Free blocks are kept sorted by address and merged with free neighbours; allocation is best-fit (the smallest free
 * block that fits), and a free block at the top gives its space back. Before, first-fit without merging let small
 * allocations carve up big freed blocks (the community build allocates 32 MB per race), so the heap kept growing. */
static int fl_find(u32 a) { int lo = 0, hi = nfree; while (lo < hi) { int m = (lo + hi) / 2; if (freelist[m].addr < a) lo = m + 1; else hi = m; } return lo; }
static void fl_remove(int i) { memmove(&freelist[i], &freelist[i + 1], (size_t)(nfree - i - 1) * sizeof *freelist); nfree--; }
u32 gh_alloc(u32 size, int zero) {
    u32 need = (size + 15) & ~15u; if (need < 16) need = 16;
    int best = -1;
    for (int i = 0; i < nfree; i++)
        if (freelist[i].size >= need && (best < 0 || freelist[i].size < freelist[best].size)) { best = i; if (freelist[i].size == need) break; }
    if (best >= 0) {
        u32 a = freelist[best].addr, sz = freelist[best].size;
        if (sz - need >= 32) { freelist[best].addr += need + HDR; freelist[best].size = sz - need - HDR; }   /* stays sorted */
        else { need = sz; fl_remove(best); }
        W32(a - 4, need);
        if (zero) memset(G + a, 0, need);
        return a;
    }
    if (gh_top + HDR + need > GH_END) { fprintf(stderr, "[heap] guest heap full (%u bytes wanted)\n", size); return 0; }
    u32 a = gh_top + HDR; gh_top = a + need;
    W32(a - 4, need);
    if (zero) memset(G + a, 0, need);
    return a;
}
u32 gh_size(u32 p) { return R32(p - 4); }
void gh_free(u32 p) {
    if (!p || p < GH_BASE + HDR || p >= gh_top) return;
    u32 sz = R32(p - 4);
    int i = fl_find(p);
    if (i < nfree && freelist[i].addr == p) return;                  /* already free */
    if (i > 0 && freelist[i - 1].addr + freelist[i - 1].size > p - HDR) return;   /* inside a free block: not ours */
    if (i > 0 && freelist[i - 1].addr + freelist[i - 1].size == p - HDR) {        /* merge with the block before */
        i--; freelist[i].size += HDR + sz;
    } else {
        if (nfree >= 8192) return;
        memmove(&freelist[i + 1], &freelist[i], (size_t)(nfree - i) * sizeof *freelist); nfree++;
        freelist[i] = (struct gh_free){p, sz};
    }
    if (i + 1 < nfree && freelist[i].addr + freelist[i].size == freelist[i + 1].addr - HDR) {   /* and the one after */
        freelist[i].size += HDR + freelist[i + 1].size; fl_remove(i + 1);
    }
    W32(freelist[i].addr - 4, freelist[i].size);
    if (freelist[i].addr + freelist[i].size == gh_top) { gh_top = freelist[i].addr - HDR; fl_remove(i); }   /* the top */
}
u32 gh_realloc(u32 p, u32 size, int zero) {
    if (!p) return gh_alloc(size, zero);
    u32 old = gh_size(p);
    if (size <= old) return p;
    u32 n = gh_alloc(size, 0);
    if (!n) return 0;
    memcpy(G + n, G + p, old);
    if (zero) memset(G + n + old, 0, size - old);
    gh_free(p);
    return n;
}

/* ---- calling back into guest code ---- */
u32 guest_call(u32 fn, int nargs, ...) {
    u32 s_eax = eax, s_ecx = ecx, s_edx = edx, s_ebx = ebx, s_esp = esp, s_ebp = ebp, s_esi = esi, s_edi = edi, s_ra = RA;
    u32 args[16];
    va_list ap; va_start(ap, nargs);
    for (int i = 0; i < nargs; i++) args[i] = va_arg(ap, u32);
    va_end(ap);
    for (int i = nargs - 1; i >= 0; i--) { esp -= 4; W32(esp, args[i]); }
    esp -= 4; W32(esp, 0x7f000000u);
    dispatch(fn);
    u32 r = eax;
    eax = s_eax; ecx = s_ecx; edx = s_edx; ebx = s_ebx; esp = s_esp; ebp = s_ebp; esi = s_esi; edi = s_edi; RA = s_ra;
    return r;
}

/* address a guest can call for a named shim (GetProcAddress); 0 if there is no implementation */
u32 shim_stub_for(const char *name) {
    for (int i = 0; i < nimports; i++) if (!strcmp(imports[i].name, name)) return IMPORT_BASE + 4 * i;
    const struct shim *s = find_shim(name);
    if (!s || nimports >= IMPORT_MAX) return 0;
    imports[nimports] = (struct import){"dynamic", strdup(name), s};
    return IMPORT_BASE + 4 * nimports++;
}

/* register a host function reachable from guest code at a fresh stub address (used for COM vtable slots) */
u32 import_register_dynamic(const char *name, int nargs, u32 (*cfn)(void *), void *ctx) {
    if (nimports >= IMPORT_MAX) { fprintf(stderr, "out of import slots\n"); exit(75); }
    imports[nimports] = (struct import){"com", name, NULL, cfn, ctx, nargs};
    return IMPORT_BASE + 4 * nimports++;
}
u32 gh_top_get(void) { return gh_top; }
