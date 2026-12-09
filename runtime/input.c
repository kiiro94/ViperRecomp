/* DirectInput devices: keyboard (SDL key state from sdl.c), mouse (zeros), and one joystick backed by an SDL gamepad.
 * The joystick honours the game's SetDataFormat (object GUIDs/types -> offsets) and per-axis DIPROP_RANGE/DEADZONE. */
#define _GNU_SOURCE
#include "com.h"
#include "ver.h"
#include <SDL3/SDL.h>

extern u8 di_keys[256]; extern void sdl_pump(void);

/* GUID data1 values of the DirectInput object GUIDs (all share the A36D02xx-C9F3-11CF-BFC7-444553540000 tail) */
enum { GX = 0xA36D02E0, GY = 0xA36D02E1, GZ = 0xA36D02E2, GRZ = 0xA36D02E3, GSLIDER = 0xA36D02E4, GBUTTON = 0xA36D02F0, GPOV = 0xA36D02F2, GRX = 0xA36D02F4, GRY = 0xA36D02F5 };
/* our pad's object list: 6 axes, 10 buttons, 1 POV.  axis order X Y Z Rx Ry Rz */
static const u32 axis_guid[6] = {GX, GY, GZ, GRX, GRY, GRZ};
static const char *axis_name[6] = {"X Axis", "Y Axis", "Z Axis", "X Rotation", "Y Rotation", "Z Rotation"};
#define NBTN 10
static const char *btn_name[NBTN] = {"A", "B", "X", "Y", "LB", "RB", "Back", "Start", "LS", "RS"};

static SDL_Gamepad *pad; static int pad_init;
static const u8 inst_guid[16] = {0x56, 0x49, 0x50, 0x52, 0x4a, 0x4f, 0x59, 0x30, 0x80, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77}; /* "VIPRJOY0" */
static const u8 prod_guid[16] = {0x56, 0x49, 0x50, 0x52, 0x50, 0x41, 0x44, 0x30, 0x80, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};

/* VIPER_VIRTUALPAD=1: attach an SDL virtual gamepad that scripts drive (sdl.c "pad"/"padb" actions) */
static SDL_Joystick *vjoy;
static bool SDLCALL vpad_rumble(void *ud, Uint16 lo, Uint16 hi) {
    (void)ud; static int c; static Uint16 maxlo, maxhi; if (lo > maxlo) maxlo = lo; if (hi > maxhi) maxhi = hi;
    if (getenv("VIPER_FFLOG") && ++c % 100 == 0) fprintf(stderr, "[vpad] %d rumble calls, peak low=%u high=%u\n", c, maxlo, maxhi);
    return true;
}
void vpad_set(int axis_or_btn, int is_button, float v) {
    if (!vjoy) return;
    if (is_button) SDL_SetJoystickVirtualButton(vjoy, axis_or_btn, v != 0);
    else SDL_SetJoystickVirtualAxis(vjoy, axis_or_btn, (Sint16)(v < 0 ? v * 32768 : v * 32767));
}
static void open_pad(void) {
    if (!pad_init) {
        pad_init = 1; if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) fprintf(stderr, "[input] gamepad init: %s\n", SDL_GetError());
        if (getenv("VIPER_VIRTUALPAD")) {
            SDL_VirtualJoystickDesc vd; SDL_INIT_INTERFACE(&vd);
            vd.type = SDL_JOYSTICK_TYPE_GAMEPAD; vd.naxes = SDL_GAMEPAD_AXIS_COUNT; vd.nbuttons = SDL_GAMEPAD_BUTTON_COUNT; vd.name = "Virtual Pad"; vd.Rumble = vpad_rumble;
            SDL_JoystickID id = SDL_AttachVirtualJoystick(&vd);
            vjoy = id ? SDL_OpenJoystick(id) : NULL;
            if (vjoy) { SDL_SetJoystickVirtualAxis(vjoy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768); SDL_SetJoystickVirtualAxis(vjoy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768); }
            else fprintf(stderr, "[input] virtual pad: %s\n", SDL_GetError());
        }
    }
    if (pad && SDL_GamepadConnected(pad)) return;
    if (pad) { SDL_CloseGamepad(pad); pad = NULL; }
    int n = 0; SDL_JoystickID *ids = SDL_GetGamepads(&n);
    int pick = 0;                                 /* tests: the virtual pad, even with a real one connected */
    if (vjoy) for (int i = 0; i < n; i++) if (ids[i] == SDL_GetJoystickID(vjoy)) pick = i;
    if (n > 0) { pad = SDL_OpenGamepad(ids[pick]); if (pad) fprintf(stderr, "[input] gamepad: %s\n", SDL_GetGamepadName(pad)); }
    SDL_free(ids);
}

/* ---- device objects ---- */
enum { DEV_KBD = 1, DEV_MOUSE, DEV_JOY };
struct fobj { int kind, idx, ofs; };              /* kind: 1 axis, 2 button, 3 pov */
struct joydev { int type; struct fobj obj[64]; int nobj; u32 datasize; struct { s32 lo, hi; u32 dead, sat; } ax[6]; };

static struct joydev *mkdev(int type) {
    struct joydev *d = calloc(1, sizeof *d); d->type = type;
    for (int i = 0; i < 6; i++) { d->ax[i].lo = 0; d->ax[i].hi = 65535; d->ax[i].dead = 0; d->ax[i].sat = 10000; }
    return d;
}
#define DEV ((struct joydev *)o->priv)

COM(IDirectInput, CreateDevice) {               /* (GUID*, IDirectInputDevice**, outer) */
    com_log_guid("DirectInput CreateDevice", A(1));
    u8 *g = G + A(1); int type;
    if (!memcmp(g, inst_guid, 16) || !memcmp(g, prod_guid, 16)) { open_pad(); if (!pad) { W32(A(2), 0); return 0x80040154u; } type = DEV_JOY; }
    else if (g[0] == 0x61) type = DEV_KBD; else if (g[0] == 0x60) type = DEV_MOUSE;
    else { W32(A(2), 0); return 0x80040154u; }      /* REGDB_E_CLASSNOTREG: unknown device */
    struct comobj *d = com_new(K_DID, "InputDevice", mkdev(type));
    W32(A(2), com_make(d, "IDirectInputDeviceA")); return 0;
}
static void fill_devinst(u32 p, u32 size) {     /* DIDEVICEINSTANCEA (DX3 0x234 / DX5 0x244) */
    memset(G + p + 4, 0, size - 4);
    memcpy(G + p + 4, inst_guid, 16); memcpy(G + p + 20, prod_guid, 16);
    W32(p + 36, 0x00010000 | (4 << 8) | 4);       /* DIDEVTYPE_HID | GAMEPAD subtype | JOYSTICK */
    const char *n = pad ? SDL_GetGamepadName(pad) : "Gamepad"; if (!n) n = "Gamepad";
    snprintf((char *)G + p + 40, 260, "%s", n); snprintf((char *)G + p + 300, 260, "%s", n);
}
COM(IDirectInput, EnumDevices) {                /* (devtype, cb(DIDEVICEINSTANCEA*, ctx), ctx, flags) */
    u32 t = A(1) & 0xff;
    if (t != 0 && t != 4) return 0;               /* only joysticks are enumerated (keyboard/mouse are created by GUID) */
    open_pad(); if (!pad) return 0;
    u32 di = gh_alloc(0x244, 1); W32(di, 0x244); fill_devinst(di, 0x244);
    guest_call(A(2), 2, di, A(3));
    gh_free(di);
    return 0;
}
COM(IDirectInput, GetDeviceStatus) { open_pad(); return (!memcmp(G + A(1), inst_guid, 16) && !pad) ? 1 /*DI_NOTATTACHED*/ : 0; }

COM(IDirectInputDevice, GetDeviceInfo) { u32 sz = R32(A(1)); fill_devinst(A(1), sz ? sz : 0x244); return 0; }
COM(IDirectInputDevice, Acquire) { return 0; }
COM(IDirectInputDevice, Unacquire) { return 0; }
COM(IDirectInputDevice, SetCooperativeLevel) { return 0; }
COM(IDirectInputDevice, Poll) { return 0; }

COM(IDirectInputDevice, SetDataFormat) {        /* DIDATAFORMAT: size objsize flags datasize numobjs rgodf; DIOBJECTDATAFORMAT: pguid ofs type flags */
    struct joydev *d = DEV; u32 f = A(1);
    d->datasize = R32(f + 12); d->nobj = 0;
    if (d->type != DEV_JOY) return 0;
    u32 n = R32(f + 16), arr = R32(f + 20), osz = R32(f + 4) ? R32(f + 4) : 16;
    int next_axis = 0, next_btn = 0, next_pov = 0; int used_axis[6] = {0};
    for (u32 i = 0; i < n && d->nobj < 64; i++) {
        u32 od = arr + i * osz, pg = R32(od), ofs = R32(od + 4), type = R32(od + 8);
        u32 g = pg ? R32(pg) : 0; int inst = (type >> 8) & 0xffff; int any = inst == 0xffff;
        struct fobj fo = {0, 0, (int)ofs};
        int is_axis = (type & 3) || g == GX || g == GY || g == GZ || g == GRX || g == GRY || g == GRZ || g == GSLIDER;
        int is_btn = (type & 0xC) || g == GBUTTON, is_pov = (type & 0x10) || g == GPOV;
        if (pg && g != GBUTTON && g != GPOV && is_axis) {
            int k = -1; for (int j = 0; j < 6; j++) if (axis_guid[j] == g) k = j;
            if (k < 0 || used_axis[k]) continue;    /* sliders etc.: not present */
            fo.kind = 1; fo.idx = k; used_axis[k] = 1;
        } else if (is_pov && (!pg || g == GPOV)) { int k = any ? next_pov++ : inst; if (k >= 1) continue; fo.kind = 3; fo.idx = k; }
        else if (is_btn && (!pg || g == GBUTTON)) { int k = any ? next_btn++ : inst; if (k >= NBTN) continue; fo.kind = 2; fo.idx = k; }
        else if (is_axis) { while (next_axis < 6 && used_axis[next_axis]) next_axis++; if (next_axis >= 6) continue; fo.kind = 1; fo.idx = next_axis; used_axis[next_axis] = 1; }
        else continue;
        d->obj[d->nobj++] = fo;
    }
    return 0;
}

/* which of our axes a property header addresses: dwHow 0 device, 1 by offset, 2 by id (type|instance<<8) */
static int prop_axes(struct joydev *d, u32 hdr, int *out) {
    u32 obj = R32(hdr + 8), how = R32(hdr + 12); int n = 0;
    if (how == 0) { for (int i = 0; i < 6; i++) out[n++] = i; return n; }
    if (how == 1) { for (int i = 0; i < d->nobj; i++) if (d->obj[i].kind == 1 && (u32)d->obj[i].ofs == obj) out[n++] = d->obj[i].idx; return n; }
    if (how == 2 && (obj & 3)) { int k = (obj >> 8) & 0xffff; if (k < 6) out[n++] = k; }
    return n;
}
COM(IDirectInputDevice, SetProperty) {           /* (REFGUID as small int, DIPROPHEADER*) */
    struct joydev *d = DEV; u32 prop = A(1), h = A(2); int ax[6], n = prop_axes(d, h, ax);
    for (int i = 0; i < n; i++) switch (prop) {
        case 4: d->ax[ax[i]].lo = (s32)R32(h + 16); d->ax[ax[i]].hi = (s32)R32(h + 20); break;     /* DIPROP_RANGE */
        case 5: d->ax[ax[i]].dead = R32(h + 16); break;                                               /* DIPROP_DEADZONE */
        case 6: d->ax[ax[i]].sat = R32(h + 16); break;                                                /* DIPROP_SATURATION */
    }
    return 0;
}
COM(IDirectInputDevice, GetProperty) {
    struct joydev *d = DEV; u32 prop = A(1), h = A(2); int ax[6], n = prop_axes(d, h, ax); int k = n ? ax[0] : 0;
    switch (prop) {
    case 4: W32(h + 16, d->ax[k].lo); W32(h + 20, d->ax[k].hi); return 0;
    case 5: W32(h + 16, d->ax[k].dead); return 0;
    case 6: W32(h + 16, d->ax[k].sat); return 0;
    case 2: W32(h + 16, 0); return 0;            /* DIPROP_AXISMODE: absolute */
    case 1: W32(h + 16, 0); return 0;            /* DIPROP_BUFFERSIZE */
    }
    return 0x80070057u;                           /* E_INVALIDARG */
}
COM(IDirectInputDevice, GetCapabilities) {      /* DIDEVCAPS: size flags devtype axes buttons povs ... */
    struct joydev *d = DEV; u32 p = A(1), sz = R32(p); memset(G + p + 4, 0, sz - 4);
    W32(p + 4, 1 /*DIDC_ATTACHED*/);
    if (d->type == DEV_JOY) { W32(p + 8, 0x00010000 | (4 << 8) | 4); W32(p + 12, 6); W32(p + 16, NBTN); W32(p + 20, 1); }
    else if (d->type == DEV_KBD) { W32(p + 8, 3); W32(p + 16, 128); }
    else { W32(p + 8, 2); W32(p + 12, 3); W32(p + 16, 3); }
    return 0;
}
COM(IDirectInputDevice, EnumObjects) {          /* (cb(DIDEVICEOBJECTINSTANCEA*, ctx), ctx, flags) */
    struct joydev *d = DEV; if (d->type != DEV_JOY) return 0;
    u32 flags = A(3), sz = 0x13C, p = gh_alloc(sz, 1);
    for (int pass = 0; pass < 3; pass++) {
        u32 want = pass == 0 ? 3 : pass == 1 ? 0xC : 0x10;
        if (flags && !(flags & want)) continue;
        int cnt = pass == 0 ? 6 : pass == 1 ? NBTN : 1;
        for (int i = 0; i < cnt; i++) {
            memset(G + p, 0, sz); W32(p, sz);
            static const u8 tail[12] = {0xF3, 0xC9, 0xCF, 0x11, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};
            W32(p + 4, pass == 0 ? axis_guid[i] : pass == 1 ? GBUTTON : GPOV); memcpy(G + p + 8, tail, 12);
            int ofs = -1; for (int j = 0; j < d->nobj; j++) if (d->obj[j].kind == pass + 1 && d->obj[j].idx == i) ofs = d->obj[j].ofs;
            W32(p + 20, ofs < 0 ? (pass == 0 ? i * 4 : pass == 1 ? 48 + i : 32) : (u32)ofs);
            W32(p + 24, (pass == 0 ? 2 : pass == 1 ? 4 : 0x10) | (i << 8));
            snprintf((char *)G + p + 32, 260, "%s", pass == 0 ? axis_name[i] : pass == 1 ? btn_name[i] : "Hat Switch");
            if (guest_call(A(1), 2, p, A(2)) != 1) { gh_free(p); return 0; }
        }
    }
    gh_free(p); return 0;
}

static s32 scale_axis(struct joydev *d, int k, float v) {   /* v in -1..1 -> [lo,hi] with deadzone/saturation (units of 1/10000) */
    float m = fabsf(v), dz = d->ax[k].dead / 10000.f, sat = d->ax[k].sat / 10000.f; if (sat <= dz) sat = 1;
    m = m <= dz ? 0 : m >= sat ? 1 : (m - dz) / (sat - dz);
    v = v < 0 ? -m : m;
    return (s32)lroundf(d->ax[k].lo + (v + 1) * 0.5f * (float)(d->ax[k].hi - d->ax[k].lo));
}
static float pad_axis(int k) {
    if (!pad) return 0;
    switch (k) {
    case 0: return SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) / 32767.f;
    case 1: return SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) / 32767.f;
    case 2: return (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) - SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) / 32767.f; /* XInput-style shared Z */
    case 3: return SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX) / 32767.f;
    case 4: return SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY) / 32767.f;
    default: return 0;
    }
}
static const SDL_GamepadButton btn_map[NBTN] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH,
    SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_START,
    SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK};
static u32 pad_pov(void) {
    if (!pad) return 0xffffffffu;
    int u = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP), dn = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    int l = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT), r = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    int x = r - l, y = dn - u; if (!x && !y) return 0xffffffffu;
    static const int ang[3][3] = {{31500, 0, 4500}, {27000, -1, 9000}, {22500, 18000, 13500}};
    return (u32)ang[y + 1][x + 1];
}

static struct joydev *joy_dev;                    /* the game's joystick device (for trigger_pre) */
COM(IDirectInputDevice, GetDeviceState) {       /* (size, data*) */
    struct joydev *d = DEV; u32 n = A(1), p = A(2);
    if (d->type == DEV_JOY) joy_dev = d;
    sdl_pump();
    memset(G + p, 0, n);
    if (d->type == DEV_KBD) { memcpy(G + p, di_keys, n < 256 ? n : 256); return 0; }
    if (d->type != DEV_JOY) return 0;
    open_pad(); if (pad) SDL_UpdateGamepads();
    for (int i = 0; i < d->nobj; i++) {
        struct fobj *f = &d->obj[i]; if ((u32)f->ofs >= n) continue;
        if (f->kind == 1) { float v = pad_axis(f->idx); if ((u32)f->ofs + 4 <= n) W32(p + f->ofs, scale_axis(d, f->idx, v)); }
        else if (f->kind == 2) W8(p + f->ofs, (pad && SDL_GetGamepadButton(pad, btn_map[f->idx])) ? 0x80 : 0);
        else if (f->kind == 3 && (u32)f->ofs + 4 <= n) W32(p + f->ofs, pad_pov());
    }
    if (getenv("VIPER_JOYLOG")) { static int c; if (c++ % 60 == 0) fprintf(stderr, "[joy] nobj=%d X=%d Y=%d Z=%d b0=%x pov=%x\n", d->nobj, (s32)R32(p), (s32)R32(p + 4), (s32)R32(p + 8), R8(p + 48), R32(p + 32)); }
    return 0;
}

/* Separate triggers. Like Windows' DirectInput driver for Xbox pads, both triggers share the Z axis (left minus
 * right), so binding throttle and brake to its two halves ("JB Up" / "JB Down") made them cancel each other: pressed
 * together, the game saw throttle minus brake. The game reads every analog binding through 0x446980(binding): binding
 * +0 type (2 = joystick axis half), +4 code (6 = Z negative half, 7 = Z positive half), +8 joystick. For those two
 * codes the hook answers with the one trigger that half stands for (right trigger = Z-, left trigger = Z+), scaled as
 * the game would (the device's range / deadzone, then (raw - 32768) / 32768), so both can be pressed at once.
 * Menu binding still sees the shared Z axis, so existing bindings and the joystick preset keep working. */
#define BINDING_FN V->binding_fn
extern int rt_hook_skip;
static void trigger_pre(void) {
    u32 b = R32(esp + 4);
    if (!pad || !joy_dev || R32(b) != 2) return;
    u32 code = R32(b + 4); if (code != 6 && code != 7) return;
    float t = SDL_GetGamepadAxis(pad, code == 7 ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) / 32767.f;
    if (t < 0) t = 0; if (t > 1) t = 1;
    float f = (scale_axis(joy_dev, 2, code == 7 ? t : -t) - 32768.f) / 32768.f;
    if (f > 1) f = 1; if (f < -1) f = -1;
    float r = code == 7 ? f : -f; if (r < 0) r = 0;
    rt_hook_skip = 1; fpush(r);
}
void input_init(void) { rt_hook(BINDING_FN, trigger_pre, NULL); }

/* ---------------- force feedback -> SDL rumble ----------------
 * The game drives a force-feedback stick/wheel: two constant forces (X and Y axis, magnitude updated ~30x/s through
 * SetParameters(DIEP_TYPESPECIFICPARAMS)) plus a centring spring. A gamepad can only rumble, so the constant forces are turned
 * into vibration in ff_update(): the low-frequency motor follows sudden changes of the force vector (kerbs, bumps, impacts),
 * the high-frequency motor follows a small share of the steady force (road load). The spring has no rumble equivalent. */
struct effect { int type; int playing; u32 gain; s32 mag; };    /* type: 1 constant, 2 spring/condition, 3 other */
static struct effect *ff_x, *ff_y; static int ff_enabled = 1, ff_paused;
static void ff_update(void);
static void read_effect(struct effect *e, u32 d, u32 flags) {   /* DIEFFECT */
    if (flags & 0x4) e->gain = R32(d + 16);                       /* DIEP_GAIN */
    if ((flags & 0x100) && e->type == 1 && R32(d + 48) && R32(d + 44) >= 4) e->mag = (s32)R32(R32(d + 48));   /* DICONSTANTFORCE */
}
COM(IDirectInputDevice, CreateEffect) {         /* (REFGUID, DIEFFECT*, IDirectInputEffect**, outer) */
    u32 g = R32(A(1)); struct effect *e = calloc(1, sizeof *e); e->gain = 10000;
    e->type = g == 0x13541C20 ? 1 : (g >= 0x13541C27 && g <= 0x13541C2A) ? 2 : 3;
    if (A(2)) read_effect(e, A(2), 0xffffffff);
    if (e->type == 1) { if (!ff_x) ff_x = e; else if (!ff_y) ff_y = e; }
    struct comobj *eo = com_new(K_EFF, "Effect", e); W32(A(3), com_make(eo, "IDirectInputEffect")); return 0;
}
COM(IDirectInputDevice, GetForceFeedbackState) { W32(A(1), ff_paused ? 0x4 : 0x10); return 0; }   /* DIGFFS_PAUSED / STOPPED */
COM(IDirectInputDevice, SendForceFeedbackCommand) {   /* 1 RESET 2 STOPALL 4 PAUSE 8 CONTINUE 0x10 SETACTUATORSON 0x20 OFF */
    u32 c = A(1);
    if (c & 0x3) { if (ff_x) ff_x->playing = 0; if (ff_y) ff_y->playing = 0; }
    if (c & 0x4) ff_paused = 1; if (c & 0x8) ff_paused = 0;
    if (c & 0x10) ff_enabled = 1; if (c & 0x20) ff_enabled = 0;
    ff_update(); return 0;
}
#define EFF ((struct effect *)o->priv)
COM(IDirectInputEffect, SetParameters) { read_effect(EFF, A(1), A(2)); if (A(2) & 0x20000000 /*DIEP_START*/) EFF->playing = 1; ff_update(); return 0; }
COM(IDirectInputEffect, GetParameters) { return 0; }
COM(IDirectInputEffect, Start) { EFF->playing = 1; ff_update(); return 0; }
COM(IDirectInputEffect, Stop) { EFF->playing = 0; ff_update(); return 0; }
COM(IDirectInputEffect, GetEffectStatus) { W32(A(1), EFF->playing ? 1 : 0); return 0; }
COM(IDirectInputEffect, Download) { return 0; }
COM(IDirectInputEffect, Unload) { EFF->playing = 0; ff_update(); return 0; }

static float ff_force(struct effect *e) { return (e && e->playing) ? e->mag / 10000.f * e->gain / 10000.f : 0; }
static void ff_update(void) {
    static float px, py, lowenv; static u64 last_ns; static int logi = -1;
    if (logi < 0) logi = getenv("VIPER_FFLOG") != NULL;
    float fx = ff_force(ff_x), fy = ff_force(ff_y);
    u64 t = SDL_GetTicksNS(); float dt = last_ns ? (t - last_ns) * 1e-9f : 0.033f; last_ns = t; if (dt > 0.1f) dt = 0.1f;
    float jolt = sqrtf((fx - px) * (fx - px) + (fy - py) * (fy - py)); px = fx; py = fy;
    lowenv = fmaxf(jolt * 2.5f, lowenv * expf(-dt / 0.12f));       /* peak hold with ~120 ms decay */
    float low = fminf(lowenv, 1), high = fminf(sqrtf(fx * fx + fy * fy) * 0.35f, 1);
    if (!ff_enabled || ff_paused) low = high = 0;
    if (logi) { static int c; if (c++ % 15 == 0) fprintf(stderr, "[ff] fx=%+.3f fy=%+.3f jolt=%.3f -> low=%.2f high=%.2f\n", fx, fy, jolt, low, high); }
    if (pad) SDL_RumbleGamepad(pad, (Uint16)(low * 65535), (Uint16)(high * 65535), 250);
}
