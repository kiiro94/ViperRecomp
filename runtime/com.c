/* COM plumbing: interface tables (method names + stdcall arg counts), vtable construction, generic logging
 * handler, QueryInterface/AddRef/Release, and an override registry for real implementations. */
#define _GNU_SOURCE
#include "com.h"

struct meth { const char *name; int nargs; };
struct iface {
    const char *name, *family; const struct iface *base;
    const struct meth *own; int nown;
    u32 vtbl;                                     /* guest address, built lazily */
    int total; struct meth *all;                  /* flattened (base first) */
    com_fn *fn;                                   /* resolved overrides, per slot */
};
#define M(n, a) {#n, a}
#define NM(a) (int)(sizeof(a) / sizeof(a[0]))

static const struct meth m_unk[] = { M(QueryInterface, 3), M(AddRef, 1), M(Release, 1) };
static const struct meth m_dd[] = { M(Compact, 1), M(CreateClipper, 4), M(CreatePalette, 5), M(CreateSurface, 4), M(DuplicateSurface, 3),
    M(EnumDisplayModes, 5), M(EnumSurfaces, 5), M(FlipToGDISurface, 1), M(GetCaps, 3), M(GetDisplayMode, 2), M(GetFourCCCodes, 3),
    M(GetGDISurface, 2), M(GetMonitorFrequency, 2), M(GetScanLine, 2), M(GetVerticalBlankStatus, 2), M(Initialize, 2),
    M(RestoreDisplayMode, 1), M(SetCooperativeLevel, 3), M(SetDisplayMode, 4), M(WaitForVerticalBlank, 3) };
static const struct meth m_dd2[] = { M(Compact, 1), M(CreateClipper, 4), M(CreatePalette, 5), M(CreateSurface, 4), M(DuplicateSurface, 3),
    M(EnumDisplayModes, 5), M(EnumSurfaces, 5), M(FlipToGDISurface, 1), M(GetCaps, 3), M(GetDisplayMode, 2), M(GetFourCCCodes, 3),
    M(GetGDISurface, 2), M(GetMonitorFrequency, 2), M(GetScanLine, 2), M(GetVerticalBlankStatus, 2), M(Initialize, 2),
    M(RestoreDisplayMode, 1), M(SetCooperativeLevel, 3), M(SetDisplayMode, 6), M(WaitForVerticalBlank, 3), M(GetAvailableVidMem, 4) };
static const struct meth m_surf[] = { M(AddAttachedSurface, 2), M(AddOverlayDirtyRect, 2), M(Blt, 6), M(BltBatch, 4), M(BltFast, 6),
    M(DeleteAttachedSurface, 3), M(EnumAttachedSurfaces, 3), M(EnumOverlayZOrders, 4), M(Flip, 3), M(GetAttachedSurface, 3),
    M(GetBltStatus, 2), M(GetCaps, 2), M(GetClipper, 2), M(GetColorKey, 3), M(GetDC, 2), M(GetFlipStatus, 2), M(GetOverlayPosition, 3),
    M(GetPalette, 2), M(GetPixelFormat, 2), M(GetSurfaceDesc, 2), M(Initialize, 3), M(IsLost, 1), M(Lock, 5), M(ReleaseDC, 2),
    M(Restore, 1), M(SetClipper, 2), M(SetColorKey, 3), M(SetOverlayPosition, 3), M(SetPalette, 2), M(Unlock, 2), M(UpdateOverlay, 6),
    M(UpdateOverlayDisplay, 2), M(UpdateOverlayZOrder, 3) };
static const struct meth m_surf2[] = { M(GetDDInterface, 2), M(PageLock, 2), M(PageUnlock, 2) };
static const struct meth m_surf3[] = { M(SetSurfaceDesc, 3) };
static const struct meth m_pal[] = { M(GetCaps, 2), M(GetEntries, 5), M(Initialize, 4), M(SetEntries, 5) };
static const struct meth m_clip[] = { M(GetClipList, 4), M(GetHWnd, 2), M(Initialize, 3), M(IsClipListChanged, 2), M(SetClipList, 3), M(SetHWnd, 3) };
static const struct meth m_d3d2[] = { M(EnumDevices, 3), M(CreateLight, 3), M(CreateMaterial, 3), M(CreateViewport, 3), M(FindDevice, 3), M(CreateDevice, 4) };
static const struct meth m_dev2[] = { M(GetCaps, 3), M(SwapTextureHandles, 3), M(GetStats, 2), M(AddViewport, 2), M(DeleteViewport, 2),
    M(NextViewport, 4), M(EnumTextureFormats, 3), M(BeginScene, 1), M(EndScene, 1), M(GetDirect3D, 2), M(SetCurrentViewport, 2),
    M(GetCurrentViewport, 2), M(SetRenderTarget, 3), M(GetRenderTarget, 2), M(Begin, 4), M(BeginIndexed, 6), M(Vertex, 2), M(Index, 2),
    M(End, 2), M(GetRenderState, 3), M(SetRenderState, 3), M(GetLightState, 3), M(SetLightState, 3), M(SetTransform, 3),
    M(GetTransform, 3), M(MultiplyTransform, 3), M(DrawPrimitive, 6), M(DrawIndexedPrimitive, 8), M(SetClipStatus, 2), M(GetClipStatus, 2) };
static const struct meth m_tex2[] = { M(GetHandle, 3), M(PaletteChanged, 3), M(Load, 2) };
static const struct meth m_vp2[] = { M(Initialize, 2), M(GetViewport, 2), M(SetViewport, 2), M(TransformVertices, 5), M(LightElements, 3),
    M(SetBackground, 2), M(GetBackground, 3), M(SetBackgroundDepth, 2), M(GetBackgroundDepth, 3), M(Clear, 4), M(AddLight, 2),
    M(DeleteLight, 2), M(NextLight, 4), M(GetViewport2, 2), M(SetViewport2, 2) };
static const struct meth m_mat2[] = { M(SetMaterial, 2), M(GetMaterial, 2), M(GetHandle, 3) };
static const struct meth m_light[] = { M(Initialize, 2), M(SetLight, 2), M(GetLight, 2) };
static const struct meth m_ds[] = { M(CreateSoundBuffer, 4), M(GetCaps, 2), M(DuplicateSoundBuffer, 3), M(SetCooperativeLevel, 3),
    M(Compact, 1), M(GetSpeakerConfig, 2), M(SetSpeakerConfig, 2), M(Initialize, 2) };
static const struct meth m_dsb[] = { M(GetCaps, 2), M(GetCurrentPosition, 3), M(GetFormat, 4), M(GetVolume, 2), M(GetPan, 2),
    M(GetFrequency, 2), M(GetStatus, 2), M(Initialize, 3), M(Lock, 8), M(Play, 4), M(SetCurrentPosition, 2), M(SetFormat, 2),
    M(SetVolume, 2), M(SetPan, 2), M(SetFrequency, 2), M(Stop, 1), M(Unlock, 5), M(Restore, 1) };
static const struct meth m_di[] = { M(CreateDevice, 4), M(EnumDevices, 5), M(GetDeviceStatus, 2), M(RunControlPanel, 3), M(Initialize, 3) };
static const struct meth m_di2[] = { M(FindDevice, 4) };
static const struct meth m_did[] = { M(GetCapabilities, 2), M(EnumObjects, 4), M(GetProperty, 3), M(SetProperty, 3), M(Acquire, 1),
    M(Unacquire, 1), M(GetDeviceState, 3), M(GetDeviceData, 5), M(SetDataFormat, 2), M(SetEventNotification, 2), M(SetCooperativeLevel, 3),
    M(GetObjectInfo, 4), M(GetDeviceInfo, 2), M(RunControlPanel, 3), M(Initialize, 4) };
static const struct meth m_did2[] = { M(CreateEffect, 5), M(EnumEffects, 4), M(GetEffectInfo, 3), M(GetForceFeedbackState, 2),
    M(SendForceFeedbackCommand, 2), M(EnumCreatedEffectObjects, 4), M(Escape, 2), M(Poll, 1), M(SendDeviceData, 5) };
static const struct meth m_eff[] = { M(Initialize, 4), M(GetEffectGuid, 2), M(GetParameters, 3), M(SetParameters, 3), M(Start, 3), M(Stop, 1),
    M(GetEffectStatus, 2), M(Download, 1), M(Unload, 1), M(Escape, 2) };

static struct iface ifaces[] = {
    {"IUnknown", "IUnknown", NULL, m_unk, NM(m_unk)},
    {"IDirectDraw", "IDirectDraw", NULL, m_dd, NM(m_dd)},
    {"IDirectDraw2", "IDirectDraw", NULL, m_dd2, NM(m_dd2)},
    {"IDirectDrawSurface", "IDirectDrawSurface", NULL, m_surf, NM(m_surf)},
    {"IDirectDrawSurface2", "IDirectDrawSurface", &ifaces[3], m_surf2, NM(m_surf2)},
    {"IDirectDrawSurface3", "IDirectDrawSurface", &ifaces[4], m_surf3, NM(m_surf3)},
    {"IDirectDrawPalette", "IDirectDrawPalette", NULL, m_pal, NM(m_pal)},
    {"IDirectDrawClipper", "IDirectDrawClipper", NULL, m_clip, NM(m_clip)},
    {"IDirect3D2", "IDirect3D2", NULL, m_d3d2, NM(m_d3d2)},
    {"IDirect3DDevice2", "IDirect3DDevice2", NULL, m_dev2, NM(m_dev2)},
    {"IDirect3DTexture2", "IDirect3DTexture2", NULL, m_tex2, NM(m_tex2)},
    {"IDirect3DViewport2", "IDirect3DViewport2", NULL, m_vp2, NM(m_vp2)},
    {"IDirect3DMaterial2", "IDirect3DMaterial2", NULL, m_mat2, NM(m_mat2)},
    {"IDirect3DLight", "IDirect3DLight", NULL, m_light, NM(m_light)},
    {"IDirectSound", "IDirectSound", NULL, m_ds, NM(m_ds)},
    {"IDirectSoundBuffer", "IDirectSoundBuffer", NULL, m_dsb, NM(m_dsb)},
    {"IDirectInputA", "IDirectInput", NULL, m_di, NM(m_di)},
    {"IDirectInput2A", "IDirectInput", &ifaces[16], m_di2, NM(m_di2)},
    {"IDirectInputDeviceA", "IDirectInputDevice", NULL, m_did, NM(m_did)},
    {"IDirectInputDevice2A", "IDirectInputDevice", &ifaces[18], m_did2, NM(m_did2)},
    {"IDirectInputEffect", "IDirectInputEffect", NULL, m_eff, NM(m_eff)},
};
#define NIF NM(ifaces)

/* ---- overrides ---- */
static struct { const char *key; com_fn fn; } ovr[512]; static int novr;
void com_override(const char *key, com_fn fn) { ovr[novr].key = key; ovr[novr++].fn = fn; }
static com_fn find_override(const char *family, const char *m) {
    char key[160]; snprintf(key, sizeof key, "%s::%s", family, m);
    for (int i = 0; i < novr; i++) if (!strcmp(ovr[i].key, key)) return ovr[i].fn;
    return NULL;
}

/* ---- guest object blocks: [0]=vtbl ptr  [4]=magic/iface index  [8]=host comobj* (low 32 bits via table) ---- */
static struct comobj **objtab; static int nobjtab = 1, capobj;       /* id -> object; grows (was 4096 fixed and unchecked) */
static int *freeids; static int nfreeids, capfreeids;              /* slots of collected objects (com_forget) */
struct slotctx { struct iface *ifc; int idx; };

struct comobj *com_new(int kind, const char *name, void *priv) {
    struct comobj *o = calloc(1, sizeof *o); o->kind = kind; o->name = name; o->priv = priv; return o;
}
static struct iface *iface_by_name(const char *n) { for (int i = 0; i < (int)NIF; i++) if (!strcmp(ifaces[i].name, n)) return &ifaces[i]; return NULL; }
struct comobj *com_obj(u32 p) { u32 id = R32(p + 8); return id < (u32)nobjtab ? objtab[id] : NULL; }
/* o was collected: its interface pointers no longer resolve and its slot is reused */
void com_forget(struct comobj *o) {
    for (int i = 1; i < nobjtab; i++) if (objtab[i] == o) {
        objtab[i] = NULL;
        if (nfreeids >= capfreeids) { capfreeids = capfreeids ? capfreeids * 2 : 1024; freeids = realloc(freeids, capfreeids * sizeof *freeids); }
        freeids[nfreeids++] = i;
    }
}
const char *com_iface(u32 p) { u32 i = R32(p + 4); return i < NIF ? ifaces[i].name : "?"; }

static u32 generic(void *ctx);
static void build(struct iface *f) {
    if (f->vtbl) return;
    int tot = 0; const struct iface *chain[4]; int nc = 0;
    for (const struct iface *c = f; c; c = c->base) chain[nc++] = c;
    int unk = 3; tot = unk; for (int i = 0; i < nc; i++) tot += chain[i]->nown;
    f->all = calloc(tot, sizeof(struct meth)); f->total = tot;
    for (int i = 0; i < unk; i++) f->all[i] = m_unk[i];
    int k = unk;
    for (int c = nc - 1; c >= 0; c--) for (int i = 0; i < chain[c]->nown; i++) f->all[k++] = chain[c]->own[i];
    if (!strcmp(f->name, "IUnknown")) f->total = 3;
    f->vtbl = gh_alloc(4 * f->total, 1);
    f->fn = calloc(f->total, sizeof(com_fn));
    for (int i = 0; i < f->total; i++) {
        struct slotctx *sc = malloc(sizeof *sc); sc->ifc = f; sc->idx = i;
        char nm[96]; snprintf(nm, sizeof nm, "%s::%s", f->name, f->all[i].name);
        W32(f->vtbl + 4 * i, import_register_dynamic(strdup(nm), f->all[i].nargs, generic, sc));
        f->fn[i] = find_override(f->family, f->all[i].name);
    }
}

u32 com_make(struct comobj *o, const char *iface_name) {
    struct iface *f = iface_by_name(iface_name);
    if (!f) { fprintf(stderr, "com_make: unknown interface %s\n", iface_name); exit(76); }
    build(f);
    u32 id = 0;
    for (u32 i = 1; i < (u32)nobjtab; i++) if (objtab[i] == o) { id = i; break; }
    if (!id) {
        if (nfreeids) id = (u32)freeids[--nfreeids];
        else {
            if (nobjtab >= capobj) { capobj = capobj ? capobj * 2 : 4096; objtab = realloc(objtab, capobj * sizeof *objtab); }
            id = nobjtab++;
        }
        objtab[id] = o;
    }
    u32 p = gh_alloc(16, 1);
    W32(p, f->vtbl); W32(p + 4, (u32)(f - ifaces)); W32(p + 8, id);
    o->refs++;
    return p;
}

/* ---- IIDs we can hand out ---- */
struct iid { u8 b[16]; const char *name; };
#define G(d1, d2, d3, a, b, c, d, e, f, g, h) {(d1) & 0xff, (d1) >> 8 & 0xff, (d1) >> 16 & 0xff, (d1) >> 24, (d2) & 0xff, (d2) >> 8, (d3) & 0xff, (d3) >> 8, a, b, c, d, e, f, g, h}
static const struct iid iids[] = {
    {G(0x00000000, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46), "IUnknown"},
    {G(0x6C14DB80, 0xA733, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60), "IDirectDraw"},
    {G(0xB3A6F3E0, 0x2B43, 0x11CF, 0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56), "IDirectDraw2"},
    {G(0x6C14DB81, 0xA733, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60), "IDirectDrawSurface"},
    {G(0x57805885, 0x6EEC, 0x11CF, 0x94, 0x41, 0xA8, 0x23, 0x03, 0xC1, 0x0E, 0x27), "IDirectDrawSurface2"},
    {G(0xDA044E00, 0x69B2, 0x11D0, 0xA1, 0xD5, 0x00, 0xAA, 0x00, 0xB8, 0xDF, 0xBB), "IDirectDrawSurface3"},
    {G(0x6C14DB84, 0xA733, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60), "IDirectDrawPalette"},
    {G(0x6C14DB85, 0xA733, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60), "IDirectDrawClipper"},
    {G(0x6AAE1EC1, 0x662A, 0x11D0, 0x88, 0x9D, 0x00, 0xAA, 0x00, 0xBB, 0xB7, 0x6A), "IDirect3D2"},
    {G(0x93281501, 0x8CF8, 0x11D0, 0x89, 0xAB, 0x00, 0xA0, 0xC9, 0x05, 0x41, 0x29), "IDirect3DDevice2"},
    {G(0x93281502, 0x8CF8, 0x11D0, 0x89, 0xAB, 0x00, 0xA0, 0xC9, 0x05, 0x41, 0x29), "IDirect3DTexture2"},
    {G(0x279AFA83, 0x4981, 0x11CE, 0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60), "IDirectSound"},
    {G(0x89521360, 0xAA8A, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00), "IDirectInputA"},
    {G(0x5944E662, 0xAA8A, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00), "IDirectInput2A"},
    {G(0x5944E680, 0xC92E, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00), "IDirectInputDeviceA"},
    {G(0x5944E682, 0xC92E, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00), "IDirectInputDevice2A"},
    {G(0xE7E1F7C0, 0x88D2, 0x11D0, 0x9A, 0xD0, 0x00, 0xA0, 0xC9, 0xA0, 0x6E, 0x35), "IDirectInputEffect"},
};
const char *com_iid_name(u32 guest_iid) {
    for (unsigned i = 0; i < sizeof iids / sizeof *iids; i++) if (!memcmp(G + guest_iid, iids[i].b, 16)) return iids[i].name;
    return NULL;
}
void com_log_guid(const char *what, u32 g) {
    u8 *b = G + g;
    fprintf(stderr, "[com] %s GUID {%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}\n", what, *(u32 *)b, *(u16 *)(b + 4), *(u16 *)(b + 6), b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

/* ---- generic handler for every vtable slot ---- */
static u32 generic(void *ctx) {
    struct slotctx *sc = ctx; struct iface *f = sc->ifc; const struct meth *m = &f->all[sc->idx];
    u32 self = A(0);
    struct comobj *o = com_obj(self);
    if (trace_imports) {
        fprintf(stderr, "[com] %s::%s(this=%x", f->name, m->name, self);
        for (int i = 1; i < m->nargs && i < 9; i++) fprintf(stderr, ", %x", A(i));
        fprintf(stderr, ")\n");
    }
    if (!o) { fprintf(stderr, "[com] call on dead/invalid interface pointer %x (%s::%s)\n", self, f->name, m->name); exit(77); }
    if (f->fn[sc->idx]) return f->fn[sc->idx](o, self);
    switch (sc->idx) {
    case 0: {   /* QueryInterface */
        const char *n = com_iid_name(A(1));
        if (!n) { com_log_guid("QueryInterface of unknown", A(1)); W32(A(2), 0); return E_NOINTERFACE; }
        struct iface *t = iface_by_name(n);
        if (!strcmp(n, "IUnknown")) t = f;
        /* only hand out interfaces from the same family tree (a DD object can't become a surface) */
        W32(A(2), com_make(o, t->name));
        return 0;
    }
    case 1: o->refs++; return o->refs;
    case 2: o->refs--; if (o->refs < 0) o->refs = 0; return o->refs;     /* objects are never freed in the stub phase */
    }
    if (trace_imports) fprintf(stderr, "[com]   (unimplemented, returning DD_OK)\n");
    return 0;
}
