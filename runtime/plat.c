#define _GNU_SOURCE
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

int plat_wildcard(const char *p, const char *s) {
    if (!strcmp(p, "*.*") || !strcmp(p, "*")) return 1;
    while (*p) {
        if (*p == '*') { p++; if (!*p) return 1; for (; *s; s++) if (plat_wildcard(p, s)) return 1; return plat_wildcard(p, s); }
        if (!*s) return !strcmp(p, ".*") || !strcmp(p, "*");   /* "name.*" also matches "name" */
        if (*p != '?' && tolower((unsigned char)*p) != tolower((unsigned char)*s)) return 0;
        p++; s++;
    }
    return !*s;
}
uint64_t plat_mono_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }

#ifdef _WIN32
/* ======================= Windows ======================= */
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <fcntl.h>

static uint8_t *guest_base;
static LONG CALLBACK commit_on_touch(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *a = (uint8_t *)e->ExceptionRecord->ExceptionInformation[1];
    if (!guest_base || a < guest_base || a >= guest_base + (1ull << 32)) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *chunk = guest_base + (((uint64_t)(a - guest_base)) & ~0xffffull);
    if (!VirtualAlloc(chunk, 0x10000, MEM_COMMIT, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_CONTINUE_EXECUTION;
}
void *plat_reserve_guest(void) {
    guest_base = VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);
    if (!guest_base) { fprintf(stderr, "cannot reserve 4 GB of address space for the game\n"); exit(1); }
    AddVectoredExceptionHandler(1, commit_on_touch);
    return guest_base;
}
void plat_commit(void *p, size_t n) {
    if (!n) return;
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)0xffff, e = ((uintptr_t)p + n + 0xffff) & ~(uintptr_t)0xffff;
    VirtualAlloc((void *)a, e - a, MEM_COMMIT, PAGE_READWRITE);
}
void plat_decommit_zero(void *p, size_t n) { memset(p, 0, n); }

struct plat_ctx { void *fiber; };
static struct plat_ctx main_ctx;
plat_ctx *plat_ctx_main(void) {
    if (!main_ctx.fiber) { main_ctx.fiber = ConvertThreadToFiber(NULL); if (!main_ctx.fiber) main_ctx.fiber = GetCurrentFiber(); }
    return &main_ctx;
}
static void CALLBACK fiber_start(void *fn) { ((void (*)(void))fn)(); }
plat_ctx *plat_ctx_new(void (*fn)(void), size_t stack) {
    plat_ctx_main();
    plat_ctx *c = calloc(1, sizeof *c); c->fiber = CreateFiber(stack, fiber_start, (void *)fn);
    if (!c->fiber) { fprintf(stderr, "CreateFiber failed\n"); exit(1); }
    return c;
}
void plat_ctx_switch(plat_ctx *from, plat_ctx *to) { (void)from; SwitchToFiber(to->fiber); }

void plat_sleep_us(uint64_t us) { Sleep((DWORD)((us + 999) / 1000)); }
int plat_ncpu(void) { SYSTEM_INFO si; GetSystemInfo(&si); return (int)si.dwNumberOfProcessors; }
int plat_realpath(const char *in, char *out, size_t n) {
    if (!_fullpath(out, in, n)) return -1;
    for (char *c = out; *c; c++) if (*c == '\\') *c = '/';
    size_t l = strlen(out); if (l > 3 && out[l - 1] == '/') out[l - 1] = 0;
    DWORD at = GetFileAttributesA(out); return at == INVALID_FILE_ATTRIBUTES ? -1 : 0;
}
int plat_mkdir(const char *path) { return _mkdir(path); }
void plat_console_init(void) {
    /* GUI-subsystem exe: when started from a terminal, print there; when double-clicked, log to viper_log.txt */
    if (AttachConsole(ATTACH_PARENT_PROCESS)) { freopen("CONOUT$", "w", stdout); freopen("CONOUT$", "w", stderr); }
    else freopen("viper_log.txt", "w", stderr);
    setvbuf(stderr, NULL, _IONBF, 0);
}

#else
/* ======================= Linux / POSIX ======================= */
#include <sys/mman.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>

void *plat_reserve_guest(void) {
    void *g = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (g == MAP_FAILED) { perror("mmap"); exit(1); }
    return g;
}
void plat_commit(void *p, size_t n) { (void)p; (void)n; }
void plat_decommit_zero(void *p, size_t n) { mmap(p, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0); }

struct plat_ctx { ucontext_t uc; };
static struct plat_ctx main_ctx;
plat_ctx *plat_ctx_main(void) { return &main_ctx; }
plat_ctx *plat_ctx_new(void (*fn)(void), size_t stack) {
    plat_ctx *c = calloc(1, sizeof *c);
    getcontext(&c->uc); c->uc.uc_stack.ss_sp = malloc(stack); c->uc.uc_stack.ss_size = stack; c->uc.uc_link = NULL;
    makecontext(&c->uc, fn, 0);
    return c;
}
void plat_ctx_switch(plat_ctx *from, plat_ctx *to) { swapcontext(&from->uc, &to->uc); }

void plat_sleep_us(uint64_t us) { usleep(us); }
int plat_ncpu(void) { return (int)sysconf(_SC_NPROCESSORS_ONLN); }
int plat_realpath(const char *in, char *out, size_t n) { char tmp[4096]; if (!realpath(in, tmp)) return -1; snprintf(out, n, "%s", tmp); return 0; }
int plat_mkdir(const char *path) { return mkdir(path, 0755); }
void plat_console_init(void) {}
#endif
