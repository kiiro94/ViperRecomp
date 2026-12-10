/* Runtime for lifted x86-32 code. Host is 64-bit; guest memory is a 4 GB window G. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <fenv.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

extern u8 *G;                         /* guest base (4 GB reservation) */
/* Guest memory is accessed through typed pointers. The game reads the same bytes as different types (a float stored
 * and read back as an int, a word inside a dword), so every access type but u32 may alias anything; u32 accesses
 * alias u32 data, which is the same type. That keeps the build correct with strict aliasing (-O2), which is much
 * faster than -fno-strict-aliasing: the compiler still knows a guest u32 store leaves the x87 stack untouched. */
typedef u16 __attribute__((may_alias)) a16;
typedef float __attribute__((may_alias)) af32;
typedef double __attribute__((may_alias)) af64;
typedef long double __attribute__((may_alias)) af80;
#define R8(a)  (*(u8 *)(G + (u32)(a)))
#define R16(a) (*(a16 *)(G + (u32)(a)))
#define R32(a) (*(u32 *)(G + (u32)(a)))
#define W8(a, v)  (*(u8 *)(G + (u32)(a)) = (u8)(v))
#define W16(a, v) (*(a16 *)(G + (u32)(a)) = (u16)(v))
#define W32(a, v) (*(u32 *)(G + (u32)(a)) = (u32)(v))

#define FS_BASE 0x7ffdf000u           /* guest address of the fake TEB */

/* CPU registers (global: they cross call boundaries). Flags are per-function locals. */
extern u32 eax, ecx, edx, ebx, esp, ebp, esi, edi;
extern int DF;
extern u32 RA;                        /* return address popped by the last `ret` (detects non-LIFO returns) */

/* ---- flag helpers: a,b,r are typed variables (u8/u16/u32) ---- */
#define MSB(x) (((x) >> (sizeof(x) * 8 - 1)) & 1)
#define ZSP(r) do { ZF = ((r) == 0); SF = MSB(r); PF = !__builtin_parity((u8)(r)); } while (0)
#define F_ADD(a, b, r) do { CF = ((r) < (a)); OF = MSB(((a) ^ (r)) & ((b) ^ (r))); ZSP(r); } while (0)
#define F_ADC(a, b, r, c) do { CF = (c) ? ((r) <= (a)) : ((r) < (a)); OF = MSB(((a) ^ (r)) & ((b) ^ (r))); ZSP(r); } while (0)
#define F_SUB(a, b, r) do { CF = ((a) < (b)); OF = MSB(((a) ^ (b)) & ((a) ^ (r))); ZSP(r); } while (0)
#define F_SBB(a, b, r, c) do { CF = (c) ? ((a) <= (b)) : ((a) < (b)); OF = MSB(((a) ^ (b)) & ((a) ^ (r))); ZSP(r); } while (0)
#define F_LOG(r) do { CF = 0; OF = 0; ZSP(r); } while (0)
#define F_INC(a, r) do { OF = ((r) == (1u << (sizeof(r) * 8 - 1))); ZSP(r); } while (0)
#define F_DEC(a, r) do { OF = ((a) == (1u << (sizeof(a) * 8 - 1))); ZSP(r); } while (0)

/* ---- control ---- */
typedef void (*gfn)(void);
struct gen_ent { u32 a; gfn f; };                /* a translated function (gen_tab.c, per game version) */
extern void dispatch(u32 target);      /* call a guest address (generated func or import stub) */
extern void fatal_unimpl(u32 addr, const char *what) __attribute__((noreturn));
#define UNIMPL(a, s) fatal_unimpl(a, s)

static inline void idiv32(s64 n, s32 d, u32 *q, u32 *r, u32 pc) {
    if (d == 0 || (n / d) > INT32_MAX || (n / d) < INT32_MIN) fatal_unimpl(pc, "idiv fault");
    *q = (u32)(s32)(n / d); *r = (u32)(s32)(n % d);
}
static inline void div32(u64 n, u32 d, u32 *q, u32 *r, u32 pc) {
    if (d == 0 || (n / d) > 0xffffffffull) fatal_unimpl(pc, "div fault");
    *q = (u32)(n / d); *r = (u32)(n % d);
}

/* ---- x87 ---- */
extern long double fst_[8];
extern int ftop;
extern u16 fcw, fsw;
extern u8 fvalid;                     /* bit per physical x87 register: 1 = holds a value (tag != empty) */
#define ST(i) (fst_[(ftop + (i)) & 7])
static inline void fpush(long double v) { ftop = (ftop - 1) & 7; ST(0) = v; fvalid |= 1 << ftop; }
static inline long double fpop(void) { long double v = ST(0); fvalid &= ~(1 << ftop); ftop = (ftop + 1) & 7; return v; }
/* precision control: 0=24-bit 2=53-bit 3=64-bit */
static inline long double fprc(long double v) {
    switch ((fcw >> 8) & 3) { case 0: return (float)v; case 2: return (double)v; default: return v; }
}
/* rounding to an integer per the control word. Values below 2^62 in magnitude (all the game converts) take an inline
 * path: the long double -> int64 conversion truncates exactly; floor/ceil adjust it, round-to-nearest-even uses
 * nearbyintl only for exact halves. truncl & co. were library calls on every float-to-int conversion (MSVC's _ftol). */
static inline long double fround_int(long double v) {
    if (__builtin_expect(fabsl(v) < 0x1p62L, 1)) {
        long long i = (long long)v; long double t = (long double)i;
        switch ((fcw >> 10) & 3) {
        case 3: return t == 0 ? copysignl(0.0L, v) : t;
        case 1: if (t > v) t -= 1; return t == 0 ? copysignl(0.0L, v) : t;
        case 2: if (t < v) t += 1; return t == 0 ? copysignl(0.0L, v) : t;
        default: { long double f = v - t;
            if (f > 0.5L) t += 1; else if (f < -0.5L) t -= 1; else if (f == 0.5L || f == -0.5L) return nearbyintl(v);
            return t == 0 ? copysignl(0.0L, v) : t; }
        }
    }
    switch ((fcw >> 10) & 3) { case 0: return nearbyintl(v); case 1: return floorl(v); case 2: return ceill(v); default: return truncl(v); }
}
static inline void fcom_(long double a, long double b) {
    fsw &= ~0x4500;
    if (isnan(a) || isnan(b)) fsw |= 0x4500; else if (a < b) fsw |= 0x0100; else if (a == b) fsw |= 0x4000;
}
static inline u16 fsw_get(void) { return (fsw & ~0x3800) | (ftop << 11); }
static inline long double fscale_(long double a, long double b) { return ldexpl(a, (int)truncl(b)); }
static inline void fxam_(void) {
    long double v = ST(0); fsw &= ~0x4700;
    if (signbit(v)) fsw |= 0x0200;
    if (!((fvalid >> ftop) & 1)) { fsw |= 0x4100; return; }
    switch (fpclassify(v)) {
        case FP_NAN: fsw |= 0x0100; break;
        case FP_INFINITE: fsw |= 0x0500; break;
        case FP_ZERO: fsw |= 0x4000; break;
        case FP_SUBNORMAL: fsw |= 0x4400; break;
        default: fsw |= 0x0400;
    }
}

#ifdef RT_TRACE
extern void rt_trace(u32 a);
#define TR(a) rt_trace(a)
#else
#define TR(a) ((void)0)
#endif

extern int rt_call(u32 fn);
extern const char *rt_err; extern u32 rt_err_addr;

void rt_hook(u32 guest_fn, void (*pre)(void), void (*post)(void));   /* only for functions reached via dispatch() */
