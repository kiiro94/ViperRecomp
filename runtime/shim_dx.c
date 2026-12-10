/* DirectX entry points (DDRAW/DSOUND/DINPUT exports) -> COM objects from com.c */
#define _GNU_SOURCE
#include "com.h"
void raster_flush(void);

SHIM(DirectDrawCreate, 3) {          /* (GUID*, IDirectDraw**, outer) */
    if (A(0)) com_log_guid("DirectDrawCreate driver", A(0));
    struct comobj *o = com_new(K_DD, "DirectDraw", NULL);
    W32(A(1), com_make(o, "IDirectDraw"));
    return 0;
}
SHIM(DirectDrawEnumerateA, 2) {      /* (callback(GUID*, desc, name, ctx), ctx) */
    u32 d = gh_alloc(64, 1), n = gh_alloc(64, 1);
    strcpy(GS(d), "Primary Display Driver"); strcpy(GS(n), "display");
    guest_call(A(0), 4, 0, d, n, A(1));
    return 0;
}
SHIM(DirectSoundCreate, 3) {         /* (GUID*, IDirectSound**, outer) */
    struct comobj *o = com_new(K_DS, "DirectSound", NULL);
    W32(A(1), com_make(o, "IDirectSound"));
    return 0;
}
SHIM(DirectInputCreateA, 4) {        /* (hinst, version, IDirectInputA**, outer) */
    struct comobj *o = com_new(K_DI, "DirectInput", NULL);
    W32(A(2), com_make(o, "IDirectInputA"));
    return 0;
}

/* ======================= DirectDraw ======================= */
int dd_mode_w = 640, dd_mode_h = 480, dd_mode_bpp = 16;

static void fill_pf(u32 pf, const struct surf *s) {            /* DDPIXELFORMAT at guest address pf (32 bytes) */
    W32(pf, 32); W32(pf + 4, s->pfflags); W32(pf + 8, s->fourcc); W32(pf + 12, s->bpp);
    W32(pf + 16, s->rmask); W32(pf + 20, s->gmask); W32(pf + 24, s->bmask); W32(pf + 28, s->amask);
}
static void display_pf(struct surf *s, int bpp) {
    s->bpp = bpp; s->pfflags = 0x40;                              /* DDPF_RGB */
    if (bpp == 16) { s->rmask = 0xF800; s->gmask = 0x07E0; s->bmask = 0x001F; }
    else if (bpp == 32 || bpp == 24) { s->rmask = 0xFF0000; s->gmask = 0xFF00; s->bmask = 0xFF; }
    else { s->pfflags = 0x20 | 0x40 * 0; s->rmask = s->gmask = s->bmask = 0; }   /* 8 bit: DDPF_PALETTEINDEXED8 */
    if (bpp == 8) s->pfflags = 0x20;
}
static struct surf *S(struct comobj *o) { return (struct surf *)o->priv; }

/* every surface not yet collected (surf_gc) */
static struct comobj **all_surfs; static int nsurfs, capsurfs;
static struct comobj *new_surface(int w, int h, int bpp, u32 caps) {
    struct surf *s = calloc(1, sizeof *s);
    s->w = w; s->h = h; s->caps = caps; display_pf(s, bpp);
    s->pitch = (w * bpp / 8 + 3) & ~3;
    s->data = gh_alloc(s->pitch * h, 1);
    struct comobj *o = com_new(K_SURF, "Surface", s);
    if (nsurfs >= capsurfs) { capsurfs = capsurfs ? capsurfs * 2 : 1024; all_surfs = realloc(all_surfs, capsurfs * sizeof *all_surfs); }
    all_surfs[nsurfs++] = o;
    return o;
}
static struct comobj *dd_primary;
/* Surfaces the game has released (refcount 0) are collected when it builds a new primary surface, i.e. at a screen
 * change (race start, race end), when nothing of the old screen is in use any more: guest pixel memory, GPU
 * textures, rasterizer caches, the COM id and the texture handle. Kept: surfaces still referenced, everything
 * attached to them (flip chain, z-buffer: the game may release its own pointer to those while they are in use), and
 * the renderer's current target, unless they belong to the previous primary's flip chain. Before this nothing was
 * ever freed: about 30 MB of guest heap and 270 COM ids per race. */
static void surf_gc(void) {
    extern struct comobj *raster_root(void);
    u8 *live = calloc(nsurfs ? nsurfs : 1, 1), *old = calloc(nsurfs ? nsurfs : 1, 1);
    int changed = 1;
    struct comobj *root = raster_root();
    /* the previous primary and its flip chain: after a display mode change they are lost, as in DirectDraw; the game
     * keeps a reference to each old primary and never releases it (about 7 MB a race) */
    for (struct comobj *c = dd_primary; c; ) {
        int k = -1; for (int i = 0; i < nsurfs; i++) if (all_surfs[i] == c) k = i;
        if (k < 0 || old[k]) break;
        old[k] = 1; c = S(c)->back;
    }
    for (int i = 0; i < nsurfs; i++) if (!old[i] && (all_surfs[i]->refs > 0 || all_surfs[i] == root)) live[i] = 1;
    while (changed) {                                 /* attachments of live surfaces are live */
        changed = 0;
        for (int i = 0; i < nsurfs; i++) if (live[i]) {
            struct surf *s = S(all_surfs[i]);
            for (int j = 0; j < nsurfs; j++) if (!live[j] && !old[j] && (all_surfs[j] == s->back || all_surfs[j] == s->zbuf)) { live[j] = 1; changed = 1; }
        }
    }
    int n = 0, freed = 0; u64 bytes = 0;
    for (int i = 0; i < nsurfs; i++) {
        struct comobj *o = all_surfs[i];
        if (live[i]) { all_surfs[n++] = o; continue; }
        struct surf *s = S(o);
        extern void gpu_surf_free(struct surf *), raster_surf_free(struct comobj *), sdl_surf_free(struct surf *);
        gpu_surf_free(s); raster_surf_free(o); sdl_surf_free(s);
        if (o == dd_primary) dd_primary = NULL;
        bytes += (u64)s->pitch * s->h;
        gh_free(s->data); s->data = 0; s->w = s->h = 0; s->back = s->zbuf = NULL;
        com_forget(o); freed++;
    }
    nsurfs = n; free(live); free(old);
    extern u32 gh_top_get(void);
    if (freed) fprintf(stderr, "[dd] freed %d released surfaces (%llu KB), %d kept, heap %u MB\n", freed, (unsigned long long)(bytes >> 10), nsurfs, (gh_top_get() - 0x30000000u) >> 20);
}

COM(IDirectDraw, SetCooperativeLevel) { return 0; }
COM(IDirectDraw, SetDisplayMode) { dd_mode_w = A(1); dd_mode_h = A(2); dd_mode_bpp = A(3); fprintf(stderr, "[dd] SetDisplayMode %dx%dx%d\n", dd_mode_w, dd_mode_h, dd_mode_bpp); return 0; }
COM(IDirectDraw, RestoreDisplayMode) { return 0; }
COM(IDirectDraw, WaitForVerticalBlank) { return 0; }
COM(IDirectDraw, FlipToGDISurface) { return 0; }
COM(IDirectDraw, GetVerticalBlankStatus) { if (A(1)) W32(A(1), 1); return 0; }
COM(IDirectDraw, GetAvailableVidMem) { if (A(2)) W32(A(2), 32 << 20); if (A(3)) W32(A(3), 28 << 20); return 0; }
COM(IDirectDraw, GetMonitorFrequency) { W32(A(1), 60); return 0; }
COM(IDirectDraw, GetDisplayMode) {
    u32 d = A(1); memset(GS(d + 4), 0, 104); W32(d, 108); W32(d + 4, 0x1006 | 0x8); W32(d + 8, dd_mode_h); W32(d + 12, dd_mode_w);
    struct surf t = {0}; display_pf(&t, dd_mode_bpp); W32(d + 16, dd_mode_w * dd_mode_bpp / 8); fill_pf(d + 72, &t); return 0;
}
COM(IDirectDraw, GetCaps) {
    u32 drv = A(1), hel = A(2);
    for (int k = 0; k < 2; k++) {
        u32 c = k ? hel : drv; if (!c) continue;
        u32 sz = R32(c); memset(GS(c + 4), 0, sz > 4 ? sz - 4 : 0);
        if (k == 1) { W32(c + 4, 0x40 | 0x4000000 | 0x400000); continue; }          /* HEL: blt, colorfill, colorkey (software) */
        W32(c + 4, 0x1 | 0x40 | 0x4000000 | 0x400000 | 0x20000000 | 0x80000);        /* 3D, BLT, COLORFILL, COLORKEY, ... */
        W32(c + 12, 0x1 | 0x8 | 0x40);                                               /* colorkey caps: SRCBLT, DESTBLT?  (guess) */
        W32(c + 56, 0x100 | 0x200 | 0x400);                                          /* z-buffer depths 32/24/16 */
        W32(c + 60, 32 << 20); W32(c + 64, 28 << 20);                                /* video memory */
        if (sz >= 140) W32(c + 132, 0x1 | 0x40 | 0x200 | 0x400 | 0x1000 | 0x2000 | 0x4000);   /* surface caps (best guess) */
    }
    return 0;
}
COM(IDirectDraw, EnumDisplayModes) {          /* (flags, desc*, ctx, cb) */
    static const int modes[][3] = { {640, 480, 16}, {640, 480, 32}, {800, 600, 16}, {800, 600, 32}, {1024, 768, 16}, {1024, 768, 32}, {1280, 1024, 16}, {1280, 1024, 32} };
    u32 ctx = A(3), cb = A(4), d = gh_alloc(112, 1);
    for (unsigned i = 0; i < sizeof modes / sizeof *modes; i++) {
        memset(GS(d), 0, 108); W32(d, 108); W32(d + 4, 0x2 | 0x4 | 0x8 | 0x1000 | 0x40000);
        W32(d + 8, modes[i][1]); W32(d + 12, modes[i][0]); W32(d + 16, modes[i][0] * modes[i][2] / 8); W32(d + 24, 60);
        struct surf t = {0}; display_pf(&t, modes[i][2]); fill_pf(d + 72, &t);
        if (guest_call(cb, 2, d, ctx) != 1) break;
    }
    return 0;
}
/* the primary surface and its back buffers, in chain order (GPU: placeholder pixels may sit in any of them) */
int surf_chain(struct surf **out, int max) {
    int n = 0; struct comobj *c = dd_primary;
    while (c && n < max) { out[n++] = S(c); c = S(c)->back; if (c == dd_primary) break; }
    return n;
}
COM(IDirectDraw, CreateSurface) {             /* (DDSURFACEDESC*, IDirectDrawSurface**, outer) */
    u32 d = A(1), flags = R32(d + 4), caps = R32(d + 104);
    int w = (flags & 4) ? R32(d + 12) : dd_mode_w, h = (flags & 2) ? R32(d + 8) : dd_mode_h, bpp = dd_mode_bpp;
    struct comobj *so;
    if (caps & 0x200) {                                                    /* primary surface (+ flip chain) */
        extern void gpu_materialize_all(void); gpu_materialize_all();
        surf_gc();
        so = new_surface(dd_mode_w, dd_mode_h, dd_mode_bpp, caps); S(so)->is_primary = 1; dd_primary = so;
        int nb = (flags & 0x20) ? R32(d + 20) : 0; struct comobj *prev = so;
        for (int i = 0; i < nb; i++) { struct comobj *b = new_surface(dd_mode_w, dd_mode_h, dd_mode_bpp, 0x4 | 0x8 | 0x2000 | (caps & 0x4000)); S(prev)->back = b; prev = b; }
        fprintf(stderr, "[dd] primary surface %dx%dx%d, %d back buffer(s)\n", dd_mode_w, dd_mode_h, dd_mode_bpp, nb);
    } else if (caps & 0x20000) {                                           /* z-buffer (DDSCAPS_ZBUFFER) */
        int zb = (flags & 0x40) ? R32(d + 24) : 16;
        so = new_surface(w, h, zb, caps); S(so)->pfflags = 0x400; fprintf(stderr, "[dd] zbuffer %dx%dx%d\n", w, h, zb);
    } else {
        if ((flags & 0x1000)) {                                            /* explicit pixel format */
            u32 pf = d + 72; bpp = R32(pf + 12);
            so = new_surface(w, h, bpp ? bpp : 16, caps); struct surf *s = S(so);
            s->pfflags = R32(pf + 4); s->fourcc = R32(pf + 8); s->rmask = R32(pf + 16); s->gmask = R32(pf + 20); s->bmask = R32(pf + 24); s->amask = R32(pf + 28);
        } else so = new_surface(w, h, bpp, caps);
        fprintf(stderr, "[dd] surface %dx%d bpp=%d caps=%x pfflags=%x masks=%x/%x/%x/%x\n", w, h, S(so)->bpp, caps, S(so)->pfflags, S(so)->rmask, S(so)->gmask, S(so)->bmask, S(so)->amask);
    }
    W32(A(2), com_make(so, "IDirectDrawSurface"));
    return 0;
}
COM(IDirectDraw, CreatePalette) {             /* (flags, PALETTEENTRY*, IDirectDrawPalette**, outer) */
    u32 *ents = calloc(256, 4); if (A(2)) for (int i = 0; i < 256; i++) ents[i] = R32(A(2) + 4 * i);
    struct comobj *np = com_new(K_PAL, "Palette", ents); W32(A(3), com_make(np, "IDirectDrawPalette")); return 0;
}
COM(IDirectDraw, CreateClipper) { struct comobj *nc = com_new(K_CLIP, "Clipper", NULL); W32(A(2), com_make(nc, "IDirectDrawClipper")); return 0; }

COM(IDirectDrawPalette, SetEntries) { u32 *e = o->priv; for (u32 i = 0; i < A(3) && A(2) + i < 256; i++) e[A(2) + i] = R32(A(4) + 4 * i); return 0; }
COM(IDirectDrawPalette, GetEntries) { u32 *e = o->priv; for (u32 i = 0; i < A(3) && A(2) + i < 256; i++) W32(A(4) + 4 * i, e[A(2) + i]); return 0; }

COM(IDirectDrawSurface, GetAttachedSurface) {   /* (DDSCAPS*, IDirectDrawSurface**) */
    struct surf *s = S(o); u32 caps = R32(A(1));
    struct comobj *r = (caps & 0x4) ? s->back : (caps & 0x20000) ? s->zbuf : NULL;
    if (!r) { W32(A(2), 0); return 0x887600FFu; }
    W32(A(2), com_make(r, "IDirectDrawSurface")); return 0;
}
COM(IDirectDrawSurface, AddAttachedSurface) { struct surf *s = S(o); struct comobj *z = com_obj(A(1)); if (z && (S(z)->caps & 0x20000)) s->zbuf = z; else if (z) s->back = z; return 0; }
COM(IDirectDrawSurface, DeleteAttachedSurface) { return 0; }
static void surf_desc(struct surf *s, u32 d, int with_ptr) {
    u32 sz = R32(d); memset(GS(d + 4), 0, sz > 4 ? sz - 4 : 0);
    W32(d + 4, 0x1 | 0x2 | 0x4 | 0x8 | 0x1000); W32(d + 8, s->h); W32(d + 12, s->w); W32(d + 16, s->pitch);
    if (with_ptr) { W32(d + 4, R32(d + 4) | 0x800); W32(d + 36, s->data); }
    fill_pf(d + 72, s); W32(d + 104, s->caps);
}
COM(IDirectDrawSurface, GetSurfaceDesc) { surf_desc(S(o), A(1), 0); return 0; }
COM(IDirectDrawSurface, GetPixelFormat) { fill_pf(A(1), S(o)); return 0; }
COM(IDirectDrawSurface, GetCaps) { W32(A(1), S(o)->caps); return 0; }
COM(IDirectDrawSurface, Lock) { raster_flush();                 /* (RECT*, DDSURFACEDESC*, flags, hevent) */
    struct surf *s = S(o); surf_desc(s, A(2), 1);
    if (A(1)) { int x = (s32)R32(A(1)), y = (s32)R32(A(1) + 4); W32(A(2) + 36, s->data + y * s->pitch + x * s->bpp / 8); }
    s->locked++; return 0;
}
COM(IDirectDrawSurface, Unlock) { S(o)->locked--; S(o)->tdirty = 1; return 0; }
COM(IDirectDrawSurface, IsLost) { return 0; }
COM(IDirectDrawSurface, Restore) { return 0; }
COM(IDirectDrawSurface, GetBltStatus) { return 0; }
COM(IDirectDrawSurface, GetFlipStatus) { return 0; }
COM(IDirectDrawSurface, SetPalette) { S(o)->palette = com_obj(A(1)); return 0; }
COM(IDirectDrawSurface, GetPalette) { if (!S(o)->palette) { W32(A(1), 0); return 0x887600FFu; } W32(A(1), com_make(S(o)->palette, "IDirectDrawPalette")); return 0; }
COM(IDirectDrawSurface, SetClipper) { S(o)->clipper = com_obj(A(1)); return 0; }
COM(IDirectDrawSurface, GetClipper) { if (!S(o)->clipper) { W32(A(1), 0); return 0x887600FFu; } W32(A(1), com_make(S(o)->clipper, "IDirectDrawClipper")); return 0; }
COM(IDirectDrawSurface, SetColorKey) { raster_flush(); struct surf *s = S(o); s->tdirty = 1; if (A(2)) { s->ckey_lo = R32(A(2)); s->ckey_hi = R32(A(2) + 4); s->has_ckey = 1; } else s->has_ckey = 0; return 0; }
COM(IDirectDrawSurface, GetDC) { raster_flush(); return DDERR_UNSUPPORTED; }
COM(IDirectDrawSurface, ReleaseDC) { return 0; }
COM(IDirectDrawSurface, Flip) { raster_flush(); { extern void gyield(void); gyield(); }                 /* swap the pixel memory of front and back, keep object identities */
    struct surf *f = S(o); if (!f->back) return 0;
    struct surf *b = S(f->back); u32 t = f->data; f->data = b->data; b->data = t;
    extern struct surf *present_back; present_back = b;          /* the surface the frame was drawn into (GPU target) */
    extern void present_hook(struct surf *front); present_hook(f);
    present_back = NULL;
    return 0;
}
COM(IDirectDrawSurface, Blt) { raster_flush();                  /* (dstRECT*, srcSurface, srcRECT*, flags, DDBLTFX*) */
    S(o)->tdirty = 1;
    struct surf *d = S(o); u32 dr = A(1), sr = A(3), flags = A(4), fx = A(5);
    int dx = 0, dy = 0, dw = d->w, dh = d->h;
    if (dr) { dx = (s32)R32(dr); dy = (s32)R32(dr + 4); dw = (s32)R32(dr + 8) - dx; dh = (s32)R32(dr + 12) - dy; }
    if (dx < 0 || dy < 0 || dx + dw > d->w || dy + dh > d->h || dw <= 0 || dh <= 0) { if (dw > 0 && dh > 0) {} return 0; }
    int bp = d->bpp / 8;
    if (flags & 0x400) {                          /* DDBLT_COLORFILL */
        u32 c = R32(fx + 80);
        for (int y = 0; y < dh; y++) { u8 *p = G + d->data + (dy + y) * d->pitch + dx * bp; for (int x = 0; x < dw; x++) memcpy(p + x * bp, &c, bp); }
        return 0;
    }
    struct comobj *so = com_obj(A(2)); if (!so) return 0;
    struct surf *s = S(so); int sx = 0, sy = 0, sw = s->w, sh = s->h;
    extern void gpu_materialize(struct surf *); gpu_materialize(s);
    if (sr) { sx = (s32)R32(sr); sy = (s32)R32(sr + 4); sw = (s32)R32(sr + 8) - sx; sh = (s32)R32(sr + 12) - sy; }
    if (sx < 0 || sy < 0 || sx + sw > s->w || sy + sh > s->h || sw <= 0 || sh <= 0 || s->bpp != d->bpp) return 0;
    int key = (flags & 0x8000) && s->has_ckey;
    for (int y = 0; y < dh; y++) {
        u8 *dp = G + d->data + (dy + y) * d->pitch + dx * bp; u8 *sp = G + s->data + (sy + y * sh / dh) * s->pitch;
        for (int x = 0; x < dw; x++) {
            u8 *px = sp + (sx + x * sw / dw) * bp; u32 v = 0; memcpy(&v, px, bp);
            if (key && v >= s->ckey_lo && v <= s->ckey_hi) continue;
            memcpy(dp + x * bp, px, bp);
        }
    }
    return 0;
}
COM(IDirectDrawSurface, BltFast) { raster_flush();              /* (x, y, srcSurface, srcRECT*, trans) */
    S(o)->tdirty = 1;
    struct surf *d = S(o); struct comobj *so = com_obj(A(3)); if (!so) return 0; struct surf *s = S(so);
    extern void gpu_materialize(struct surf *); gpu_materialize(s);
    int x = A(1), y = A(2), sx = 0, sy = 0, sw = s->w, sh = s->h;
    if (A(4)) { sx = (s32)R32(A(4)); sy = (s32)R32(A(4) + 4); sw = (s32)R32(A(4) + 8) - sx; sh = (s32)R32(A(4) + 12) - sy; }
    if (x < 0 || y < 0 || x + sw > d->w || y + sh > d->h || s->bpp != d->bpp) return 0;
    int bp = d->bpp / 8, key = (A(5) & 0x1) && s->has_ckey;           /* DDBLTFAST_SRCCOLORKEY */
    for (int j = 0; j < sh; j++) for (int i = 0; i < sw; i++) {
        u8 *px = G + s->data + (sy + j) * s->pitch + (sx + i) * bp; u32 v = 0; memcpy(&v, px, bp);
        if (key && v >= s->ckey_lo && v <= s->ckey_hi) continue;
        memcpy(G + d->data + (y + j) * d->pitch + (x + i) * bp, px, bp);
    }
    return 0;
}
COM(IDirectDrawSurface, GetDDInterface) { return DDERR_UNSUPPORTED; }
#ifndef _WIN32
void __attribute__((weak)) present_hook(struct surf *front) { (void)front; }
#endif

/* DirectInput: see input.c */
/* DirectSound: see audio.c */
