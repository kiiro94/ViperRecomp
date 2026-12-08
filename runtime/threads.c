/* Cooperative guest threads (ucontext coroutines). Guest code is not thread-safe (registers are globals),
 * so threads only switch at blocking calls: Sleep, WaitForSingleObject, EnterCriticalSection contention, exit. */
#define _GNU_SOURCE
#include "shim.h"
#include <ucontext.h>
#include <unistd.h>
#include <time.h>

enum { T_FREE, T_READY, T_SLEEP, T_WAIT, T_DEAD, T_SUSPENDED };
enum { W_NONE, W_SLEEP, W_EVENT, W_THREAD, W_CS };

struct regs { u32 eax, ecx, edx, ebx, esp, ebp, esi, edi, RA, fs0; int DF, ftop; u16 fcw, fsw; u8 fvalid; long double fst[8]; };
struct gthread {
    ucontext_t ctx; char *cstack; int state, wtype;
    u64 wake_us; u32 wobj, wgen; u32 start, param, exit_code, handle;
    struct regs r;
};
#define MAXT 32
static struct gthread th[MAXT]; static int nth = 1, cur = 0;     /* th[0] = the main guest thread */
#define EV_MAX 64
static struct { int used; u32 gen; } events[EV_MAX];

extern int rt_set_jb_enabled(int on);
u64 now_us_ext(void);
static u64 mono_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000 + t.tv_nsec / 1000; }

static void save_regs(struct regs *r) {
    r->eax = eax; r->ecx = ecx; r->edx = edx; r->ebx = ebx; r->esp = esp; r->ebp = ebp; r->esi = esi; r->edi = edi; r->RA = RA; r->DF = DF;
    r->ftop = ftop; r->fcw = fcw; r->fsw = fsw; r->fvalid = fvalid; memcpy(r->fst, fst_, sizeof fst_); r->fs0 = R32(FS_BASE);
}
static void load_regs(struct regs *r) {
    eax = r->eax; ecx = r->ecx; edx = r->edx; ebx = r->ebx; esp = r->esp; ebp = r->ebp; esi = r->esi; edi = r->edi; RA = r->RA; DF = r->DF;
    ftop = r->ftop; fcw = r->fcw; fsw = r->fsw; fvalid = r->fvalid; memcpy(fst_, r->fst, sizeof fst_); W32(FS_BASE, r->fs0);
}

/* critical sections tracked by address */
static struct { u32 addr, owner, count; } cs[256]; static int ncs;
static int cs_find(u32 a) { for (int i = 0; i < ncs; i++) if (cs[i].addr == a) return i; if (ncs < 256) { cs[ncs].addr = a; cs[ncs].owner = cs[ncs].count = 0; return ncs++; } return 0; }

static int runnable(struct gthread *t, u64 now) {
    switch (t->state) {
    case T_READY: return 1;
    case T_SLEEP: return now >= t->wake_us;
    case T_WAIT:
        if (t->wake_us && now >= t->wake_us) return 1;               /* timeout */
        if (t->wtype == W_EVENT) return events[t->wobj].gen != t->wgen;
        if (t->wtype == W_THREAD) return th[t->wobj].state == T_DEAD;
        if (t->wtype == W_CS) return cs[t->wobj].owner == 0;
        return 1;
    }
    return 0;
}

static void thread_entry(void) {
    struct gthread *t = &th[cur];
    if (trace_imports) fprintf(stderr, "[thread %d starts: fn=%x param=%x esp=%x]\n", cur, t->start, t->param, esp);
    t->exit_code = guest_call(t->start, 1, t->param);
    t->state = T_DEAD;
    extern void sched(void);
    sched();
    abort();
}

/* pick the next runnable thread (round robin) and switch to it; returns when this thread is resumed */
void sched(void) {
    for (;;) {
        u64 now = mono_us(), earliest = 0;
        for (int k = 1; k <= nth; k++) {
            int i = (cur + k) % nth;
            if (runnable(&th[i], now)) {
                if (i == cur) { th[i].state = T_READY; return; }
                int prev = cur;
                save_regs(&th[prev].r);
                if (th[prev].state == T_READY) { /* stays ready */ }
                cur = i;
                int was_new = th[i].state == T_READY && th[i].ctx.uc_stack.ss_sp && th[i].wtype == W_NONE && th[i].exit_code == 0xdeadc0de;
                (void)was_new;
                th[i].state = T_READY; th[i].wtype = W_NONE;
                load_regs(&th[i].r);
                rt_set_jb_enabled(i == 0);
                swapcontext(&th[prev].ctx, &th[i].ctx);
                /* resumed here as `prev` */
                return;
            }
            if ((th[i].state == T_SLEEP || (th[i].state == T_WAIT && th[i].wake_us)) && (!earliest || th[i].wake_us < earliest)) earliest = th[i].wake_us;
        }
        if (!earliest) { fprintf(stderr, "[sched] deadlock: no runnable threads\n"); exit(74); }
        u64 n2 = mono_us();
        if (earliest > n2) usleep(earliest - n2 > 20000 ? 20000 : earliest - n2);
    }
}

/* ---- API used by the shims ---- */
u32 gthread_create(u32 start, u32 param, int suspended) {
    if (nth >= MAXT) return 0;
    int i = nth++;
    struct gthread *t = &th[i]; memset(t, 0, sizeof *t);
    t->start = start; t->param = param; t->handle = 0x8000 + i * 4;
    t->cstack = malloc(2 << 20);
    getcontext(&t->ctx); t->ctx.uc_stack.ss_sp = t->cstack; t->ctx.uc_stack.ss_size = 2 << 20; t->ctx.uc_link = NULL;
    makecontext(&t->ctx, thread_entry, 0);
    u32 gs = gh_alloc(1 << 20, 0);
    t->r.esp = gs + (1 << 20) - 64; t->r.fcw = 0x37f; t->r.fs0 = 0xffffffff;
    t->state = suspended ? T_SUSPENDED : T_READY;
    return t->handle;
}
int gthread_from_handle(u32 h) { if (h >= 0x8000 && h < 0x8000 + 4 * MAXT && !(h & 3)) { int i = (h - 0x8000) / 4; if (i > 0 && i < nth) return i; } return -1; }
int gthread_resume(u32 h) { int i = gthread_from_handle(h); if (i > 0 && th[i].state == T_SUSPENDED) { th[i].state = T_READY; return 1; } return 0; }
int gthread_current(void) { return cur; }
u32 gthread_exit_code(u32 h) { int i = gthread_from_handle(h); return (i > 0 && th[i].state == T_DEAD) ? th[i].exit_code : 259; }
void gthread_exit(u32 code) { th[cur].exit_code = code; th[cur].state = T_DEAD; sched(); abort(); }

void gsleep(u32 ms) {
    if (nth == 1) { usleep(ms * 1000); return; }
    th[cur].state = T_SLEEP; th[cur].wake_us = mono_us() + (u64)ms * 1000;
    sched();
}
void gyield(void) { if (nth > 1) { th[cur].state = T_READY; sched(); } }

u32 event_create(void) { for (int i = 1; i < EV_MAX; i++) if (!events[i].used) { events[i].used = 1; return 0x9000 + i * 4; } return 0; }
int event_from_handle(u32 h) { return (h >= 0x9000 && h < 0x9000 + 4 * EV_MAX) ? (h - 0x9000) / 4 : -1; }
void event_pulse(u32 h) { int i = event_from_handle(h); if (i > 0) events[i].gen++; }

/* returns 0 = signaled, 0x102 = timeout */
u32 gwait(u32 h, u32 ms) {
    int ti = gthread_from_handle(h), ei = event_from_handle(h);
    if (ti < 0 && ei < 0) return 0;
    if (ti >= 0 && th[ti].state == T_DEAD) return 0;
    th[cur].state = T_WAIT; th[cur].wake_us = ms == 0xffffffffu ? 0 : mono_us() + (u64)ms * 1000;
    if (ti >= 0) { th[cur].wtype = W_THREAD; th[cur].wobj = ti; }
    else { th[cur].wtype = W_EVENT; th[cur].wobj = ei; th[cur].wgen = events[ei].gen; }
    if (nth == 1 && !th[cur].wake_us) { fprintf(stderr, "[wait] single thread waits forever\n"); exit(74); }
    sched();
    if (ti >= 0) return th[ti].state == T_DEAD ? 0 : 0x102;
    return events[ei].gen != th[cur].wgen ? 0 : 0x102;
}

void cs_enter(u32 a) {
    int i = cs_find(a);
    if (cs[i].owner && cs[i].owner != (u32)cur + 1) { th[cur].state = T_WAIT; th[cur].wtype = W_CS; th[cur].wobj = i; th[cur].wake_us = 0; sched(); }
    cs[i].owner = cur + 1; cs[i].count++;
}
void cs_leave(u32 a) { int i = cs_find(a); if (cs[i].count && --cs[i].count == 0) cs[i].owner = 0; }
