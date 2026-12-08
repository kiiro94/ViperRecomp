/* Host-side implementations of imported Win32/DirectX APIs (stdcall, args on guest stack). */
#pragma once
#include "rt.h"

#define IMPORT_BASE 0xF0000000u
#define IMPORT_MAX  3000
#define GS(p) ((char *)(G + (u32)(p)))                  /* guest pointer -> host char* */
#define A(i)  R32(esp + 4 + 4 * (i))                    /* i-th stdcall argument inside a shim */

/* Register a shim. Compact definition: SHIM(Name, nargs) { ... return value; } */
typedef u32 (*shim_fn)(void);
void shim_register(const char *name, int nargs, shim_fn fn);
#define SHIM(name, n) \
    static u32 sh_##name(void); \
    __attribute__((constructor)) static void reg_##name(void) { shim_register(#name, n, sh_##name); } \
    static u32 sh_##name(void)
#define STUB(name, n, val) SHIM(name, n) { return (val); }

extern u32 last_error;
extern int trace_imports;

/* guest heap */
u32 gh_alloc(u32 size, int zero);
void gh_free(u32 p);
u32 gh_size(u32 p);
u32 gh_realloc(u32 p, u32 size, int zero);

/* call a guest function (cdecl/stdcall: callee pops args) from host code; preserves guest registers */
u32 guest_call(u32 fn, int nargs, ...);

/* path mapping */
extern char game_root[1024];
int host_path(const char *win, char *out, size_t n);
void win_set_cwd(const char *host);

/* implemented in other shim files */
void shim_init_registry(const char *regfile);

u32 import_register_dynamic(const char *name, int nargs, u32 (*cfn)(void *), void *ctx);
