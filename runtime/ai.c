/* New AI behaviour (Options > Game): the AI no longer slows down before the finish line, and no longer swerves away
 * from a car alongside into the wall (the dodge, below).
 *
 * The AI races to a target lap time. Its pacing (1.0 0x429240, every 16th AI step) compares the lap clock with the
 * time its racing line expects at its position:
 *   A = lap clock - expected time here (the line's time at the position x [+0x1030], scaled to the target),
 *   B = target lap time [+0x1024] - lap clock (the time left until the target),
 *   s = clamp(5 * (-A / B - (A - previous A)), 0, 1)                        [+0x1020]
 * and caps the throttle at 1 - 0.4 s ([+0x103c], read by 0x428b40), when faster than 80 km/h, from the first lap,
 * while B >= 0 and not within 3 points of the line. A lead over the schedule (A < 0) is spread over the time left in
 * the lap, so the same small lead slows the car more and more as the line approaches, down to 60% throttle in the
 * last seconds: the AI lifts before every finish line.
 *
 * With the setting ON: the lead is spread over the time left plus one more lap ([+0x1028], the target lap time),
 * without the spike at the line, and what is left of it at the line is carried into the next lap (below), so the AI
 * still keeps to the difficulty's target lap times over the race. Every lap is paced this way, the last one too: left
 * unpaced, the AI of Easy drove its last lap at the pace of Hard (Bemidji: 38.7 s for a 45.9 s target). The target
 * and clock are changed only for the call and restored after it. OFF: the original.
 *
 * The difficulty (AI Skill) picks one of 8 sets of 7 drivers; each driver has its own target lap time per track and
 * direction (+0x98 + 24 * track in its record), a random variation per lap (+0xa4), a throttle factor (+0x1c) and,
 * in the career sets, changes to its car's setup (0x41a2a0). The pacing rule itself is the same for every driver.
 *
 * VIPER_AI_DODGE=1 logs the dodge. VIPER_AI_DEBUG=1 logs each pacing call (and dumps the driver records once, 1.0 only). */
#include "rt.h"
#include "ver.h"
#include "shim.h"
#include <string.h>

struct aiver { u32 stamp, pace, race, dodge; };   /* the pacing function; the race object (vtable + 0x20: laps); the dodge */
static const struct aiver aiv[] = {
    {0x362dfdc2u, 0x429240u, 0x508a04u, 0x42b570u},          /* 1.0 */
    {0x36acae44u, 0x429440u, 0x509d3cu, 0x42b780u},          /* 1.1 */
    {0x40e074adu, 0x429720u, 0x50beccu, 0x42ba50u},          /* 1.1 community */
};
static const struct aiver *P;
static int dbg;
static u32 car, saved_target;
static int adjusted;

static float RF(u32 a) { u32 v = R32(a); float f; memcpy(&f, &v, 4); return f; }
static void WF(u32 a, float f) { u32 v; memcpy(&v, &f, 4); W32(a, v); }
static int race_laps(void) {
    u32 obj = R32(P->race);
    if (!obj) return 0;
    u32 s_ecx = ecx; ecx = obj; u32 n = guest_call(R32(R32(obj) + 0x20), 0); ecx = s_ecx;
    return (int)n;
}

static void dump_drivers(void) {                  /* 1.0: every driver record, for the notes */
    static int done; if (done || V->stamp != 0x362dfdc2u) return; done = 1;
    u32 obj = R32(0x4d4008u), fn = R32(R32(obj) + 4);
    u32 ti = R32(0x53a430u) + 8 * R8(0x53b17cu + 0x25);
    fprintf(stderr, "[ai] driver set %u, track index %u\n", R32(0x4f0b30u), ti);
    for (u32 set = 0; set < 8; set++) for (u32 drv = 0; drv < 7; drv++) {
        u32 s_ecx = ecx; ecx = obj; u32 r = guest_call(fn, 2, set, drv); ecx = s_ecx;
        if (!r) continue;
        fprintf(stderr, "[ai] set %u driver %u:", set, drv);
        for (u32 o = 0; o < 0x40; o += 4) fprintf(stderr, " %g", RF(r + o));
        fprintf(stderr, " | target %g, variation %g\n", RF(r + 0x98 + 24 * ti), RF(r + 0xa4 + 24 * ti));
    }
}

static void dump_path(u32 c) {                    /* the racing line's points, once */
    static int done; if (done || !getenv("VIPER_AI_PATH")) return; done = 1;
    u32 base = R32(R32(c + 0x1054) + 0x14), n = R32(c + 0x1058);
    fprintf(stderr, "[path] %u points\n", n);
    for (u32 i = 0; i < n; i++) {
        fprintf(stderr, "[path] %u", i);
        for (u32 o = 0; o < 0x44; o += 4) fprintf(stderr, " %g", RF(base + 0x44 * i + o));
        fprintf(stderr, "\n");
    }
}

/* The lead carried over the line, per car: at each line crossing the time left to the lap's target (+: ahead) is
 * added to it, never below 0, so a lead the car did not shed before the line is shed in the next lap and the race
 * keeps to the difficulty's lap times. It is applied by pointing the pacing's clock at the lap clock minus the
 * carried lead (the car is that much further ahead) and raising the target by the lead too, so B, the divisor,
 * stays the time left plus a lap. */
#define NCAR 16
static struct { u32 car; int lap; float left, carry; } st[NCAR];
static u32 clock_ptr, fake_clock;

static void pace_pre(void) {
    extern int gameopts_new_ai(void);
    car = ecx; adjusted = 0;
    if (dbg) { dump_drivers(); dump_path(car); }
    if (!gameopts_new_ai()) return;
    int lap = (int)R32(car + 0xf34);
    u32 k = R32(car + 0x510) % NCAR;
    float clock = RF(R32(car + 0x1038)), target = RF(car + 0x1024);
    if (st[k].car != car || lap < st[k].lap || lap == 0) { st[k].car = car; st[k].carry = 0; st[k].left = 0; }
    else if (lap > st[k].lap && st[k].lap >= 1) {
        float c = st[k].carry + st[k].left;
        st[k].carry = c > 0 ? c : 0;
    }
    st[k].lap = lap; st[k].left = target - clock;
    float carry = st[k].carry;
    if (!fake_clock) fake_clock = gh_alloc(4, 1);
    WF(fake_clock, clock - carry);
    clock_ptr = R32(car + 0x1038);
    W32(car + 0x1038, fake_clock);
    saved_target = R32(car + 0x1024);
    WF(car + 0x1024, target + RF(car + 0x1028) - carry);
    adjusted = 1;
}
static void pace_post(void) {
    u32 c = car;
    if (adjusted) { W32(c + 0x1024, saved_target); W32(c + 0x1038, clock_ptr); }
    if (dbg) {
        float lap = RF(R32(c + 0x1038)), target = RF(c + 0x1024);
        fprintf(stderr, "[ai] t %u car %u lap %u/%d v %.1f clock %.2f target %.2f A %.2f B %.2f s %.3f f %.3f carry %.2f%s\n",
                R32(V->counter), R32(c + 0x510), R32(c + 0xf34), race_laps(), RF(c + 0xf10), lap, target,
                RF(c + 0x1034), target - lap, RF(c + 0x1020), RF(c + 0x103c), st[R32(c + 0x510) % NCAR].carry,
                adjusted ? " new" : "");
    }
}

/* Lateral dodge (1.0 0x42b570, 1.1 0x42b780, 1.1c 0x42ba50; args float *throttle, float *steer; same offsets in all
 * three). The proximity check (1.0 0x42adb0, via 0x42b320) records the nearest threat beside the car: [+0xef4] set,
 * [+0xedc] its lateral offset, [+0xee0] its lateral closing speed, [+0xee4] longitudinal offset. When it is beside the
 * car and closing ("latslam r"/"latslam l") a steering bias [+0xef0] grows away from it by 0.0029 x (0.5 .. 4) every
 * call, with no limit; while it is near but not closing ("lat would") the bias is held; only with no threat it decays
 * (x 0.992). The bias is added to the steering. Measured (1.0, AI against AI, lap 1): above 0.2 in 18 % of samples,
 * up to 0.69, which is most of full lock; positive moves the car toward positive [+0xf18] (lateral position; [+0xf14]
 * the half width of the road). So a car alongside can push an AI into the wall or the grass.
 *
 * New AI behaviour ON: the bias grows at 0.35 of the rate, is held to +/- 0.12, decays (x 0.98) while held instead
 * of staying, and never pushes the car within 3 m of the road's edge on the side it moves to. The steering is
 * corrected by the difference. */
#define DODGE_GROWTH 0.35f
#define DODGE_CAP    0.12f
#define DODGE_HOLD   0.98f
#define DODGE_EDGE   3.0f
static u32 dcar, dsteer; static float dbefore;
static void dodge_pre(void) { dcar = ecx; dsteer = R32(esp + 8); dbefore = RF(ecx + 0xef0); }
static void dodge_post(void) {
    extern int gameopts_new_ai(void);
    u32 c = dcar; float before = dbefore, after = RF(c + 0xef0), b = after;
    if (gameopts_new_ai()) {
        float ab = after < 0 ? -after : after, bb = before < 0 ? -before : before;
        if (ab > bb) b = before + (after - before) * DODGE_GROWTH;     /* growing: slower */
        else if (after == before) b = before * DODGE_HOLD;              /* held: fade instead */
        if (b > DODGE_CAP) b = DODGE_CAP;
        if (b < -DODGE_CAP) b = -DODGE_CAP;
        float y = RF(c + 0xf18), room = RF(c + 0xf14) - (b > 0 ? y : -y);  /* distance to the edge it moves toward */
        if (b != 0 && room < DODGE_EDGE) b *= room > 0 ? room / DODGE_EDGE : 0;
        WF(c + 0xef0, b);
        WF(dsteer, RF(dsteer) - after + b);
    }
    static u32 calls; const char *e = getenv("VIPER_AI_DODGE");
    if (e && (R8(c + 0xef4) || R8(c + 0xef5) || after > 0.01f || after < -0.01f || (*e == '2' && ++calls % 256 == 0)))
        fprintf(stderr, "[dodge] t %u car %u lap %u v %.1f bias %.4f orig %.4f near %u squeeze %u rel %.2f %.2f %.2f %.2f edge %.2f/%.2f steer %.3f\n",
                R32(V->counter), R32(c + 0x510), R32(c + 0xf34), RF(c + 0xf10), b, after, R8(c + 0xef4), R8(c + 0xef5),
                RF(c + 0xedc), RF(c + 0xee0), RF(c + 0xee4), RF(c + 0xee8), RF(c + 0xf18), RF(c + 0xf14), RF(dsteer));
}

void ai_init(void) {
    for (unsigned i = 0; i < sizeof aiv / sizeof *aiv; i++) if (aiv[i].stamp == V->stamp) P = &aiv[i];
    if (!P) return;
    dbg = getenv("VIPER_AI_DEBUG") != NULL;
    rt_hook(P->pace, pace_pre, pace_post);
    rt_hook(P->dodge, dodge_pre, dodge_post);
}
