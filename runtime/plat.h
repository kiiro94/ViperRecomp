/* Host platform layer: everything that differs between Linux and Windows lives in plat.c, so the shims never include
 * <windows.h> (its macros collide with the Win32 API names the shims implement). */
#pragma once
#include <stddef.h>
#include <stdint.h>

void *plat_reserve_guest(void);                  /* 4 GB read/write window for guest memory (Windows: commit on first touch) */
void plat_commit(void *p, size_t n);              /* make sure [p, p+n) is backed before the OS writes into it (no-op on Linux) */
void plat_decommit_zero(void *p, size_t n);       /* give memory back as zero pages */

typedef struct plat_ctx plat_ctx;                 /* cooperative execution context (ucontext / fiber) */
plat_ctx *plat_ctx_main(void);                    /* the calling thread's context */
plat_ctx *plat_ctx_new(void (*fn)(void), size_t stack);
void plat_ctx_switch(plat_ctx *from, plat_ctx *to);

void plat_sleep_us(uint64_t us);
uint64_t plat_mono_us(void);
int plat_ncpu(void);
int plat_realpath(const char *in, char *out, size_t n);   /* absolute path with '/' separators; 0 on success */
int plat_mkdir(const char *path);
int plat_wildcard(const char *pat, const char *name);    /* Windows-style * ? match, case-insensitive; 1 = match */
void plat_console_init(void);                     /* Windows GUI build: attach to a parent console or log to a file */
