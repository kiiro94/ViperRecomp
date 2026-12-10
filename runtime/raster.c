/* Software Direct3D (DX5 "DrawPrimitive" API) rasterizer: transform, near/far clip, perspective-correct textured
 * gouraud triangles into the DirectDraw render target with a 16-bit z-buffer, colour key, alpha test/blend, fog.
 * Single device assumed (the game creates one). */
#define _GNU_SOURCE
#include "raster.h"
#include <math.h>

struct dev_head { struct comobj *target; };

/* ---------------- state ---------------- */
static u32 rs[256];                                   /* render states */
static float mat_world[16], mat_view[16], mat_proj[16], mat_wvp[16];
static int wvp_dirty = 1;
static struct { int x, y, w, h; float cx, cy, cw, ch, minz, maxz; } vp = {0, 0, 640, 480, -1, 1, 2, 2, 0, 1};
static struct comobj *tex_by_handle[4096]; static u32 next_tex_handle = 1;
static u32 free_handles[4096]; static int nfree_handles;     /* handles of collected textures */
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
    t->tdirty = 0; t->tver++;
}


#include <pthread.h>
#include <unistd.h>
static struct rstate cur_st;
static struct msbuf *ms_get(struct surf *t);
int raster_gpu_compare(void);
static int gpu_cmp_on(void) { static int v = -1; if (v < 0) v = getenv("VIPER_GPU_COMPARE") != NULL; return v; }
int raster_gpu_compare(void) { return gpu_cmp_on(); }
static void capture_state(void) {
    struct rstate *S = &cur_st; memset(S, 0, sizeof *S);
    S->T = T; S->Z = Z; if (!T) return; S->tpf = tpf;
    if (tex) { tex_prepare(tex); S->tex = tex; S->tc = tex->tcache; S->tk = tex_key ? tex->tkey : NULL; S->tw = tex->w; S->th = tex->h;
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
    S->ms = gpu_active() && !gpu_cmp_on() ? NULL : ms_get(T);   /* the GPU path does its own multisampling */
}
enum { AZ, AIW, AU, AV, AR, AG, AB, AA, ASR, ASG, ASB, AF, NATTR };

/* ---- per-pixel shading, shared by the plain and the multisampled paths ---- */
#define WRAPX(tx) (S->tpow2 && S->wrapu ? (tx) & (S->tw - 1) : S->wrapu ? (((tx) % S->tw) + S->tw) % S->tw : (tx) < 0 ? 0 : (tx) >= S->tw ? S->tw - 1 : (tx))
#define WRAPY(ty) (S->tpow2 && S->wrapv ? (ty) & (S->th - 1) : S->wrapv ? (((ty) % S->th) + S->th) % S->th : (ty) < 0 ? 0 : (ty) >= S->th ? S->th - 1 : (ty))
/* colour of the fragment with attributes `at`; 0 = discarded (colour key, alpha test) */
static inline __attribute__((always_inline)) int shade(const struct rstate *S, const float *at, float *o) {
    float r = at[AR], g = at[AG], bb = at[AB], al = at[AA];
    const u32 *tc = S->tc; const u8 *tk = S->tk; int tw = S->tw, th = S->th;
    if (tc) {
        float ww = 1.f / at[AIW];
        float ftr, ftg, ftb, fta;
        if (S->filter) {
            float fu = at[AU] * ww * tw - 0.5f, fv = at[AV] * ww * th - 0.5f;
            int ix = ffloor(fu), iy = ffloor(fv); float dx = fu - ix, dy = fv - iy;
            int x0 = WRAPX(ix), x1 = WRAPX(ix + 1), y0 = WRAPY(iy), y1 = WRAPY(iy + 1);
            int idx[4] = {y0 * tw + x0, y0 * tw + x1, y1 * tw + x0, y1 * tw + x1};
            if (!tk || !(tk[idx[0]] | tk[idx[1]] | tk[idx[2]] | tk[idx[3]])) {
                /* integer path: two 8-bit channels per 32-bit lerp (0x00FF00FF lanes), 8-bit weights */
                u32 wx = (u32)(dx * 256.f), wy = (u32)(dy * 256.f);
                u32 t0 = tc[idx[0]], t1 = tc[idx[1]], t2 = tc[idx[2]], t3 = tc[idx[3]];
#define LERP2(a, b, w) ((((a) * (256 - (w)) + (b) * (w) + 0x00800080u) >> 8) & 0x00FF00FFu)   /* a, b: 0x00XX00YY lanes, rounded */
                u32 rb = LERP2(LERP2(t0 & 0x00FF00FFu, t1 & 0x00FF00FFu, wx), LERP2(t2 & 0x00FF00FFu, t3 & 0x00FF00FFu, wx), wy);
                u32 gaf = LERP2(LERP2(t0 >> 8 & 0x00FF00FFu, t1 >> 8 & 0x00FF00FFu, wx), LERP2(t2 >> 8 & 0x00FF00FFu, t3 >> 8 & 0x00FF00FFu, wx), wy);
#undef LERP2
                const float k = 1 / 255.f;
                ftr = ((rb >> 16) & 255) * k; ftb = (rb & 255) * k; ftg = (gaf & 255) * k; fta = ((gaf >> 16) & 255) * k;
                goto filtered;
            }
            float wt[4] = {(1 - dx) * (1 - dy), dx * (1 - dy), (1 - dx) * dy, dx * dy};
            float sr2 = 0, sg2 = 0, sb2 = 0, sa2 = 0, sw = 0;
            for (int k = 0; k < 4; k++) {
                if (tk && tk[idx[k]]) continue;                   /* keyed texels drop out of the filter */
                u32 t = tc[idx[k]]; float w = wt[k];
                sr2 += ((t >> 16) & 255) * w; sg2 += ((t >> 8) & 255) * w; sb2 += (t & 255) * w; sa2 += (t >> 24) * w; sw += w;
            }
            if (sw < 0.5f) return 0;                              /* mostly transparent here: discard like the key */
            float inv = 1.f / (255.f * sw);
            ftr = sr2 * inv; ftg = sg2 * inv; ftb = sb2 * inv; fta = sa2 * inv;
        filtered:;
        } else {
            int tx = ffloor(at[AU] * ww * tw), ty = ffloor(at[AV] * ww * th);
            tx = WRAPX(tx); ty = WRAPY(ty);
            int ti = ty * tw + tx;
            if (tk && tk[ti]) return 0;
            u32 t = tc[ti];
            ftr = ((t >> 16) & 255) * (1 / 255.f); ftg = ((t >> 8) & 255) * (1 / 255.f); ftb = (t & 255) * (1 / 255.f); fta = (t >> 24) * (1 / 255.f);
        }
        switch (S->tblend) {
        case 1: r = ftr; g = ftg; bb = ftb; al = fta; break;                           /* DECAL */
        case 3: case 6: r = ftr; g = ftg; bb = ftb; if (S->tex_alpha) al = fta; break; /* DECALALPHA / COPY */
        case 2: r *= ftr; g *= ftg; bb *= ftb; if (S->tex_alpha) al = fta; break;      /* MODULATE */
        default: r *= ftr; g *= ftg; bb *= ftb; al *= fta; break;                      /* MODULATEALPHA */
        }
    }
    if (S->spec) { r += at[ASR]; g += at[ASG]; bb += at[ASB]; }
    if (S->fogon) { float f = at[AF]; f = f < 0 ? 0 : f > 1 ? 1 : f; r = r * f + S->fr * (1 - f); g = g * f + S->fg * (1 - f); bb = bb * f + S->fb * (1 - f); }
    if (S->atest && !cmp(S->afunc, clamp255(al), S->aref)) return 0;
    o[0] = r; o[1] = g; o[2] = bb; o[3] = al < 0 ? 0 : al > 1 ? 1 : al;
    return 1;
}
/* final pixel value for colour c over the current pixel value old */
static inline __attribute__((always_inline)) u32 outpix(const struct rstate *S, const float *c, u32 old) {
    float r = c[0], g = c[1], bb = c[2], al = c[3];
    if (S->ablend) {
        int orr, og, ob, oa; unpack(old, &S->tpf, &orr, &og, &ob, &oa);
        float sc[3] = {r, g, bb}, dc[3] = {orr / 255.f, og / 255.f, ob / 255.f}, da = oa / 255.f, out[3];
        for (int k = 0; k < 3; k++) out[k] = sc[k] * factor(S->sbl, al, da, sc, dc, k) + dc[k] * factor(S->dbl, al, da, sc, dc, k);
        r = out[0]; g = out[1]; bb = out[2];
    }
    int ir = clamp255(r), ig = clamp255(g), ib = clamp255(bb);
    if (S->is565) return ((ir >> 3) << 11) | ((ig >> 2) << 5) | (ib >> 3);
    return pack(ir, ig, ib, &S->tpf);
}

/* ---- multisampling (MSAA): coverage and depth per sample, shading once per pixel at its centre ----
 * Each 16-bit render target with MSAA on gets a host-side buffer of n colour + n depth samples per pixel. A pixel's colour
 * samples are loaded from the guest surface the first time a batch touches it (the game may have drawn there in 2D) and
 * averaged back into the surface when the batch is flushed, before the game can look at the surface. */
static int msaa_samples = 1;                           /* active sample count: 1 (off), 2, 4, 8 */
int raster_msaa_samples(void) { return msaa_samples; }
int msaa_want = 1;                                     /* requested by the settings; applied between batches */
struct msbuf { int w, h, n; u16 *c, *z; u32 *pgen; };
static u32 ms_gen = 1; static int ms_dbg;
static const float ms_pos[4][8][2] = {                 /* standard D3D sample positions, 1/16 pixel units from the centre */
    {{0, 0}},
    {{4, 4}, {-4, -4}},
    {{-2, -6}, {6, -2}, {-6, 2}, {2, 6}},
    {{1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}},
};
static int ms_log2(int n) { return n >= 8 ? 3 : n >= 4 ? 2 : n >= 2 ? 1 : 0; }
static void ms_free(struct surf *t) {
    struct msbuf *m = t->ms; if (!m) return;
    struct surf *z = t->zbuf ? t->zbuf->priv : NULL;         /* hand depth back to the guest z-buffer (sample 0) */
    if (z && z->w >= m->w && z->h >= m->h) for (int y = 0; y < m->h; y++) { u16 *zr = (u16 *)(G + z->data + y * z->pitch); for (int x = 0; x < m->w; x++) zr[x] = m->z[((size_t)y * m->w + x) * m->n]; }
    free(m->c); free(m->z); free(m->pgen); free(m); t->ms = NULL;
}
static struct msbuf *ms_get(struct surf *t) {
    struct msbuf *m = t->ms;
    if (msaa_samples < 2 || t->bpp != 16) { if (m) ms_free(t); return NULL; }
    if (m && (m->n != msaa_samples || m->w != t->w || m->h != t->h)) { ms_free(t); m = NULL; }
    if (m) return m;
    m = calloc(1, sizeof *m); m->w = t->w; m->h = t->h; m->n = msaa_samples;
    size_t np = (size_t)t->w * t->h;
    m->c = malloc(np * m->n * 2); m->z = malloc(np * m->n * 2); m->pgen = calloc(np, 4);
    struct surf *z = t->zbuf ? t->zbuf->priv : NULL;          /* start from the guest depth */
    for (int y = 0; y < t->h; y++) for (int x = 0; x < t->w; x++) {
        u16 zv = (z && x < z->w && y < z->h) ? ((u16 *)(G + z->data + y * z->pitch))[x] : 0xffff;
        for (int s = 0; s < m->n; s++) m->z[((size_t)y * t->w + x) * m->n + s] = zv;
    }
    t->ms = m;
    fprintf(stderr, "[raster] %dx multisample buffer for %dx%d target\n", m->n, t->w, t->h);
    return m;
}
static void ms_resolve_rows(struct surf *t, int y0, int y1) {
    struct msbuf *m = t->ms; if (!m) return;
    if (y1 > m->h) y1 = m->h;
    struct pf p = pf_of(t); int n = m->n, sh = ms_log2(n), is565 = p.rs == 11 && p.gb == 6 && p.bb == 5;
    for (int y = y0; y < y1; y++) {
        u16 *row = (u16 *)(G + t->data + y * t->pitch); const u32 *pg = m->pgen + (size_t)y * m->w;
        for (int x = 0; x < m->w; x++) {
            if (pg[x] != ms_gen) continue;
            const u16 *c = m->c + ((size_t)y * m->w + x) * n;
            int sr = 0, sg = 0, sb = 0, same = 1;
            for (int s = 0; s < n; s++) same &= c[s] == c[0];
            if (same) { row[x] = c[0]; continue; }
            if (is565) {
                for (int s = 0; s < n; s++) { sr += c[s] >> 11; sg += (c[s] >> 5) & 63; sb += c[s] & 31; }
                int hr = n >> 1;
                row[x] = (u16)((((sr + hr) >> sh) << 11) | (((sg + hr) >> sh) << 5) | ((sb + hr) >> sh));
            } else {
                for (int s = 0; s < n; s++) { int r, g, b, a; unpack(c[s], &p, &r, &g, &b, &a); sr += r; sg += g; sb += b; }
                row[x] = (u16)pack((sr + n / 2) >> sh, (sg + n / 2) >> sh, (sb + n / 2) >> sh, &p);
            }
        }
    }
}
/* depth clear of a multisampled target (Viewport::Clear) */
static void ms_clear_z(struct surf *t, int x0, int y0, int x1, int y1) {
    struct msbuf *m = t->ms; if (!m) return;
    for (int y = y0; y < y1 && y < m->h; y++) { u16 *z = m->z + ((size_t)y * m->w + x0) * m->n; for (int i = 0; i < (x1 - x0) * m->n; i++) z[i] = 0xffff; }
}

static int prof_on = -1; static long prof_px;
static void raster_tri_band(const struct rstate *S, const struct svx *a, const struct svx *b, const struct svx *c, int yb, int ye) {
    struct surf *T = S->T, *Z = S->Z;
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
    float va[NATTR] = {a->z, a->iw, a->uw, a->vw, a->r, a->g, a->b, a->a, a->sr, a->sg, a->sb, a->fog};
    float vb[NATTR] = {b->z, b->iw, b->uw, b->vw, b->r, b->g, b->b, b->a, b->sr, b->sg, b->sb, b->fog};
    float vc[NATTR] = {c->z, c->iw, c->uw, c->vw, c->r, c->g, c->b, c->a, c->sr, c->sg, c->sb, c->fog};
    if (!S->gour) for (int i = AR; i < NATTR; i++) vb[i] = vc[i] = va[i];   /* flat: first vertex */
    float ak[NATTR], ax[NATTR], ay[NATTR];
    for (int i = 0; i < NATTR; i++) {
        float d0 = va[i] - vc[i], d1 = vb[i] - vc[i];
        ak[i] = vc[i] + e0k * d0 + e1k * d1; ax[i] = e0x * d0 + e1x * d1; ay[i] = e0y * d0 + e1y * d1;
    }
    int zen = S->zen, zw = S->zw, zfunc = S->zfunc, bp = S->bp;
    const float eps = 1e-5f;
    float ek0[3] = {e0k + eps, e1k + eps, e2k + eps}, ey[3] = {e0y, e1y, e2y}, ex[3] = {e0x, e1x, e2x};
    struct msbuf *M = S->ms;
    if (M) {
        /* ---- multisampled ---- */
        int n = M->n; const float (*pos)[2] = ms_pos[ms_log2(n)];
        float so[8][2], dz[8]; unsigned full = (1u << n) - 1;
        for (int s = 0; s < n; s++) { so[s][0] = pos[s][0] / 16.f; so[s][1] = pos[s][1] / 16.f; dz[s] = ax[AZ] * so[s][0] + ay[AZ] * so[s][1]; }
        u32 gen_now = ms_gen;
        /* rows a sample can reach: widen the vertical range by the largest offset */
        int my0 = ffloor(fminy - 0.5f), my1 = (int)ceilf(fmaxy + 0.5f);
        if (my0 < cly0) my0 = cly0; if (my1 > cly1) my1 = cly1;
        for (int y = my0; y < my1; y++) {
            int sx0[8], sx1[8], x0 = clx1, x1 = clx0 - 1, xi0 = clx0, xi1 = clx1 - 1;   /* union / intersection of the sample spans */
            for (int s = 0; s < n; s++) {               /* covered pixel range of each sample */
                float py = y + 0.5f + so[s][1], xl = (float)clx0, xr = (float)clx1 - 1; int empty = 0;
                for (int i = 0; i < 3; i++) {
                    float k = ek0[i] + ey[i] * py;
                    if (ex[i] > 0) { float t = -k / ex[i] - 0.5f - so[s][0]; if (t > xl) xl = t; }
                    else if (ex[i] < 0) { float t = -k / ex[i] - 0.5f - so[s][0]; if (t < xr) xr = t; }
                    else if (k < 0) { empty = 1; break; }
                }
                if (empty) { sx0[s] = 1; sx1[s] = 0; continue; }
                sx0[s] = (int)ceilf(xl); sx1[s] = ffloor(xr);
                if (sx0[s] < clx0) sx0[s] = clx0; if (sx1[s] > clx1 - 1) sx1[s] = clx1 - 1;
                if (sx0[s] <= sx1[s]) { if (sx0[s] < x0) x0 = sx0[s]; if (sx1[s] > x1) x1 = sx1[s]; }
                if (sx0[s] > xi0) xi0 = sx0[s]; if (sx1[s] < xi1) xi1 = sx1[s];
            }
            if (x0 > x1) continue;
            if (prof_on > 0) __atomic_fetch_add(&prof_px, x1 - x0 + 1, __ATOMIC_RELAXED);
            float py = y + 0.5f, at[NATTR];
            for (int i = 0; i < NATTR; i++) at[i] = ak[i] + ax[i] * (x0 + 0.5f) + ay[i] * py;
            u16 *grow = (u16 *)(G + T->data + y * T->pitch);
            size_t pbase = (size_t)y * M->w;
            for (int x = x0; x <= x1; x++, ({ for (int i = 0; i < NATTR; i++) at[i] += ax[i]; })) {
                unsigned cov;
                if (x >= xi0 && x <= xi1) cov = full;   /* interior: every sample inside */
                else { cov = 0; for (int s = 0; s < n; s++) cov |= (unsigned)(x >= sx0[s] && x <= sx1[s]) << s; if (!cov) continue; }
                u16 *cs = M->c + (pbase + x) * n, *zs = M->z + (pbase + x) * n;
                u32 zv[8];
                if (Z) {
                    for (int s = 0; s < n; s++) { float z = at[AZ] + dz[s]; z = z < 0 ? 0 : z > 1 ? 1 : z; zv[s] = (u32)(z * 65535.f); }
                    if (zen) {
                        unsigned pass = 0;
                        switch (zfunc) {                  /* branch-free per sample; the common LESS / LESSEQUAL first */
                        case 2: for (int s = 0; s < n; s++) pass |= (unsigned)(zv[s] < zs[s]) << s; break;
                        case 4: for (int s = 0; s < n; s++) pass |= (unsigned)(zv[s] <= zs[s]) << s; break;
                        default: for (int s = 0; s < n; s++) pass |= (unsigned)depth_test(zfunc, zv[s], zs[s]) << s; break;
                        }
                        cov &= pass;
                        if (!cov) continue;
                    }
                }
                float col[4];
                if (!shade(S, at, col)) continue;
                if (M->pgen[pbase + x] != gen_now) {     /* first touch in this batch: samples start as the surface pixel */
                    u16 g0 = ms_dbg ? 0xF81F : grow[x]; for (int s = 0; s < n; s++) cs[s] = g0;
                    M->pgen[pbase + x] = gen_now;
                }
                if (S->ablend) { for (int s = 0; s < n; s++) if (cov >> s & 1) cs[s] = (u16)outpix(S, col, cs[s]); }
                else if (cov == full) { u16 v = (u16)outpix(S, col, 0); for (int s = 0; s < n; s++) cs[s] = v; }
                else { u16 v = (u16)outpix(S, col, 0); for (int s = 0; s < n; s++) if (cov >> s & 1) cs[s] = v; }
                if (zw && Z) {
                    if (cov == full) for (int s = 0; s < n; s++) zs[s] = (u16)zv[s];
                    else for (int s = 0; s < n; s++) if (cov >> s & 1) zs[s] = (u16)zv[s];
                }
            }
        }
        return;
    }
    /* ---- one sample per pixel ---- */
    for (int y = miny; y < maxy; y++) {
        float py = y + 0.5f;
        /* span: intersect the three half-planes along this row */
        float xl = (float)clx0, xr = (float)clx1 - 1;
        int empty = 0;
        for (int i = 0; i < 3; i++) {
            float k = ek0[i] + ey[i] * py;
            if (ex[i] > 0) { float t = -k / ex[i] - 0.5f; if (t > xl) xl = t; }
            else if (ex[i] < 0) { float t = -k / ex[i] - 0.5f; if (t < xr) xr = t; }
            else if (k < 0) { empty = 1; break; }
        }
        if (empty) continue;
        int x0 = (int)ceilf(xl), x1 = ffloor(xr);
        if (x0 < clx0) x0 = clx0; if (x1 > clx1 - 1) x1 = clx1 - 1;
        if (x0 > x1) continue;
        if (prof_on > 0) __atomic_fetch_add(&prof_px, x1 - x0 + 1, __ATOMIC_RELAXED);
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
            float col[4];
            if (!shade(S, at, col)) continue;
            u8 *dp = row + x * bp;
            if (bp == 2) *(u16 *)dp = (u16)outpix(S, col, S->ablend ? *(u16 *)dp : 0);
            else *(u32 *)dp = outpix(S, col, S->ablend ? *(u32 *)dp : 0);
            if (zw) zrow[x] = zv;
        }
    }
}


/* ---------------- deferred, band-parallel rasterization ---------------- */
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
static struct surf *ms_targets[8]; static int nms_targets;      /* multisampled targets of the current batch */
static double prof_tri, prof_res; static long prof_flushes, prof_tris;   /* VIPER_PROF breakdown */
static pthread_mutex_t prof_m = PTHREAD_MUTEX_INITIALIZER;
static void prof_lock(void) { pthread_mutex_lock(&prof_m); } static void prof_unlock(void) { pthread_mutex_unlock(&prof_m); }
static double now(void);
void raster_prof_report(double frames) {
    if (prof_on <= 0 || frames <= 0) return;
    fprintf(stderr, "[prof] raster per frame: %.1f flushes, %.0f tris, %.0fK span px, thread-time %.2f ms raster + %.2f ms resolve\n",
            prof_flushes / frames, prof_tris / frames, prof_px / frames / 1000, prof_tri * 1e3 / frames, prof_res * 1e3 / frames);
    prof_tri = prof_res = 0; prof_flushes = prof_tris = prof_px = 0;
}
static void run_bands(void) {
    for (;;) {
        int bnd = __atomic_fetch_add(&next_band, 1, __ATOMIC_RELAXED);
        if (bnd >= nbands) break;
        int yb = bnd * BAND, ye = yb + BAND;
        double t0 = prof_on ? now() : 0;
        for (size_t i = 0; i < ntq; i++) raster_tri_band(&sq[tq[i].st], &tq[i].v[0], &tq[i].v[1], &tq[i].v[2], yb, ye);
        double t1 = prof_on ? now() : 0;
        for (int k = 0; k < nms_targets; k++) ms_resolve_rows(ms_targets[k], yb, ye);
        if (prof_on) { double t2 = now(); prof_lock(); prof_tri += t1 - t0; prof_res += t2 - t1; prof_unlock(); }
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
static void apply_msaa(void) {
    ms_dbg = getenv("VIPER_MSAA_DEBUG") != NULL;
    int n = msaa_want == 2 || msaa_want == 4 || msaa_want == 8 ? msaa_want : 1;
    if (n != msaa_samples) { msaa_samples = n; fprintf(stderr, "[raster] MSAA %s\n", n > 1 ? (n == 2 ? "2x" : n == 4 ? "4x" : "8x") : "off"); }
}
static double now(void);
extern double prof_raster;
/* ---- GPU path and CPU/GPU comparison (VIPER_GPU_COMPARE=1, VIPER_GPU_DUMP=<flush>:<dir>) ---- */
static long cmp_flushes, cmp_px, cmp_diff, cmp_big; static int cmp_maxd;
static void write_ppm(const char *path, const u16 *px, int w, int h, int stride, const u16 *ref) {
    FILE *f = fopen(path, "wb"); if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        u16 v = px[(size_t)y * stride + x]; u8 rgb[3];
        if (ref) { u16 r = ref[(size_t)y * stride + x]; int d = abs((v >> 11) - (r >> 11)) + abs(((v >> 5) & 63) - ((r >> 5) & 63)) + abs((v & 31) - (r & 31));
                   rgb[0] = d > 3 ? 255 : d * 60; rgb[1] = d ? 0 : ((v >> 5) & 63) << 1; rgb[2] = d > 3 ? 0 : d * 60; }
        else { rgb[0] = (v >> 11) << 3; rgb[1] = ((v >> 5) & 63) << 2; rgb[2] = (v & 31) << 3; }
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}
static void cpu_bands(void);
static int flush_gpu(void) {
    if (!gpu_active()) return 0;
    if (!gpu_cmp_on()) return gpu_flush(tq, ntq, sq, nsq, NULL);
    struct surf *Tt = sq[0].T; if (!Tt || Tt->bpp != 16) return 0;
    int w = Tt->w, h = Tt->h; size_t n = (size_t)w * h;
    static u16 *gb, *cb0; static size_t gcap;
    if (gcap < n) { gcap = n; gb = realloc(gb, n * 2); cb0 = realloc(cb0, n * 2); }
    for (int y = 0; y < h; y++) memcpy(gb + (size_t)y * w, G + Tt->data + (size_t)y * Tt->pitch, (size_t)w * 2);
    memcpy(cb0, gb, n * 2);
    if (!gpu_flush(tq, ntq, sq, nsq, gb)) return 0;
    cpu_bands();                                      /* reference result into guest memory */
    long diff = 0, big = 0, touched = 0;
    for (int y = 0; y < h; y++) {
        const u16 *c = (const u16 *)(G + Tt->data + (size_t)y * Tt->pitch), *g = gb + (size_t)y * w, *o = cb0 + (size_t)y * w;
        for (int x = 0; x < w; x++) {
            if (c[x] != o[x] || g[x] != o[x]) touched++;
            if (c[x] == g[x]) continue;
            diff++;
            int d = abs((c[x] >> 11) - (g[x] >> 11)); int d2 = abs(((c[x] >> 5) & 63) - ((g[x] >> 5) & 63)); int d3 = abs((c[x] & 31) - (g[x] & 31));
            if (d2 > d) d = d2; if (d3 > d) d = d3;
            if (d > 1) big++; if (d > cmp_maxd) cmp_maxd = d;
        }
    }
    cmp_flushes++; cmp_px += touched; cmp_diff += diff; cmp_big += big;
    static long dump_at = -2; static char dump_dir[512];
    static long worst = 0;
    if (dump_at == -2) { const char *e = getenv("VIPER_GPU_DUMP"); dump_at = -1;
        if (e && !strncmp(e, "worst:", 6)) { dump_at = -3; snprintf(dump_dir, sizeof dump_dir, "%s", e + 6); }
        else if (e && sscanf(e, "%ld:%511s", &dump_at, dump_dir) != 2) dump_at = -1; }
    if (cmp_flushes == dump_at || (dump_at == -3 && big > worst)) {
        if (dump_at == -3) { worst = big; fprintf(stderr, "[gpu-compare] flush %ld: %ld px differ by more than 1 step (new worst)\n", cmp_flushes, big); }
        const char *pe = getenv("VIPER_GPU_PROBE"); int px_, py_;
        if (pe && !strcmp(pe, "auto")) {              /* the big-diff pixel nearest the centroid of all big diffs */
            double sx = 0, sy = 0; long nb = 0;
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                u16 c = ((const u16 *)(G + Tt->data + (size_t)y * Tt->pitch))[x], g = gb[(size_t)y * w + x];
                if (abs((c >> 11) - (g >> 11)) > 2 || abs(((c >> 5) & 63) - ((g >> 5) & 63)) > 4) { sx += x; sy += y; nb++; }
            }
            double best = 1e30; px_ = py_ = -1;
            if (nb) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                u16 c = ((const u16 *)(G + Tt->data + (size_t)y * Tt->pitch))[x], g = gb[(size_t)y * w + x];
                if (!(abs((c >> 11) - (g >> 11)) > 2 || abs(((c >> 5) & 63) - ((g >> 5) & 63)) > 4)) continue;
                double d = (x - sx / nb) * (x - sx / nb) + (y - sy / nb) * (y - sy / nb);
                if (d < best) { best = d; px_ = x; py_ = y; }
            }
            static char autobuf[32]; snprintf(autobuf, sizeof autobuf, "%d,%d", px_, py_); pe = autobuf;
            fprintf(stderr, "[probe] pixel %d,%d: cpu %04x gpu %04x before %04x\n", px_, py_, ((const u16 *)(G + Tt->data + (size_t)py_ * Tt->pitch))[px_], gb[(size_t)py_ * w + px_], cb0[(size_t)py_ * w + px_]);
        }
        if (pe && sscanf(pe, "%d,%d", &px_, &py_) == 2) for (size_t i = 0; i < ntq; i++) {
            const struct svx *v = tq[i].v; const struct rstate *S = &sq[tq[i].st];
            float x0 = fminf(v[0].x, fminf(v[1].x, v[2].x)), x1 = fmaxf(v[0].x, fmaxf(v[1].x, v[2].x)), y0 = fminf(v[0].y, fminf(v[1].y, v[2].y)), y1 = fmaxf(v[0].y, fmaxf(v[1].y, v[2].y));
            if (px_ < x0 || px_ > x1 || py_ < y0 || py_ > y1) continue;
            fprintf(stderr, "[probe] tri %zu st %d cull %d zen %d zw %d ablend %d tex %p clip %d,%d-%d,%d\n", i, tq[i].st, S->cull, S->zen, S->zw, S->ablend, (void *)S->tex, S->clx0, S->cly0, S->clx1, S->cly1);
            fprintf(stderr, "    atest %d afunc %d aref %d fog %d spec %d tblend %d filter %d gour %d key %d\n", S->atest, S->afunc, S->aref, S->fogon, S->spec, S->tblend, S->filter, S->gour, S->tk != NULL);
            for (int k = 0; k < 3; k++) fprintf(stderr, "    x %.2f y %.2f z %.5f iw %.6g u %.4f v %.4f rgba %.3f %.3f %.3f %.3f spec %.3f %.3f %.3f fog %.3f\n", v[k].x, v[k].y, v[k].z, v[k].iw, v[k].uw / v[k].iw, v[k].vw / v[k].iw, v[k].r, v[k].g, v[k].b, v[k].a, v[k].sr, v[k].sg, v[k].sb, v[k].fog);
        }
        static u16 *cc; cc = realloc(cc, n * 2);
        for (int y = 0; y < h; y++) memcpy(cc + (size_t)y * w, G + Tt->data + (size_t)y * Tt->pitch, (size_t)w * 2);
        char p[600];
        snprintf(p, sizeof p, "%s/cpu.ppm", dump_dir); write_ppm(p, cc, w, h, w, NULL);
        snprintf(p, sizeof p, "%s/gpu.ppm", dump_dir); write_ppm(p, gb, w, h, w, NULL);
        snprintf(p, sizeof p, "%s/diff.ppm", dump_dir); write_ppm(p, gb, w, h, w, cc);
        fprintf(stderr, "[gpu-compare] dumped flush %ld to %s\n", cmp_flushes, dump_dir);
    }
    if (cmp_flushes % 200 == 0) {
        fprintf(stderr, "[gpu-compare] %ld flushes: %ld px touched, %ld differ (%.3f%%), %ld by more than 1 step, max %d\n",
                cmp_flushes, cmp_px, cmp_diff, cmp_px ? 100.0 * cmp_diff / cmp_px : 0, cmp_big, cmp_maxd);
        cmp_px = cmp_diff = cmp_big = 0; cmp_maxd = 0;
    }
    return 1;                                         /* guest memory holds the CPU result */
}

void raster_flush(void) {
    if (!ntq) { apply_msaa(); gpu_apply_setting(); return; }
    double t_start = now();
    if (prof_on < 0) prof_on = getenv("VIPER_PROF") != NULL;
    prof_flushes++; prof_tris += ntq;
    if (!flush_gpu()) { gpu_materialize_all(); cpu_bands(); }
    ntq = 0; nsq = 0; st_fresh = 1;
    ms_gen++;                                         /* samples reload from the surface in the next batch */
    apply_msaa(); gpu_apply_setting();
    prof_raster += now() - t_start;
}
static void cpu_bands(void) {
    nms_targets = 0;
    for (size_t i = 0; i < nsq; i++) if (sq[i].ms) {
        int k; for (k = 0; k < nms_targets && ms_targets[k] != sq[i].T; k++) {}
        if (k == nms_targets && nms_targets < 8) ms_targets[nms_targets++] = sq[i].T;
    }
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
        if ((A(3) & 2) && t->ms) ms_clear_z(t, x0, y0, x1, y1);
        if (A(3) & 2) gpu_clear_z(t, x0, y0, x1, y1);
        if ((A(3) & 1) && t->bpp == 16) gpu_clear_c(t, x0, y0, x1, y1, cpix);
    }
    return 0;
}
struct comobj *d3d_last_target;
/* the surface the next frame draws into: kept by the collector (shim_dx.c surf_gc) */
struct comobj *raster_root(void) { return cur_target ? cur_target : d3d_last_target; }
/* o is being collected: forget every reference to it and free its caches */
void raster_surf_free(struct comobj *o) {
    struct surf *s = o->priv;
    for (u32 i = 1; i < next_tex_handle && i < 4096; i++) if (tex_by_handle[i] == o) { tex_by_handle[i] = NULL; free_handles[nfree_handles++] = i; }
    if (cur_target == o) cur_target = NULL;
    if (d3d_last_target == o) d3d_last_target = NULL;
    if (T == s) T = NULL; if (Z == s) Z = NULL; if (tex == s) tex = NULL;
    for (int i = 0; i < nms_targets; i++) if (ms_targets[i] == s) ms_targets[i] = ms_targets[--nms_targets];
    struct msbuf *m = s->ms; if (m) { free(m->c); free(m->z); free(m->pgen); free(m); s->ms = NULL; }
    free(s->tcache); free(s->tkey); s->tcache = NULL; s->tkey = NULL;
}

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
    u32 h = nfree_handles ? free_handles[--nfree_handles] : next_tex_handle++;
    if (h < 4096) tex_by_handle[h] = o; W32(A(2), h); return 0;
}
COM(IDirect3DTexture2, Load) {                 /* copy pixels (and colour key) from a source texture surface */
    raster_flush();
    struct surf *d = o->priv; struct comobj *so = com_obj(A(1)); if (!so) return 0; struct surf *s = so->priv;
    gpu_materialize(s);
    int rows = d->h < s->h ? d->h : s->h, bytes = (d->pitch < s->pitch ? d->pitch : s->pitch);
    for (int y = 0; y < rows; y++) memcpy(G + d->data + y * d->pitch, G + s->data + y * s->pitch, bytes);
    d->ckey_lo = s->ckey_lo; d->ckey_hi = s->ckey_hi; d->has_ckey = s->has_ckey; d->tdirty = 1;
    d->rmask = s->rmask; d->gmask = s->gmask; d->bmask = s->bmask; d->amask = s->amask; d->pfflags = s->pfflags;
    return 0;
}
