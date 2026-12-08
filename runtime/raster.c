/* Software Direct3D (DX5 "DrawPrimitive" API) rasterizer: transform, near/far clip, perspective-correct textured
 * gouraud triangles into the DirectDraw render target with a 16-bit z-buffer, colour key, alpha test/blend, fog.
 * Single device assumed (the game creates one). */
#define _GNU_SOURCE
#include "com.h"
#include <math.h>

struct dev_head { struct comobj *target; };

/* ---------------- state ---------------- */
static u32 rs[256];                                   /* render states */
static float mat_world[16], mat_view[16], mat_proj[16], mat_wvp[16];
static int wvp_dirty = 1;
static struct { int x, y, w, h; float cx, cy, cw, ch, minz, maxz; } vp = {0, 0, 640, 480, -1, 1, 2, 2, 0, 1};
static struct comobj *tex_by_handle[4096]; static u32 next_tex_handle = 1;
static float mat_by_handle[256][4]; static u32 next_mat_handle = 1;    /* diffuse rgba of materials, for viewport background */
static u32 bg_material;
static struct comobj *cur_target;

static void ident(float *m) { memset(m, 0, 64); m[0] = m[5] = m[10] = m[15] = 1; }
__attribute__((constructor)) static void init_state(void) {
    ident(mat_world); ident(mat_view); ident(mat_proj);
    rs[7] = 1; rs[0xe] = 1; rs[0x17] = 4; rs[0x16] = 3; rs[0x15] = 2; rs[0x13] = 2; rs[0x14] = 1; rs[9] = 2; rs[0x19] = 8; rs[4] = 1;
}
static void mul44(float *r, const float *a, const float *b) {      /* r = a * b (row-vector convention) */
    float t[16];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) t[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
    memcpy(r, t, 64);
}
static void rdmat(u32 p, float *m) { memcpy(m, G + p, 64); }

/* ---------------- pixel formats ---------------- */
struct pf { int rs, rb, gs, gb, bs, bb, as, ab; };        /* shift and bit count per channel */
static void mask_info(u32 m, int *sh, int *bits) { *sh = 0; *bits = 0; if (!m) return; while (!(m & 1)) { m >>= 1; (*sh)++; } while (m & 1) { m >>= 1; (*bits)++; } }
static struct pf pf_of(struct surf *s) { struct pf p; mask_info(s->rmask, &p.rs, &p.rb); mask_info(s->gmask, &p.gs, &p.gb); mask_info(s->bmask, &p.bs, &p.bb); mask_info(s->amask, &p.as, &p.ab); return p; }
static inline int expand(u32 v, int bits) { if (!bits) return 255; v &= (1u << bits) - 1; return bits >= 8 ? (int)(v >> (bits - 8)) : (int)((v << (8 - bits)) | (v >> (2 * bits - 8 > 0 ? 2 * bits - 8 : 0))) & 255; }
static inline void unpack(u32 v, const struct pf *p, int *r, int *g, int *b, int *a) {
    *r = expand(v >> p->rs, p->rb); *g = expand(v >> p->gs, p->gb); *b = expand(v >> p->bs, p->bb); *a = p->ab ? expand(v >> p->as, p->ab) : 255;
}
static inline u32 pack(int r, int g, int b, const struct pf *p) {
    return ((u32)(r >> (8 - p->rb)) << p->rs) | ((u32)(g >> (8 - p->gb)) << p->gs) | ((u32)(b >> (8 - p->bb)) << p->bs);
}

/* ---------------- vertices ---------------- */
struct vtx { float x, y, z, w; float r, g, b, a, sr, sg, sb, fog; float u, v; };   /* clip space */
struct svx { float x, y, z, iw; float r, g, b, a, sr, sg, sb, fog; float uw, vw; };  /* screen space, attributes / w where needed */

static inline void col(u32 c, float *r, float *g, float *b, float *a) { *a = (c >> 24) / 255.f; *r = ((c >> 16) & 255) / 255.f; *g = ((c >> 8) & 255) / 255.f; *b = (c & 255) / 255.f; }

static int vsize(int vt) { return 32; }               /* D3DVERTEX, D3DLVERTEX, D3DTLVERTEX are all 32 bytes */
static int pretransformed;
static void load_vtx(u32 p, int vt, struct vtx *o) {
    float *f = (float *)(G + p);
    if (vt == 3) {                                    /* TLVERTEX: sx sy sz rhw color specular tu tv */
        o->x = f[0]; o->y = f[1]; o->z = f[2]; o->w = f[3];
        col(R32(p + 16), &o->r, &o->g, &o->b, &o->a); float sa; col(R32(p + 20), &o->sr, &o->sg, &o->sb, &sa); o->fog = sa;
        o->u = f[6]; o->v = f[7]; return;
    }
    if (wvp_dirty) { float t[16]; mul44(t, mat_world, mat_view); mul44(mat_wvp, t, mat_proj); wvp_dirty = 0; }
    float x = f[0], y = f[1], z = f[2], *m = mat_wvp;
    o->x = x * m[0] + y * m[4] + z * m[8] + m[12]; o->y = x * m[1] + y * m[5] + z * m[9] + m[13];
    o->z = x * m[2] + y * m[6] + z * m[10] + m[14]; o->w = x * m[3] + y * m[7] + z * m[11] + m[15];
    if (vt == 2) { col(R32(p + 16), &o->r, &o->g, &o->b, &o->a); float sa; col(R32(p + 20), &o->sr, &o->sg, &o->sb, &sa); o->fog = sa; }
    else { o->r = o->g = o->b = o->a = 1; o->sr = o->sg = o->sb = 0; o->fog = 1; }   /* D3DVERTEX: lighting not implemented yet */
    o->u = f[6]; o->v = f[7];
}

/* ---------------- render target / textures ---------------- */
static struct surf *T, *Z; static struct pf tpf;
static struct surf *tex; static struct pf xpf; static int tex_key;

static void begin_draw(void) {
    T = cur_target ? (struct surf *)cur_target->priv : NULL;
    Z = (T && T->zbuf) ? (struct surf *)T->zbuf->priv : NULL;
    if (T) tpf = pf_of(T);
    u32 h = rs[1]; tex = (h && h < 4096 && tex_by_handle[h]) ? (struct surf *)tex_by_handle[h]->priv : NULL;
    if (tex) { xpf = pf_of(tex); tex_key = tex->has_ckey && rs[0x29]; }
}
static void capture_state(void);
static int st_fresh;

static inline int depth_test(int func, u32 z, u32 old) {
    switch (func) { case 1: return 0; case 2: return z < old; case 3: return z == old; case 4: return z <= old; case 5: return z > old; case 6: return z != old; case 7: return z >= old; default: return 1; }
}
static inline int cmp(int func, int a, int ref) { return depth_test(func, (u32)a, (u32)ref); }

static inline int blendf(int mode, float sa, float da, float *out_rgb_factor) { (void)mode; (void)sa; (void)da; (void)out_rgb_factor; return 0; }
static inline float factor(int mode, float sa, float da, const float *sc, const float *dc, int ch) {
    switch (mode) {
    case 1: return 0; case 2: return 1; case 3: return sc[ch]; case 4: return 1 - sc[ch]; case 5: return sa; case 6: return 1 - sa;
    case 7: return da; case 8: return 1 - da; case 9: return dc[ch]; case 10: return 1 - dc[ch]; case 11: return fminf(sa, 1 - da);
    case 12: return sa; case 13: return 1 - sa;       /* BOTHSRCALPHA / BOTHINVSRCALPHA (dest uses the inverse) */
    default: return 1;
    }
}

static inline int ffloor(float x) { int i = (int)x; return i - (x < (float)i); }
static inline int clamp255(float v) { int i = (int)(v * 255.f + .5f); return i < 0 ? 0 : i > 255 ? 255 : i; }

static void tex_prepare(struct surf *t) {
    if (t->tcache && !t->tdirty) return;
    size_t n = (size_t)t->w * t->h;
    if (!t->tcache) { t->tcache = malloc(n * 4); t->tkey = malloc(n); }
    struct pf p = pf_of(t);
    for (int y = 0; y < t->h; y++) for (int x = 0; x < t->w; x++) {
        u32 raw = t->bpp == 16 ? R16(t->data + y * t->pitch + x * 2) : R32(t->data + y * t->pitch + x * 4);
        int r, g, b, a; unpack(raw, &p, &r, &g, &b, &a);
        t->tcache[y * t->w + x] = ((u32)a << 24) | (r << 16) | (g << 8) | b;
        t->tkey[y * t->w + x] = t->has_ckey && raw >= t->ckey_lo && raw <= t->ckey_hi;
    }
    t->tdirty = 0;
}


#include <pthread.h>
#include <unistd.h>
struct rstate {
    struct surf *T, *Z; struct pf tpf; u32 *tc; u8 *tk; int tw, th, tpow2, tex_alpha, filter;
    int zen, zw, zfunc, ablend, sbl, dbl, atest, afunc, aref, tblend, spec, fogon, wrapu, wrapv, gour, cull, is565, bp;
    float fr, fg, fb; int clx0, cly0, clx1, cly1;
};
static struct rstate cur_st;
static void capture_state(void) {
    struct rstate *S = &cur_st; memset(S, 0, sizeof *S);
    S->T = T; S->Z = Z; if (!T) return; S->tpf = tpf;
    if (tex) { tex_prepare(tex); S->tc = tex->tcache; S->tk = tex_key ? tex->tkey : NULL; S->tw = tex->w; S->th = tex->h;
               S->tpow2 = !(tex->w & (tex->w - 1)) && !(tex->h & (tex->h - 1)); S->tex_alpha = xpf.ab != 0;
               static int fmode = -2; if (fmode == -2) { const char *e = getenv("VIPER_FILTER"); fmode = e ? atoi(e) : -1; }
               S->filter = fmode >= 0 ? fmode : (rs[0x11] != 1 && rs[0x11] != 0) || (rs[0x12] != 1 && rs[0x12] != 0 && rs[0x12] != 3); }
    S->zen = rs[7] && Z; S->zw = rs[0xe] && Z; S->zfunc = rs[0x17];
    S->ablend = rs[0x1b]; S->sbl = rs[0x13]; S->dbl = rs[0x14]; S->atest = rs[0xf]; S->afunc = rs[0x19]; S->aref = rs[0x18];
    if (S->sbl == 12) S->dbl = 6; if (S->sbl == 13) { S->sbl = 6; S->dbl = 5; }
    S->tblend = rs[0x15]; S->spec = rs[0x1d]; S->fogon = rs[0x1c]; S->gour = rs[9] != 1; S->cull = rs[0x16];
    S->fr = ((rs[0x22] >> 16) & 255) / 255.f; S->fg = ((rs[0x22] >> 8) & 255) / 255.f; S->fb = (rs[0x22] & 255) / 255.f;
    S->wrapu = rs[0x2c] != 3; S->wrapv = rs[0x2d] != 3;
    S->bp = T->bpp / 8; S->is565 = S->bp == 2 && tpf.rs == 11 && tpf.gb == 6 && tpf.bb == 5;
    S->clx0 = vp.x > 0 ? vp.x : 0; S->cly0 = vp.y > 0 ? vp.y : 0;
    S->clx1 = vp.x + vp.w < T->w ? vp.x + vp.w : T->w; S->cly1 = vp.y + vp.h < T->h ? vp.y + vp.h : T->h;
}
enum { AZ, AIW, AU, AV, AR, AG, AB, AA, ASR, ASG, ASB, AF, NATTR };
static void raster_tri_band(const struct rstate *S, const struct svx *a, const struct svx *b, const struct svx *c, int yb, int ye) {
    struct surf *T = S->T, *Z = S->Z; const struct pf tpf = S->tpf;
    float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
    if (area == 0 || !isfinite(area)) return;
    int cull = S->cull;                              /* 1 none, 2 CW, 3 CCW (screen y points down) */
    if ((cull == 2 && area > 0) || (cull == 3 && area < 0)) return;
    float fminx = fminf(a->x, fminf(b->x, c->x)), fmaxx = fmaxf(a->x, fmaxf(b->x, c->x));
    float fminy = fminf(a->y, fminf(b->y, c->y)), fmaxy = fmaxf(a->y, fmaxf(b->y, c->y));
    int clx0 = S->clx0, cly0 = S->cly0 > yb ? S->cly0 : yb, clx1 = S->clx1, cly1 = S->cly1 < ye ? S->cly1 : ye;
    if (cly0 >= cly1) return;
    if (fmaxx < clx0 || fminx > clx1 || fmaxy < cly0 || fminy > cly1) return;
    int miny = ffloor(fminy) < cly0 ? cly0 : ffloor(fminy), maxy = (int)ceilf(fmaxy) > cly1 ? cly1 : (int)ceilf(fmaxy);
    float inv = 1.f / area;
    /* barycentric planes: w0 = k0 + x0*px + y0*py, w1 likewise, w2 = 1 - w0 - w1 */
    float e0k = (b->x * c->y - b->y * c->x) * inv, e0x = (b->y - c->y) * inv, e0y = (c->x - b->x) * inv;
    float e1k = (c->x * a->y - c->y * a->x) * inv, e1x = (c->y - a->y) * inv, e1y = (a->x - c->x) * inv;
    float e2k = 1 - e0k - e1k, e2x = -e0x - e1x, e2y = -e0y - e1y;
    /* attribute planes */
    const float *pa = &a->x + 2, *pb = &b->x + 2, *pc = &c->x + 2;   /* z, iw, r.. -> reorder below */
    float va[NATTR] = {a->z, a->iw, a->uw, a->vw, a->r, a->g, a->b, a->a, a->sr, a->sg, a->sb, a->fog};
    float vb[NATTR] = {b->z, b->iw, b->uw, b->vw, b->r, b->g, b->b, b->a, b->sr, b->sg, b->sb, b->fog};
    float vc[NATTR] = {c->z, c->iw, c->uw, c->vw, c->r, c->g, c->b, c->a, c->sr, c->sg, c->sb, c->fog};
    (void)pa; (void)pb; (void)pc;
    int gour = S->gour;
    if (!gour) for (int i = AR; i < NATTR; i++) vb[i] = vc[i] = va[i];   /* flat: first vertex */
    float ak[NATTR], ax[NATTR], ay[NATTR];
    for (int i = 0; i < NATTR; i++) {
        float d0 = va[i] - vc[i], d1 = vb[i] - vc[i];
        ak[i] = vc[i] + e0k * d0 + e1k * d1; ax[i] = e0x * d0 + e1x * d1; ay[i] = e0y * d0 + e1y * d1;
    }
    int zen = S->zen, zw = S->zw, zfunc = S->zfunc, ablend = S->ablend, sbl = S->sbl, dbl = S->dbl, atest = S->atest, afunc = S->afunc, aref = S->aref;
    int tblend = S->tblend, spec = S->spec, fogon = S->fogon, wrapu = S->wrapu, wrapv = S->wrapv, bp = S->bp, is565 = S->is565;
    float fr = S->fr, fg = S->fg, fb = S->fb;
    u32 *tc = S->tc; u8 *tk = S->tk; int tw = S->tw, th = S->th, tpow2 = S->tpow2, tex_alpha = S->tex_alpha, filter = S->filter;
    const float eps = 1e-5f;
    for (int y = miny; y < maxy; y++) {
        float py = y + 0.5f;
        /* span: intersect the three half-planes along this row */
        float xl = (float)clx0, xr = (float)clx1 - 1;
        float ek[3] = {e0k + e0y * py + eps, e1k + e1y * py + eps, e2k + e2y * py + eps}, ex[3] = {e0x, e1x, e2x};
        int empty = 0;
        for (int i = 0; i < 3; i++) {
            if (ex[i] > 0) { float t = -ek[i] / ex[i] - 0.5f; if (t > xl) xl = t; }
            else if (ex[i] < 0) { float t = -ek[i] / ex[i] - 0.5f; if (t < xr) xr = t; }
            else if (ek[i] < 0) { empty = 1; break; }
        }
        if (empty) continue;
        int x0 = (int)ceilf(xl), x1 = ffloor(xr);
        if (x0 < clx0) x0 = clx0; if (x1 > clx1 - 1) x1 = clx1 - 1;
        if (x0 > x1) continue;
        float at[NATTR];
        for (int i = 0; i < NATTR; i++) at[i] = ak[i] + ax[i] * (x0 + 0.5f) + ay[i] * py;
        u8 *row = G + T->data + y * T->pitch;
        u16 *zrow = Z ? (u16 *)(G + Z->data + y * Z->pitch) : NULL;
        for (int x = x0; x <= x1; x++, ({ for (int i = 0; i < NATTR; i++) at[i] += ax[i]; })) {
            u32 zv = 0;
            if (zrow) {
                float z = at[AZ]; z = z < 0 ? 0 : z > 1 ? 1 : z; zv = (u32)(z * 65535.f);
                if (zen && !depth_test(zfunc, zv, zrow[x])) continue;
            }
            float r = at[AR], g = at[AG], bb = at[AB], al = at[AA];
            if (tc) {
                float ww = 1.f / at[AIW];
                float ftr, ftg, ftb, fta;
#define WRAPX(tx) (tpow2 && wrapu ? (tx) & (tw - 1) : wrapu ? (((tx) % tw) + tw) % tw : (tx) < 0 ? 0 : (tx) >= tw ? tw - 1 : (tx))
#define WRAPY(ty) (tpow2 && wrapv ? (ty) & (th - 1) : wrapv ? (((ty) % th) + th) % th : (ty) < 0 ? 0 : (ty) >= th ? th - 1 : (ty))
                if (filter) {
                    float fu = at[AU] * ww * tw - 0.5f, fv = at[AV] * ww * th - 0.5f;
                    int ix = ffloor(fu), iy = ffloor(fv); float dx = fu - ix, dy = fv - iy;
                    int x0 = WRAPX(ix), x1 = WRAPX(ix + 1), y0 = WRAPY(iy), y1 = WRAPY(iy + 1);
                    int idx[4] = {y0 * tw + x0, y0 * tw + x1, y1 * tw + x0, y1 * tw + x1};
                    float wt[4] = {(1 - dx) * (1 - dy), dx * (1 - dy), (1 - dx) * dy, dx * dy};
                    float sr2 = 0, sg2 = 0, sb2 = 0, sa2 = 0, sw = 0;
                    for (int k = 0; k < 4; k++) {
                        if (tk && tk[idx[k]]) continue;                   /* keyed texels drop out of the filter */
                        u32 t = tc[idx[k]]; float w = wt[k];
                        sr2 += ((t >> 16) & 255) * w; sg2 += ((t >> 8) & 255) * w; sb2 += (t & 255) * w; sa2 += (t >> 24) * w; sw += w;
                    }
                    if (sw < 0.5f) continue;                              /* mostly transparent here: discard like the key */
                    float inv = 1.f / (255.f * sw);
                    ftr = sr2 * inv; ftg = sg2 * inv; ftb = sb2 * inv; fta = sa2 * inv;
                } else {
                    int tx = ffloor(at[AU] * ww * tw), ty = ffloor(at[AV] * ww * th);
                    tx = WRAPX(tx); ty = WRAPY(ty);
                    int ti = ty * tw + tx;
                    if (tk && tk[ti]) continue;
                    u32 t = tc[ti];
                    ftr = ((t >> 16) & 255) * (1 / 255.f); ftg = ((t >> 8) & 255) * (1 / 255.f); ftb = (t & 255) * (1 / 255.f); fta = (t >> 24) * (1 / 255.f);
                }
                switch (tblend) {
                case 1: r = ftr; g = ftg; bb = ftb; al = fta; break;                           /* DECAL */
                case 3: case 6: r = ftr; g = ftg; bb = ftb; if (tex_alpha) al = fta; break;    /* DECALALPHA / COPY */
                case 2: r *= ftr; g *= ftg; bb *= ftb; if (tex_alpha) al = fta; break;         /* MODULATE */
                default: r *= ftr; g *= ftg; bb *= ftb; al *= fta; break;                      /* MODULATEALPHA */
                }
            }
            if (spec) { r += at[ASR]; g += at[ASG]; bb += at[ASB]; }
            if (fogon) { float f = at[AF]; f = f < 0 ? 0 : f > 1 ? 1 : f; r = r * f + fr * (1 - f); g = g * f + fg * (1 - f); bb = bb * f + fb * (1 - f); }
            if (atest && !cmp(afunc, clamp255(al), aref)) continue;
            u8 *dp = row + x * bp;
            if (ablend) {
                u32 old = bp == 2 ? *(u16 *)dp : *(u32 *)dp; int orr, og, ob, oa; unpack(old, &tpf, &orr, &og, &ob, &oa);
                float sc[3] = {r, g, bb}, dc[3] = {orr / 255.f, og / 255.f, ob / 255.f}, da = oa / 255.f;
                if (al < 0) al = 0; if (al > 1) al = 1;
                float out[3];
                for (int k = 0; k < 3; k++) out[k] = sc[k] * factor(sbl, al, da, sc, dc, k) + dc[k] * factor(dbl, al, da, sc, dc, k);
                r = out[0]; g = out[1]; bb = out[2];
            }
            int ir = clamp255(r), ig = clamp255(g), ib = clamp255(bb);
            if (is565) *(u16 *)dp = (u16)(((ir >> 3) << 11) | ((ig >> 2) << 5) | (ib >> 3));
            else { u32 pv2 = pack(ir, ig, ib, &tpf); if (bp == 2) *(u16 *)dp = pv2; else *(u32 *)dp = pv2; }
            if (zw) zrow[x] = zv;
        }
    }
}


/* ---------------- deferred, band-parallel rasterization ---------------- */
struct qtri { struct svx v[3]; int st; };
static struct qtri *tq; static size_t ntq, captq;
static struct rstate *sq; static size_t nsq, capsq;
static void raster_tri(const struct svx *a, const struct svx *b, const struct svx *c) {
    if (!T) return;
    if (st_fresh || !nsq) { if (nsq == capsq) sq = realloc(sq, (capsq = capsq ? capsq * 2 : 64) * sizeof *sq); sq[nsq++] = cur_st; st_fresh = 0; }
    if (ntq == captq) tq = realloc(tq, (captq = captq ? captq * 2 : 4096) * sizeof *tq);
    tq[ntq].v[0] = *a; tq[ntq].v[1] = *b; tq[ntq].v[2] = *c; tq[ntq].st = nsq - 1; ntq++;
}
#define BAND 16
static int nworkers; static pthread_t workers[64];
static pthread_mutex_t wm = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t wc = PTHREAD_COND_INITIALIZER, dc = PTHREAD_COND_INITIALIZER;
static unsigned gen; static int next_band, nbands, busy;
static void run_bands(void) {
    for (;;) {
        int bnd = __atomic_fetch_add(&next_band, 1, __ATOMIC_RELAXED);
        if (bnd >= nbands) break;
        int yb = bnd * BAND, ye = yb + BAND;
        for (size_t i = 0; i < ntq; i++) raster_tri_band(&sq[tq[i].st], &tq[i].v[0], &tq[i].v[1], &tq[i].v[2], yb, ye);
    }
}
static void *worker(void *arg) {
    (void)arg; unsigned seen = 0;
    for (;;) {
        pthread_mutex_lock(&wm); while (gen == seen) pthread_cond_wait(&wc, &wm); seen = gen; pthread_mutex_unlock(&wm);
        run_bands();
        pthread_mutex_lock(&wm); if (--busy == 0) pthread_cond_signal(&dc); pthread_mutex_unlock(&wm);
    }
    return NULL;
}
void raster_flush(void) {
    if (!ntq) return;
    if (!nworkers) {
        const char *e = getenv("VIPER_THREADS"); extern int plat_ncpu(void); long n = e ? atol(e) : plat_ncpu() - 1;
        if (n > 63) n = 63; if (n < 0) n = 0;
        for (long i = 0; i < n; i++) pthread_create(&workers[i], NULL, worker, NULL);
        nworkers = n ? n : -1;
    }
    int maxh = 0; for (size_t i = 0; i < nsq; i++) if (sq[i].T && sq[i].T->h > maxh) maxh = sq[i].T->h;
    nbands = (maxh + BAND - 1) / BAND; next_band = 0;
    if (nworkers > 0) {
        pthread_mutex_lock(&wm); busy = nworkers; gen++; pthread_cond_broadcast(&wc); pthread_mutex_unlock(&wm);
        run_bands();
        pthread_mutex_lock(&wm); while (busy) pthread_cond_wait(&dc, &wm); pthread_mutex_unlock(&wm);
    } else run_bands();
    ntq = 0; nsq = 0; st_fresh = 1;
}
/* clip (near z>=0, far z<=w) then project and rasterize */
static void lerpv(struct vtx *o, const struct vtx *a, const struct vtx *b, float t) {
    const float *pa = &a->x, *pb = &b->x; float *po = &o->x;
    for (int i = 0; i < 14; i++) po[i] = pa[i] + (pb[i] - pa[i]) * t;
}
static int clip_plane(struct vtx *in, int n, struct vtx *out, int far) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        struct vtx *a = &in[i], *b = &in[(i + 1) % n];
        float da = far ? a->w - a->z : a->z, db = far ? b->w - b->z : b->z;
        if (da >= 0) out[m++] = *a;
        if ((da >= 0) != (db >= 0)) { lerpv(&out[m], a, b, da / (da - db)); m++; }
    }
    return m;
}
static void project(const struct vtx *v, struct svx *s) {
    if (pretransformed) {
        s->x = v->x; s->y = v->y; s->z = v->z; s->iw = v->w;
    } else {
        float iw = 1.f / v->w;
        s->x = vp.x + (v->x * iw - vp.cx) * vp.w / vp.cw;
        s->y = vp.y + (vp.cy - v->y * iw) * vp.h / vp.ch;
        s->z = vp.minz + v->z * iw * (vp.maxz - vp.minz);
        s->iw = iw;
    }
    s->r = v->r; s->g = v->g; s->b = v->b; s->a = v->a; s->sr = v->sr; s->sg = v->sg; s->sb = v->sb; s->fog = v->fog;
    s->uw = v->u * s->iw; s->vw = v->v * s->iw;
}
static void draw_tri(struct vtx *a, struct vtx *b, struct vtx *c) {
    struct vtx p0[9] = {*a, *b, *c}, p1[9];
    int n = 3;
    if (!pretransformed) {
        n = clip_plane(p0, n, p1, 0); if (n < 3) return;
        n = clip_plane(p1, n, p0, 1); if (n < 3) return;
        for (int i = 0; i < n; i++) if (p0[i].w <= 1e-6f) return;
    }
    struct svx s[9];
    for (int i = 0; i < n; i++) project(&p0[i], &s[i]);
    for (int i = 1; i + 1 < n; i++) raster_tri(&s[0], &s[i], &s[i + 1]);
}

#include <time.h>
double prof_raster;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void draw_(int ptype, int vt, u32 verts, u32 nverts, u32 idx, u32 nidx);
static void draw(int ptype, int vt, u32 verts, u32 nverts, u32 idx, u32 nidx) { double t = now(); draw_(ptype, vt, verts, nverts, idx, nidx); prof_raster += now() - t; }
static void draw_(int ptype, int vt, u32 verts, u32 nverts, u32 idx, u32 nidx) {
    if (ptype < 4) return;                            /* points/lines: not drawn yet */
    begin_draw(); capture_state(); st_fresh = 1;
    pretransformed = vt == 3;
    u32 n = idx ? nidx : nverts;
    struct vtx cache[3];
#define V(i, out) load_vtx(verts + vsize(vt) * (idx ? R16(idx + 2 * (i)) : (i)), vt, out)
    if (ptype == 4) for (u32 i = 0; i + 2 < n; i += 3) { V(i, &cache[0]); V(i + 1, &cache[1]); V(i + 2, &cache[2]); draw_tri(&cache[0], &cache[1], &cache[2]); }
    else if (ptype == 5) for (u32 i = 0; i + 2 < n; i++) { V(i, &cache[0]); V(i + 1, &cache[1]); V(i + 2, &cache[2]); if (i & 1) draw_tri(&cache[1], &cache[0], &cache[2]); else draw_tri(&cache[0], &cache[1], &cache[2]); }
    else if (ptype == 6) for (u32 i = 1; i + 1 < n; i++) { V(0, &cache[0]); V(i, &cache[1]); V(i + 1, &cache[2]); draw_tri(&cache[0], &cache[1], &cache[2]); }
#undef V
}

/* ---------------- COM overrides ---------------- */
COM(IDirect3DDevice2, BeginScene) { cur_target = ((struct dev_head *)o->priv)->target; return 0; }
COM(IDirect3DDevice2, EndScene) { raster_flush(); return 0; }
COM(IDirect3DDevice2, SetRenderTarget) { raster_flush(); cur_target = com_obj(A(1)); ((struct dev_head *)o->priv)->target = cur_target; return 0; }
COM(IDirect3DDevice2, SetRenderState) { if (A(1) < 256) rs[A(1)] = A(2); return 0; }
COM(IDirect3DDevice2, GetRenderState) { W32(A(2), A(1) < 256 ? rs[A(1)] : 0); return 0; }
COM(IDirect3DDevice2, SetTransform) {
    float *m = A(1) == 1 ? mat_world : A(1) == 2 ? mat_view : A(1) == 3 ? mat_proj : NULL;
    if (m) { rdmat(A(2), m); wvp_dirty = 1; } return 0;
}
COM(IDirect3DDevice2, GetTransform) { float *m = A(1) == 1 ? mat_world : A(1) == 2 ? mat_view : mat_proj; memcpy(G + A(2), m, 64); return 0; }
COM(IDirect3DDevice2, MultiplyTransform) {
    float *m = A(1) == 1 ? mat_world : A(1) == 2 ? mat_view : A(1) == 3 ? mat_proj : NULL; float t[16];
    if (m) { rdmat(A(2), t); mul44(m, t, m); wvp_dirty = 1; } return 0;
}
COM(IDirect3DDevice2, DrawPrimitive) {         /* (ptype, vtype, verts, count, flags) */
    if (!cur_target) cur_target = ((struct dev_head *)o->priv)->target;
    draw(A(1), A(2), A(3), A(4), 0, 0); return 0;
}
COM(IDirect3DDevice2, DrawIndexedPrimitive) {  /* (ptype, vtype, verts, vcount, indices, icount, flags) */
    if (!cur_target) cur_target = ((struct dev_head *)o->priv)->target;
    draw(A(1), A(2), A(3), A(4), A(5), A(6)); return 0;
}

static void set_vp2(u32 p) {                   /* D3DVIEWPORT2 */
    vp.x = R32(p + 4); vp.y = R32(p + 8); vp.w = R32(p + 12); vp.h = R32(p + 16);
    float *f = (float *)(G + p + 20); vp.cx = f[0]; vp.cy = f[1]; vp.cw = f[2]; vp.ch = f[3]; vp.minz = f[4]; vp.maxz = f[5];
    if (vp.cw == 0) vp.cw = 2; if (vp.ch == 0) vp.ch = 2; if (vp.maxz == vp.minz) vp.maxz = 1;
}
COM(IDirect3DViewport2, SetViewport2) { set_vp2(A(1)); return 0; }
COM(IDirect3DViewport2, SetViewport) {         /* D3DVIEWPORT (v1): dwX dwY dwW dwH dvScaleX dvScaleY dvMaxX dvMaxY dvMinZ dvMaxZ */
    u32 p = A(1); vp.x = R32(p + 4); vp.y = R32(p + 8); vp.w = R32(p + 12); vp.h = R32(p + 16);
    float *f = (float *)(G + p + 20); vp.cx = -f[2]; vp.cy = f[3]; vp.cw = 2 * f[2]; vp.ch = 2 * f[3]; vp.minz = f[4]; vp.maxz = f[5];
    if (vp.cw == 0) { vp.cx = -1; vp.cw = 2; } if (vp.ch == 0) { vp.cy = 1; vp.ch = 2; } if (vp.maxz == vp.minz) vp.maxz = 1;
    return 0;
}
COM(IDirect3DViewport2, SetBackground) { bg_material = A(1); return 0; }
COM(IDirect3DViewport2, Clear) {               /* (count, D3DRECT*, flags: 1 target, 2 zbuffer) */
    raster_flush();
    struct surf *t = cur_target ? cur_target->priv : NULL;
    if (!t) { extern struct comobj *d3d_last_target; t = d3d_last_target ? d3d_last_target->priv : NULL; }
    if (!t) return 0;
    struct surf *z = t->zbuf ? t->zbuf->priv : NULL; struct pf p = pf_of(t);
    float *bg = bg_material < 256 ? mat_by_handle[bg_material] : mat_by_handle[0];
    u32 cpix = pack((int)(bg[0] * 255), (int)(bg[1] * 255), (int)(bg[2] * 255), &p);
    for (u32 i = 0; i < A(1); i++) {
        u32 r = A(2) + 16 * i; int x0 = R32(r), y0 = R32(r + 4), x1 = R32(r + 8), y1 = R32(r + 12);
        if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > t->w) x1 = t->w; if (y1 > t->h) y1 = t->h;
        for (int y = y0; y < y1; y++) {
            if (A(3) & 1) { u8 *d = G + t->data + y * t->pitch; for (int x = x0; x < x1; x++) { if (t->bpp == 16) ((u16 *)d)[x] = cpix; else ((u32 *)d)[x] = cpix; } }
            if ((A(3) & 2) && z) { u16 *zd = (u16 *)(G + z->data + y * z->pitch); for (int x = x0; x < x1; x++) zd[x] = 0xffff; }
        }
    }
    return 0;
}
struct comobj *d3d_last_target;

COM(IDirect3DMaterial2, SetMaterial) {         /* D3DMATERIAL: dwSize, diffuse rgba ... */
    float *f = (float *)(G + A(1) + 4); float *m = o->priv; memcpy(m, f, 16);
    u32 h = (u32)(uintptr_t)((float *)o->priv)[15]; if (h && h < 256) memcpy(mat_by_handle[h], f, 16);
    return 0;
}
COM(IDirect3DMaterial2, GetHandle) {
    float *m = o->priv; u32 h = (u32)m[15];
    if (!h) { h = next_mat_handle++ & 255; m[15] = (float)h; }
    memcpy(mat_by_handle[h], m, 16); W32(A(2), h); return 0;
}
COM(IDirect3DTexture2, GetHandle) {            /* (device, *handle): handle -> this surface */
    for (u32 i = 1; i < next_tex_handle; i++) if (tex_by_handle[i] == o) { W32(A(2), i); return 0; }
    u32 h = next_tex_handle++; if (h < 4096) tex_by_handle[h] = o; W32(A(2), h); return 0;
}
COM(IDirect3DTexture2, Load) {                 /* copy pixels (and colour key) from a source texture surface */
    raster_flush();
    struct surf *d = o->priv; struct comobj *so = com_obj(A(1)); if (!so) return 0; struct surf *s = so->priv;
    int rows = d->h < s->h ? d->h : s->h, bytes = (d->pitch < s->pitch ? d->pitch : s->pitch);
    for (int y = 0; y < rows; y++) memcpy(G + d->data + y * d->pitch, G + s->data + y * s->pitch, bytes);
    d->ckey_lo = s->ckey_lo; d->ckey_hi = s->ckey_hi; d->has_ckey = s->has_ckey; d->tdirty = 1;
    d->rmask = s->rmask; d->gmask = s->gmask; d->bmask = s->bmask; d->amask = s->amask; d->pfflags = s->pfflags;
    return 0;
}
