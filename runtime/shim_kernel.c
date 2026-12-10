/* KERNEL32 / WINMM / ADVAPI32 / ole32 / misc shims. */
#define _GNU_SOURCE
#include "shim.h"
#include "ver.h"
#include <time.h>
#include <strings.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include "plat.h"
#ifdef _WIN32
#define localtime_r(t, r) (localtime_s((r), (t)) ? NULL : (r))
#define gmtime_r(t, r) (gmtime_s((r), (t)) ? NULL : (r))
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>

extern int gthread_current(void);
char game_root[1024] = ".";
static char vcwd[1024];                         /* host path of the guest's current directory */
static struct timespec t0;

void win_set_cwd(const char *host) { snprintf(vcwd, sizeof vcwd, "%s", host); }

/* ---- path mapping: Windows path -> host path, case-insensitive per component ---- */
int host_path(const char *win, char *out, size_t n) {
    char tmp[1024]; size_t k = 0;
    const char *p = win;
    int absolute = 0;
    if (((p[0] | 0x20) >= 'a' && (p[0] | 0x20) <= 'z') && p[1] == ':') { p += 2; absolute = 1; }
    if (*p == '\\' || *p == '/') absolute = 1;
    for (; *p && k < sizeof tmp - 1; p++) tmp[k++] = (*p == '\\') ? '/' : *p;
    tmp[k] = 0;
    char cur[1024];
    snprintf(cur, sizeof cur, "%s", absolute ? game_root : vcwd);
    int skip_viper = absolute;                       /* virtual install dir C:\\Viper\\ == the game directory */
    char *save = NULL;
    for (char *tok = strtok_r(tmp, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        if (!strcmp(tok, ".") || !*tok) continue;
        if (skip_viper) { skip_viper = 0; if (!strcasecmp(tok, "Viper")) continue; }
        if (!strcmp(tok, "..")) { char *s = strrchr(cur, '/'); if (s && s != cur) *s = 0; continue; }
        char cand[2048];
        snprintf(cand, sizeof cand, "%s/%s", cur, tok);
        struct stat st;
        if (stat(cand, &st) != 0) {                      /* try case-insensitive match */
            DIR *d = opendir(cur);
            if (d) {
                struct dirent *e;
                while ((e = readdir(d))) if (!strcasecmp(e->d_name, tok)) { snprintf(cand, sizeof cand, "%s/%s", cur, e->d_name); break; }
                closedir(d);
            }
        }
        snprintf(cur, sizeof cur, "%s", cand);
    }
    snprintf(out, n, "%s", cur);
    return 0;
}

/* ---- handles ---- */
enum { H_NONE, H_FILE, H_FIND, H_EVENT, H_THREAD, H_MISC, H_MAPPING };
struct handle { int kind; int fd; DIR *dir; char pat[260]; char dirpath[1024]; u32 val; u64 msize; u32 mprot; };
static struct handle handles[1024];
static u32 h_new(int kind) {
    for (int i = 4; i < 1024; i++) if (handles[i].kind == H_NONE) { memset(&handles[i], 0, sizeof handles[i]); handles[i].kind = kind; handles[i].fd = -1; return 0x100 + i * 4; }
    return 0xffffffff;
}
static struct handle *h_get(u32 h) { u32 i = (h - 0x100) / 4; return (h >= 0x100 && i < 1024 && handles[i].kind) ? &handles[i] : NULL; }

/* ---- process / module ---- */
SHIM(GetVersion, 0) { return 0xC0000A04u; }                     /* Win98 4.10 */
SHIM(GetModuleHandleA, 1) { return A(0) ? 0 : 0x400000; }
SHIM(GetModuleFileNameA, 3) { const char *s = "C:\\Viper\\Data\\race.bin"; u32 n = strlen(s); if (n >= A(2)) n = A(2) - 1; memcpy(GS(A(1)), s, n); GS(A(1))[n] = 0; return n; }
SHIM(GetCommandLineA, 0) { static u32 p; if (!p) { p = gh_alloc(64, 1); strcpy(GS(p), "race.bin"); } return p; }
SHIM(GetStartupInfoA, 1) { memset(GS(A(0)), 0, 68); W32(A(0), 68); return 0; }
SHIM(ExitProcess, 1) { fflush(NULL); fprintf(stderr, "[ExitProcess %u]\n", A(0)); exit(A(0)); }
SHIM(GetCurrentProcess, 0) { return 0xffffffff; }
SHIM(GetCurrentThread, 0) { return 0xfffffffe; }
SHIM(GetCurrentThreadId, 0) { return 1 + gthread_current(); }
STUB(GetExitCodeProcess, 2, 0)
SHIM(GetLastError, 0) { return last_error; }
SHIM(SetUnhandledExceptionFilter, 1) { return 0; }
STUB(UnhandledExceptionFilter, 1, 0)
SHIM(RaiseException, 4) { fprintf(stderr, "RaiseException(%x)\n", A(0)); exit(73); }
SHIM(RtlUnwind, 4) { fprintf(stderr, "RtlUnwind\n"); exit(73); }
SHIM(GetSystemInfo, 1) {
    u32 p = A(0); memset(GS(p), 0, 36);
    W32(p + 4, 4096); W32(p + 8, 0x10000); W32(p + 12, 0x7ffeffff); W32(p + 20, 1); W32(p + 24, 586); W32(p + 28, 0x10000);
    return 0;
}
SHIM(LoadLibraryA, 1) {
    const char *n = GS(A(0));
    if (!strcasecmp(n, "KERNEL32") || !strcasecmp(n, "KERNEL32.DLL")) return 0x7c800000;
    if (!strcasecmp(n, "USER32") || !strcasecmp(n, "USER32.DLL")) return 0x7e410000;
    fprintf(stderr, "[LoadLibraryA %s -> fail]\n", n); last_error = 126; return 0;
}
extern u32 shim_stub_for(const char *name);
SHIM(GetProcAddress, 2) {
    if (A(1) <= 0xffff) return 0;
    u32 r = shim_stub_for(GS(A(1)));
    if (trace_imports) fprintf(stderr, "[GetProcAddress %s -> %x]\n", GS(A(1)), r);
    return r;
}

/* ---- memory ---- */
SHIM(HeapCreate, 3) { static u32 n = 0x00500000; n += 0x10000; return n; }
STUB(HeapDestroy, 1, 1)
SHIM(HeapAlloc, 3) { return gh_alloc(A(2), A(1) & 8); }
SHIM(HeapFree, 3) { gh_free(A(2)); return 1; }
SHIM(HeapReAlloc, 4) { return gh_realloc(A(2), A(3), A(1) & 8); }
SHIM(HeapSize, 3) { return gh_size(A(2)); }
STUB(HeapValidate, 3, 1)
SHIM(GlobalAlloc, 2) { return gh_alloc(A(1), A(0) & 0x40); }
STUB(GlobalLock, 1, A(0))
STUB(GlobalUnlock, 1, 0)

/* ---- sync / threads (single-threaded: nothing runs concurrently) ---- */
STUB(InitializeCriticalSection, 1, 0)
extern void cs_enter(u32), cs_leave(u32);
SHIM(EnterCriticalSection, 1) { cs_enter(A(0)); return 0; }
SHIM(LeaveCriticalSection, 1) { cs_leave(A(0)); return 0; }
STUB(DeleteCriticalSection, 1, 0)
/* named kernel objects: second creator gets ERROR_ALREADY_EXISTS (single-instance lock, launcher "canary") */
static struct { char name[128]; u32 h; } named[32]; static int nnamed;
static u32 create_named(u32 name_ptr) {
    if (name_ptr) {
        const char *n = GS(name_ptr);
        for (int i = 0; i < nnamed; i++) if (!strcmp(named[i].name, n)) { last_error = 183; return named[i].h; }
    }
    u32 h = h_new(H_EVENT);
    if (name_ptr && nnamed < 32) { snprintf(named[nnamed].name, 128, "%s", GS(name_ptr)); named[nnamed++].h = h; }
    last_error = 0;
    return h;
}
void shim_precreate_named(const char *n) { if (nnamed < 32) { snprintf(named[nnamed].name, 128, "%s", n); named[nnamed++].h = h_new(H_EVENT); } }
extern u32 event_create(void), gwait(u32, u32), gthread_create(u32, u32, int), gthread_exit_code(u32);
extern int gthread_resume(u32), gthread_current(void); extern void event_pulse(u32), gsleep(u32), gthread_exit(u32), gyield(void);
SHIM(CreateEventA, 4) { u32 n = A(3) ? create_named(A(3)) : 0; (void)n; last_error = 0; return event_create(); }
SHIM(CreateSemaphoreA, 4) { return create_named(A(3)); }
SHIM(PulseEvent, 1) { event_pulse(A(0)); return 1; }
SHIM(WaitForSingleObject, 2) { return gwait(A(0), A(1)); }
SHIM(CreateThread, 6) {
    u32 h = gthread_create(A(2), A(3), (A(4) & 4) != 0);
    if (A(5)) W32(A(5), (h - 0x8000) / 4 + 1);     /* thread id == GetCurrentThreadId() of that thread */
    if (trace_imports) fprintf(stderr, "[CreateThread start=%x param=%x -> handle %x]\n", A(2), A(3), h);
    return h;
}
SHIM(ResumeThread, 1) { return gthread_resume(A(0)); }
STUB(SuspendThread, 1, 0)
STUB(SetThreadPriority, 2, 1)
SHIM(ExitThread, 1) { gthread_exit(A(0)); return 0; }
SHIM(GetExitCodeThread, 2) { if (A(1)) W32(A(1), gthread_exit_code(A(0))); return 1; }


/* ---- time ---- */
static void timeinit(void) { if (!t0.tv_sec) clock_gettime(CLOCK_MONOTONIC, &t0); }
static u64 now_us(void) { timeinit(); struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)(t.tv_sec - t0.tv_sec) * 1000000 + (t.tv_nsec - t0.tv_nsec) / 1000 + 1000; }
SHIM(QueryPerformanceFrequency, 1) { W32(A(0), 1000000); W32(A(0) + 4, 0); return 1; }
SHIM(QueryPerformanceCounter, 1) { u64 t = now_us(); W32(A(0), (u32)t); W32(A(0) + 4, (u32)(t >> 32)); return 1; }
SHIM(timeGetTime, 0) { return (u32)(now_us() / 1000); }
STUB(timeKillEvent, 1, 0)
/* The game's 16 ms tick (thread loop 0x414c30 running 0x4166d0) paces the frames: with Frame rate SYNC or MAX it
 * does not sleep; the frames are then paced by the present (vsync) or not at all. */
#define TICK_LOOP_RET V->tick_loop_ret
#define TICK_FN V->tick_fn
SHIM(Sleep, 1) {
    extern int gfx_fps_mode(void);
    if (A(0) && gfx_fps_mode() && R32(esp + 8) == TICK_LOOP_RET && R32(esp + 0x24) == TICK_FN) { gyield(); return 0; }
    if (A(0)) gsleep(A(0)); else gyield();
    return 0;
}
SHIM(GetLocalTime, 1) {
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
    u32 p = A(0); W16(p, tm.tm_year + 1900); W16(p + 2, tm.tm_mon + 1); W16(p + 4, tm.tm_wday); W16(p + 6, tm.tm_mday);
    W16(p + 8, tm.tm_hour); W16(p + 10, tm.tm_min); W16(p + 12, tm.tm_sec); W16(p + 14, 0);
    return 0;
}

/* ---- environment / locale / strings (CRT startup) ---- */
SHIM(GetEnvironmentStrings, 0) { static u32 p; if (!p) { p = gh_alloc(16, 1); } return p; }
SHIM(GetEnvironmentStringsW, 0) { static u32 p; if (!p) { p = gh_alloc(16, 1); } return p; }
STUB(FreeEnvironmentStringsA, 1, 1)
STUB(FreeEnvironmentStringsW, 1, 1)
STUB(SetEnvironmentVariableA, 2, 1)
SHIM(GetCPInfo, 2) { u32 p = A(1); memset(GS(p), 0, 18); W32(p, 1); W8(p + 4, '?'); return 1; }
STUB(GetACP, 0, 1252)
STUB(GetOEMCP, 0, 437)
STUB(SetHandleCount, 1, A(0))
SHIM(GetFileType, 1) { return (A(0) >= 1 && A(0) <= 3) ? 2 : 1; }
SHIM(GetStdHandle, 1) { return (u32)(-(s32)A(0)) - 9; }       /* -10,-11,-12 -> 1,2,3 */
STUB(SetStdHandle, 2, 1)
static const char *locale_value(u32 t) {          /* en-US (LCID 0x409) */
    switch (t) {
    case 0x01: return "0409"; case 0x02: return "English (United States)"; case 0x03: return "ENU"; case 0x05: return "1";
    case 0x06: return "United States"; case 0x07: return "USA"; case 0x0B: return "437"; case 0x0C: return ","; case 0x0D: return "1";
    case 0x0E: return "."; case 0x0F: return ","; case 0x10: return "3;0"; case 0x11: return "2"; case 0x12: return "1";
    case 0x14: return "$"; case 0x15: return "USD"; case 0x16: return "."; case 0x17: return ","; case 0x18: return "3;0";
    case 0x19: return "2"; case 0x1A: return "2"; case 0x1B: return "0"; case 0x1C: return "0"; case 0x1D: return "/"; case 0x1E: return ":";
    case 0x1F: return "M/d/yyyy"; case 0x20: return "dddd, MMMM dd, yyyy"; case 0x21: return "0"; case 0x22: return "0"; case 0x23: return "0";
    case 0x24: return "0"; case 0x25: return "0"; case 0x26: return "0"; case 0x28: return "AM"; case 0x29: return "PM";
    case 0x50: return ""; case 0x51: return "-"; case 0x1001: return "English"; case 0x1002: return "United States";
    case 0x1004: return "1252"; case 0x1009: return "10000"; case 0x100C: return "1"; case 0x1003: return "1";
    }
    return NULL;
}
SHIM(GetLocaleInfoA, 4) {                         /* (lcid, lctype, buf, cch) */
    const char *v = locale_value(A(1) & 0x0fffffff);
    if (!v) { if (trace_imports) fprintf(stderr, "[GetLocaleInfoA: unknown type %x]\n", A(1)); last_error = 1004; return 0; }   /* ERROR_INVALID_FLAGS */
    u32 n = strlen(v) + 1;
    if (!A(3)) return n;
    if (A(3) < n) { last_error = 122; return 0; }
    memcpy(G + A(2), v, n); return n;
}
/* Copy a result string to (buf, cch) the Win32 way: cch 0 asks for the size (with the terminator). */
static u32 put_result(const char *v, u32 buf, u32 cch) {
    u32 n = strlen(v) + 1;
    if (!cch) return n;
    if (cch < n) { last_error = 122; return 0; }                /* ERROR_INSUFFICIENT_BUFFER */
    memcpy(G + buf, v, n); return n;
}
static const char *gstr(u32 p, char *tmp, size_t n) {           /* guest C string, bounded */
    if (!p) return NULL;
    size_t i = 0; for (; i + 1 < n && R8(p + i); i++) tmp[i] = R8(p + i);
    tmp[i] = 0; return tmp;
}
/* GetCurrencyFormatA(lcid, flags, value, CURRENCYFMTA *fmt or NULL, buf, cch): value is a plain number string
 * ("-1234.5"); en-US defaults: 2 decimals, groups of 3, "." / ",", "$1.00", "($1.00)". The game shows its money
 * (career funds, upgrade prices) with it. */
SHIM(GetCurrencyFormatA, 6) {
    char vbuf[96], dsep_b[8], tsep_b[8], sym_b[16];
    const char *v = gstr(A(2), vbuf, sizeof vbuf);
    if (!v) { last_error = 87; return 0; }
    u32 ndig = 2, lead = 1, group = 3, neg = 0, pos = 0;
    const char *dsep = ".", *tsep = ",", *sym = "$";
    if (A(3)) {
        u32 f = A(3);
        ndig = R32(f); lead = R32(f + 4); group = R32(f + 8);
        dsep = gstr(R32(f + 12), dsep_b, sizeof dsep_b); tsep = gstr(R32(f + 16), tsep_b, sizeof tsep_b);
        neg = R32(f + 20); pos = R32(f + 24); sym = gstr(R32(f + 28), sym_b, sizeof sym_b);
        if (!dsep) dsep = "."; if (!tsep) tsep = ","; if (!sym) sym = "";
        if (ndig > 9) ndig = 9;
    }
    /* parse: [-]digits[.digits] */
    int minus = 0; const char *q = v;
    while (*q == ' ') q++;
    if (*q == '-') { minus = 1; q++; }
    char ip[64] = "", fp[32] = ""; size_t ni = 0, nf = 0;
    for (; *q >= '0' && *q <= '9' && ni + 1 < sizeof ip; q++) ip[ni++] = *q;
    if (*q == '.') for (q++; *q >= '0' && *q <= '9' && nf + 1 < sizeof fp; q++) fp[nf++] = *q;
    if (*q && *q != ' ') { last_error = 87; return 0; }          /* ERROR_INVALID_PARAMETER */
    ip[ni] = 0; fp[nf] = 0;
    /* round to ndig decimals (half up), carrying into the integer part */
    char digits[100]; size_t nd = 0;
    for (size_t i = 0; i < ni; i++) digits[nd++] = ip[i];
    for (u32 i = 0; i < ndig; i++) digits[nd++] = i < nf ? fp[i] : '0';
    if (nf > ndig && fp[ndig] >= '5') {
        long k = (long)nd - 1;
        while (k >= 0 && digits[k] == '9') digits[k--] = '0';
        if (k >= 0) digits[k]++;
        else { memmove(digits + 1, digits, nd); digits[0] = '1'; nd++; ni++; }
    }
    size_t intlen = nd - ndig;
    /* strip leading zeros of the integer part */
    size_t st = 0; while (st + 1 < intlen && digits[st] == '0') st++;
    char num[160]; size_t o = 0;
    if (intlen - st == 1 && digits[st] == '0' && !lead && ndig) { /* ".50" */ }
    else if (intlen == 0) num[o++] = '0';
    else for (size_t i = st; i < intlen; i++) {
        num[o++] = digits[i];
        size_t left = intlen - 1 - i;
        if (group && left && left % group == 0) for (const char *t = tsep; *t && o < sizeof num - 8; t++) num[o++] = *t;
    }
    if (ndig) { for (const char *t = dsep; *t; t++) num[o++] = *t; for (size_t i = intlen; i < nd; i++) num[o++] = digits[i]; }
    num[o] = 0;
    int zero = 1; for (size_t i = 0; i < nd; i++) if (digits[i] != '0') zero = 0;
    if (zero) minus = 0;
    char out[200];
    if (!minus) {
        static const char *pf[] = { "%s%s", "%2$s%1$s", "%s %s", "%2$s %1$s" };
        snprintf(out, sizeof out, pf[pos & 3], sym, num);
    } else {
        static const char *nf_[] = { "(%s%s)", "-%s%s", "%s-%s", "%s%s-", "(%2$s%1$s)", "-%2$s%1$s", "%2$s-%1$s", "%2$s%1$s-",
                                     "-%2$s %1$s", "-%s %s", "%2$s %1$s-", "%s %s-", "%s -%s", "%2$s- %1$s", "(%s %s)", "(%2$s %1$s)" };
        snprintf(out, sizeof out, nf_[neg & 15], sym, num);
    }
    return put_result(out, A(4), A(5));
}
/* GetDateFormatA(lcid, flags, SYSTEMTIME *date or NULL = today, picture or NULL, buf, cch): en-US pictures
 * (short "M/d/yyyy", DATE_LONGDATE "dddd, MMMM dd, yyyy"), d dd ddd dddd M MM MMM MMMM y yy yyyy and 'quoted text'. */
SHIM(GetDateFormatA, 6) {
    static const char *mon[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September",
                                 "October", "November", "December" };
    static const char *wd[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    int y, m, d, w;
    if (A(2)) { u32 t = A(2); y = R16(t); m = R16(t + 2); w = R16(t + 4); d = R16(t + 6); }
    else { time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm); y = tm.tm_year + 1900; m = tm.tm_mon + 1; d = tm.tm_mday; w = tm.tm_wday; }
    if (m < 1 || m > 12 || d < 1 || d > 31 || y < 1601) { last_error = 87; return 0; }
    if (A(2)) {                                   /* weekday from the date (Sakamoto), as Windows ignores wDayOfWeek */
        static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
        int yy = y - (m < 3); w = (yy + yy / 4 - yy / 100 + yy / 400 + t[m - 1] + d) % 7;
    }
    char pbuf[96]; const char *pic = gstr(A(3), pbuf, sizeof pbuf);
    if (!pic) pic = (A(1) & 2) ? "dddd, MMMM dd, yyyy" : "M/d/yyyy";
    char out[160]; size_t o = 0;
    for (const char *c = pic; *c && o < sizeof out - 24; ) {
        if (*c == '\'') { for (c++; *c && *c != '\''; c++) out[o++] = *c; if (*c) c++; continue; }
        if (*c == 'd' || *c == 'M' || *c == 'y') {
            char ch = *c; int n = 0; while (*c == ch) { c++; n++; }
            if (ch == 'd') o += n == 1 ? sprintf(out + o, "%d", d) : n == 2 ? sprintf(out + o, "%02d", d)
                              : n == 3 ? sprintf(out + o, "%.3s", wd[w]) : sprintf(out + o, "%s", wd[w]);
            else if (ch == 'M') o += n == 1 ? sprintf(out + o, "%d", m) : n == 2 ? sprintf(out + o, "%02d", m)
                              : n == 3 ? sprintf(out + o, "%.3s", mon[m - 1]) : sprintf(out + o, "%s", mon[m - 1]);
            else o += n <= 2 ? sprintf(out + o, n == 1 ? "%d" : "%02d", y % 100) : sprintf(out + o, "%d", y);
            continue;
        }
        out[o++] = *c++;
    }
    out[o] = 0;
    return put_result(out, A(4), A(5));
}
SHIM(GetStringTypeA, 5) {   /* (locale, type, src, cch, out) */
    u32 src = A(2); s32 n = A(3); u32 out = A(4);
    if (n < 0) n = strlen(GS(src)) + 1;
    for (s32 i = 0; i < n; i++) {
        u8 c = R8(src + i); u16 t = 0;
        if (c >= 'A' && c <= 'Z') t |= 0x101; if (c >= 'a' && c <= 'z') t |= 0x102;
        if (c >= '0' && c <= '9') t |= 0x4; if (c == ' ' || (c >= 9 && c <= 13)) t |= 0x8;
        if (c < 32 || c == 127) t |= 0x20; if ((c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126)) t |= 0x10;
        if ((c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f')) t |= 0x80;
        if (c == ' ') t |= 0x40;
        W16(out + 2 * i, t);
    }
    return 1;
}
SHIM(GetStringTypeW, 4) {   /* (type, src, cch, out) */
    u32 src = A(1); s32 n = A(2); u32 out = A(3);
    if (n < 0) { n = 0; while (R16(src + 2 * n)) n++; n++; }
    for (s32 i = 0; i < n; i++) {
        u16 c = R16(src + 2 * i), t = 0;
        if (c >= 'A' && c <= 'Z') t |= 0x101; if (c >= 'a' && c <= 'z') t |= 0x102;
        if (c >= '0' && c <= '9') t |= 0x4; if (c == ' ' || (c >= 9 && c <= 13)) t |= 0x8;
        if (c < 32 || c == 127) t |= 0x20; if (c < 128 && ((c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126))) t |= 0x10;
        W16(out + 2 * i, t);
    }
    return 1;
}
SHIM(LCMapStringA, 6) {     /* (locale, flags, src, cchsrc, dst, cchdst) */
    u32 fl = A(1), src = A(2); s32 n = A(3); u32 dst = A(4), nd = A(5);
    if (n < 0) n = strlen(GS(src)) + 1;
    if (!nd) return n;
    if ((u32)n > nd) return 0;
    for (s32 i = 0; i < n; i++) { u8 c = R8(src + i); if ((fl & 0x200) && c >= 'a' && c <= 'z') c -= 32; if ((fl & 0x100) && c >= 'A' && c <= 'Z') c += 32; W8(dst + i, c); }
    return n;
}
SHIM(LCMapStringW, 6) {
    u32 fl = A(1), src = A(2); s32 n = A(3); u32 dst = A(4), nd = A(5);
    if (n < 0) { n = 0; while (R16(src + 2 * n)) n++; n++; }
    if (!nd) return n;
    if ((u32)n > nd) return 0;
    for (s32 i = 0; i < n; i++) { u16 c = R16(src + 2 * i); if ((fl & 0x200) && c >= 'a' && c <= 'z') c -= 32; if ((fl & 0x100) && c >= 'A' && c <= 'Z') c += 32; W16(dst + 2 * i, c); }
    return n;
}
SHIM(MultiByteToWideChar, 6) {   /* (cp, flags, src, cchsrc, dst, cchdst) */
    u32 src = A(2); s32 n = A(3); u32 dst = A(4), nd = A(5);
    if (n < 0) n = strlen(GS(src)) + 1;
    if (!nd) return n;
    if ((u32)n > nd) { last_error = 122; return 0; }
    for (s32 i = 0; i < n; i++) W16(dst + 2 * i, R8(src + i));
    return n;
}
SHIM(WideCharToMultiByte, 8) {   /* (cp, flags, src, cchsrc, dst, cchdst, defchar, used) */
    u32 src = A(2); s32 n = A(3); u32 dst = A(4), nd = A(5);
    if (n < 0) { n = 0; while (R16(src + 2 * n)) n++; n++; }
    if (!nd) return n;
    if ((u32)n > nd) { last_error = 122; return 0; }
    for (s32 i = 0; i < n; i++) { u16 c = R16(src + 2 * i); W8(dst + i, c < 256 ? c : '?'); }
    if (A(7)) W32(A(7), 0);
    return n;
}

/* ---- files ---- */
int shim_create_dirs;                   /* CreateFileA creating a file makes its missing folder (paintkit.c) */
static void set_errno_error(void) { last_error = errno == ENOENT ? 2 : errno == EEXIST ? 80 : errno == EACCES ? 5 : 3; }
SHIM(CreateFileA, 7) {
    char hp[2048]; const char *name = GS(A(0));
    host_path(name, hp, sizeof hp);
    u32 access = A(1), disp = A(4);
    int flags = (access & 0x40000000) ? ((access & 0x80000000) ? O_RDWR : O_WRONLY) : O_RDONLY;
    switch (disp) { case 1: flags |= O_CREAT | O_EXCL; break; case 2: flags |= O_CREAT | O_TRUNC; break; case 4: flags |= O_CREAT; break; case 5: flags |= O_TRUNC; break; }
    int fd = open(hp, flags | O_BINARY, 0644);
    if (fd < 0 && errno == ENOENT && shim_create_dirs && (flags & O_CREAT)) {    /* paintkit.c: Export's folder */
        char dir[2048]; snprintf(dir, sizeof dir, "%s", hp);
        char *sl = strrchr(dir, '/'); if (!sl) sl = strrchr(dir, '\\');
        if (sl) { *sl = 0; plat_mkdir(dir); fd = open(hp, flags | O_BINARY, 0644); }
    }
    if (trace_imports || fd < 0) fprintf(stderr, "[CreateFileA \"%s\" -> %s %s]\n", name, hp, fd < 0 ? strerror(errno) : "ok");
    if (fd < 0) { set_errno_error(); return 0xffffffff; }
    u32 h = h_new(H_FILE); h_get(h)->fd = fd;
    last_error = 0;
    return h;
}
SHIM(CloseHandle, 1) {
    struct handle *h = h_get(A(0));
    if (h) { if (h->fd >= 0) close(h->fd); if (h->dir) closedir(h->dir); h->kind = H_NONE; }
    { extern void event_free(u32); event_free(A(0)); }   /* events were never freed: one per race, 63 at most */
    return 1;
}
SHIM(ReadFile, 5) {
    u32 hv = A(0);
    if (hv == 1) { if (A(3)) W32(A(3), 0); return 1; }
    struct handle *h = h_get(hv);
    if (!h || h->fd < 0) { last_error = 6; return 0; }
    plat_commit(G + A(1), A(2));                  /* Windows: the kernel can't commit guest pages on demand */
    ssize_t n = read(h->fd, G + A(1), A(2));
    if (n < 0) { set_errno_error(); return 0; }
    if (A(3)) W32(A(3), n);
    return 1;
}
SHIM(WriteFile, 5) {
    u32 hv = A(0);
    if (hv == 2 || hv == 3) { fwrite(G + A(1), 1, A(2), stderr); if (A(3)) W32(A(3), A(2)); return 1; }
    struct handle *h = h_get(hv);
    if (!h || h->fd < 0) { last_error = 6; return 0; }
    plat_commit(G + A(1), A(2));
    ssize_t n = write(h->fd, G + A(1), A(2));
    if (n < 0) { set_errno_error(); return 0; }
    if (A(3)) W32(A(3), n);
    return 1;
}
SHIM(SetFilePointer, 4) {
    struct handle *h = h_get(A(0));
    if (!h || h->fd < 0) { last_error = 6; return 0xffffffff; }
    off_t r = lseek(h->fd, (s32)A(1), A(3) == 0 ? SEEK_SET : A(3) == 1 ? SEEK_CUR : SEEK_END);
    return (u32)r;
}
SHIM(GetFileSize, 2) {
    struct handle *h = h_get(A(0)); struct stat st;
    if (!h || h->fd < 0 || fstat(h->fd, &st)) return 0xffffffff;
    if (A(1)) W32(A(1), (u32)((u64)st.st_size >> 32));
    return (u32)st.st_size;
}
SHIM(FlushFileBuffers, 1) { return 1; }
SHIM(DuplicateHandle, 7) {      /* (srcproc, src, dstproc, *dst, access, inherit, options) -- also the "flush via dup+close" idiom */
    struct handle *h = h_get(A(1));
    if (h && h->kind == H_FILE) { u32 n = h_new(H_FILE); h_get(n)->fd = dup(h->fd); if (A(3)) W32(A(3), n); return 1; }
    if (A(3)) W32(A(3), A(1));
    return 1;
}
SHIM(DeleteFileA, 1) { char hp[2048]; host_path(GS(A(0)), hp, sizeof hp); if (unlink(hp)) { set_errno_error(); return 0; } return 1; }
SHIM(CreateDirectoryA, 2) { char hp[2048]; host_path(GS(A(0)), hp, sizeof hp); if (plat_mkdir(hp)) { set_errno_error(); return 0; } return 1; }
SHIM(SetFileAttributesA, 2) { return 1; }
SHIM(CopyFileA, 3) {
    char a[2048], b[2048]; host_path(GS(A(0)), a, sizeof a); host_path(GS(A(1)), b, sizeof b);
    FILE *i = fopen(a, "rb"); if (!i) { last_error = 2; return 0; }
    if (A(2) && access(b, F_OK) == 0) { fclose(i); last_error = 80; return 0; }
    FILE *o = fopen(b, "wb"); if (!o) { fclose(i); last_error = 5; return 0; }
    char buf[8192]; size_t n; while ((n = fread(buf, 1, sizeof buf, i)) > 0) fwrite(buf, 1, n, o);
    fclose(i); fclose(o); return 1;
}
SHIM(GetDriveTypeA, 1) { return 3; }
SHIM(GetTempFileNameA, 4) { snprintf(GS(A(3)), 260, "C:\\TEMP\\%s%x.tmp", GS(A(1)), A(2) ? A(2) : 1); return 1; }
SHIM(GetFullPathNameA, 4) {
    const char *in = GS(A(0)); char tmp[600];
    if (in[1] == ':') snprintf(tmp, sizeof tmp, "%s", in); else snprintf(tmp, sizeof tmp, "C:\\Viper\\Data\\%s", in);
    u32 n = strlen(tmp); if (n >= A(1)) return n + 1;
    memcpy(GS(A(2)), tmp, n + 1);
    if (A(3)) { char *s = strrchr(GS(A(2)), '\\'); W32(A(3), s ? A(2) + (s + 1 - GS(A(2))) : 0); }
    return n;
}
SHIM(SetCurrentDirectoryA, 1) { char hp[2048]; host_path(GS(A(0)), hp, sizeof hp); struct stat st; if (stat(hp, &st) || !S_ISDIR(st.st_mode)) { last_error = 3; return 0; } win_set_cwd(hp); return 1; }
SHIM(GetCurrentDirectoryA, 2) { const char *s = "C:\\Viper\\Data"; u32 n = strlen(s); if (n >= A(0)) return n + 1; strcpy(GS(A(1)), s); return n; }

static void fill_find(u32 p, const char *dir, const char *name) {
    char full[2048]; struct stat st; snprintf(full, sizeof full, "%s/%s", dir, name);
    memset(GS(p), 0, 320);
    if (stat(full, &st) == 0) {
        W32(p, S_ISDIR(st.st_mode) ? 0x10 : 0x80);
        W32(p + 32, (u32)((u64)st.st_size >> 32)); W32(p + 36, (u32)st.st_size);
    }
    strncpy(GS(p + 44), name, 259);
}
static int find_next(struct handle *h, u32 out) {
    struct dirent *e;
    while ((e = readdir(h->dir))) {
        if (plat_wildcard(h->pat, e->d_name)) { fill_find(out, h->dirpath, e->d_name); return 1; }
    }
    return 0;
}
SHIM(FindFirstFileA, 2) {
    char w[600]; snprintf(w, sizeof w, "%s", GS(A(0)));
    char *sl = strrchr(w, '\\'); char dirw[600] = ".", pat[260];
    if (sl) { *sl = 0; snprintf(dirw, sizeof dirw, "%s", w[0] ? w : "\\"); snprintf(pat, sizeof pat, "%s", sl + 1); } else snprintf(pat, sizeof pat, "%s", w);
    char hp[2048]; host_path(dirw, hp, sizeof hp);
    DIR *d = opendir(hp);
    if (!d) { last_error = 3; return 0xffffffff; }
    u32 hv = h_new(H_FIND); struct handle *h = h_get(hv);
    h->dir = d; snprintf(h->pat, sizeof h->pat, "%s", strcmp(pat, "*.*") ? pat : "*"); snprintf(h->dirpath, sizeof h->dirpath, "%s", hp);
    if (!find_next(h, A(1))) { closedir(d); h->kind = H_NONE; last_error = 2; return 0xffffffff; }
    return hv;
}
SHIM(FindNextFileA, 2) { struct handle *h = h_get(A(0)); if (!h || !find_next(h, A(1))) { last_error = 18; return 0; } return 1; }
SHIM(FindClose, 1) { struct handle *h = h_get(A(0)); if (h) { if (h->dir) closedir(h->dir); h->kind = H_NONE; } return 1; }
/* ---- file mappings: views live in the guest window at 0x60000000-0x7f000000. Linux: mmap(MAP_FIXED) of the file.
 *      Windows: the file is read into the view (written back on unmap for shared writable views). ---- */
#ifndef _WIN32
#include <sys/mman.h>
#endif
#define VIEW_LO 0x60000000u
#define VIEW_HI 0x7f000000u
static struct { u32 addr, len; int fd, writeback; u64 off, n; } views[256]; static struct { u32 addr, len; } vfree[256]; static int nviews, nvfree; static u32 vtop = VIEW_LO;
static u32 view_alloc(u32 len) {                  /* len is 64K-aligned */
    for (int i = 0; i < nvfree; i++) if (vfree[i].len >= len) {
        u32 a = vfree[i].addr; vfree[i].addr += len; vfree[i].len -= len; if (!vfree[i].len) vfree[i] = vfree[--nvfree]; return a;
    }
    if (vtop + (u64)len > VIEW_HI) return 0;
    u32 a = vtop; vtop += len; return a;
}
SHIM(CreateFileMappingA, 6) {                     /* (hFile, sa, protect, sizeHigh, sizeLow, name) */
    u32 hf = A(0), prot = A(2) & 0xff; u64 size = ((u64)A(3) << 32) | A(4);
    int fd;
    if (hf == 0xffffffff) {                       /* pagefile-backed section */
        if (!size) { last_error = 87; return 0; }
#ifdef _WIN32
        fd = -1;                                  /* zero-filled memory, not shared between views */
#else
        fd = memfd_create("viper-section", 0); if (fd < 0 || ftruncate(fd, size)) { last_error = 8; return 0; }
#endif
    } else {
        struct handle *h = h_get(hf); if (!h || h->fd < 0) { last_error = 6; return 0; }
        struct stat st; fstat(h->fd, &st);
        if (!size) size = st.st_size;
        if (!size) { last_error = 1006; return 0; }  /* ERROR_FILE_INVALID: empty file */
        if (size > (u64)st.st_size) {
            if (!(prot & 0x44)) { last_error = 8; return 0; }   /* read-only mapping can't grow the file */
            if (ftruncate(h->fd, size)) { set_errno_error(); return 0; }
        }
        fd = dup(h->fd);
    }
    u32 m = h_new(H_MAPPING); struct handle *mh = h_get(m); mh->fd = fd; mh->msize = size; mh->mprot = prot;
    if (trace_imports) fprintf(stderr, "[CreateFileMapping h=%x prot=%x size=%llu -> %x]\n", hf, prot, (unsigned long long)size, m);
    last_error = 0; return m;
}
SHIM(MapViewOfFile, 5) {                          /* (hMap, access, offHigh, offLow, bytes) */
    struct handle *h = h_get(A(0)); if (!h || h->kind != H_MAPPING) { last_error = 6; return 0; }
    u64 off = ((u64)A(2) << 32) | A(3); u64 n = A(4);
    if (off & 0xffff) { last_error = 1132; return 0; }           /* ERROR_MAPPED_ALIGNMENT */
    if (off > h->msize) { last_error = 87; return 0; }
    if (!n) n = h->msize - off;
    if (off + n > h->msize) { last_error = 5; return 0; }
    u32 access = A(1); int writable = (access & 2) && (h->mprot & 0x44), copy = (access & 1) || !writable;
    u32 len = (u32)((n + 0xffff) & ~0xffffull);
    u32 a = view_alloc(len); if (!a) { last_error = 8; return 0; }
    /* map the file part, the tail of the 64K slot stays anonymous zero memory (Windows reserves the rest of the granule) */
    u32 flen = (u32)((n + 0xfff) & ~0xfffull);
#ifdef _WIN32
    (void)flen; plat_commit(G + a, len); memset(G + a, 0, len);
    if (h->fd >= 0) {
        _lseeki64(h->fd, (long long)off, SEEK_SET);
        for (u64 got = 0; got < n;) { int r = read(h->fd, G + a + got, (unsigned)(n - got > (1u << 30) ? (1u << 30) : n - got)); if (r <= 0) break; got += r; }
    }
#else
    void *p = mmap(G + a, flen, PROT_READ | PROT_WRITE, (copy ? MAP_PRIVATE : MAP_SHARED) | MAP_FIXED, h->fd, off);
    if (p == MAP_FAILED) { fprintf(stderr, "[MapViewOfFile mmap: %s]\n", strerror(errno)); last_error = 8; return 0; }
#endif
    if (nviews < 256) { views[nviews].addr = a; views[nviews].len = len; views[nviews].writeback = !copy && h->fd >= 0;
                        views[nviews].fd = views[nviews].writeback ? dup(h->fd) : -1; views[nviews].off = off; views[nviews++].n = n; }
    if (trace_imports) fprintf(stderr, "[MapViewOfFile %x off=%llx n=%llu -> %x%s]\n", A(0), (unsigned long long)off, (unsigned long long)n, a, copy ? " (private)" : "");
    last_error = 0; return a;
}
SHIM(UnmapViewOfFile, 1) {
    u32 a = A(0);
    for (int i = 0; i < nviews; i++) if (views[i].addr == a) {
#ifdef _WIN32
        if (views[i].writeback) { _lseeki64(views[i].fd, (long long)views[i].off, SEEK_SET); write(views[i].fd, G + a, (unsigned)views[i].n); }
#endif
        if (views[i].fd >= 0) close(views[i].fd);
        plat_decommit_zero(G + a, views[i].len);
        if (nvfree < 256) { vfree[nvfree].addr = a; vfree[nvfree++].len = views[i].len; }
        views[i] = views[--nviews]; return 1;
    }
    last_error = 487; return 0;                   /* ERROR_INVALID_ADDRESS */
}
SHIM(FlushViewOfFile, 2) { return 1; }
STUB(DeviceIoControl, 8, 0)
STUB(CreateMailslotA, 4, 0xffffffff)
SHIM(CreateProcessA, 10) { last_error = 2; return 0; }

/* ---- console (debug output) ---- */
STUB(AllocConsole, 0, 1)
STUB(FreeConsole, 0, 1)
STUB(SetConsoleMode, 2, 1)
STUB(SetConsoleTitleA, 1, 1)
SHIM(WriteConsoleA, 5) { fwrite(G + A(1), 1, A(2), stderr); if (A(3)) W32(A(3), A(2)); return 1; }
STUB(ReadConsoleA, 5, 0)

/* ---- serial (modem play): all fail ---- */
STUB(ClearCommError, 3, 0)
STUB(SetCommTimeouts, 2, 0)
STUB(GetCommModemStatus, 2, 0)
STUB(GetCommProperties, 2, 0)
STUB(SetCommState, 2, 0)
STUB(GetCommState, 2, 0)

/* ---- ole32 ---- */
STUB(CoInitialize, 1, 0)
STUB(CoUninitialize, 0, 0)
STUB(CoCreateInstance, 5, 0x80040154u)

/* ---- network / telephony: report "no network" ---- */
STUB(WSAStartup, 2, 10091)
STUB(WSACleanup, 0, 0)
STUB(WSAGetLastError, 0, 10093)
STUB(socket, 3, 0xffffffff)
STUB(closesocket, 1, 0xffffffff)
STUB(bind, 3, 0xffffffff)
STUB(setsockopt, 5, 0xffffffff)
STUB(getsockopt, 5, 0xffffffff)
STUB(ioctlsocket, 3, 0xffffffff)
STUB(sendto, 6, 0xffffffff)
STUB(recvfrom, 6, 0xffffffff)
STUB(gethostname, 2, 0xffffffff)
STUB(gethostbyname, 1, 0)
STUB(inet_addr, 1, 0xffffffff)
STUB(WSAAsyncGetHostByName, 5, 0)
STUB(WSACancelAsyncRequest, 1, 0)
SHIM(ntohs, 1) { u32 v = A(0) & 0xffff; return ((v & 0xff) << 8) | (v >> 8); }
SHIM(htons, 1) { u32 v = A(0) & 0xffff; return ((v & 0xff) << 8) | (v >> 8); }
STUB(lineInitialize, 5, 0x80000001u)
STUB(lineShutdown, 1, 0x80000001u)
STUB(lineNegotiateAPIVersion, 6, 0x80000001u)
STUB(lineGetDevCaps, 5, 0x80000001u)
STUB(lineOpen, 9, 0x80000001u)
STUB(lineClose, 1, 0x80000001u)
STUB(lineMakeCall, 5, 0x80000001u)
STUB(lineAnswer, 3, 0x80000001u)
STUB(lineGetCallInfo, 2, 0x80000001u)
STUB(lineGetID, 6, 0x80000001u)
STUB(lineDrop, 3, 0x80000001u)
STUB(lineDeallocateCall, 1, 0x80000001u)
