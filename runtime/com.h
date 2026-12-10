/* Guest-visible COM objects implemented by the host. */
#pragma once
#include "shim.h"

struct comobj;                                   /* host-side object state (shared by all interface pointers of one object) */
typedef u32 (*com_fn)(struct comobj *o, u32 this_ptr);   /* args via A(1).. (A(0) is `this`) */

struct iface;
struct comobj {
    int kind;                                    /* K_* */
    int refs;                                    /* total refcount across interface pointers */
    void *priv;                                  /* per-kind state */
    const char *name;
};
enum { K_DD = 1, K_SURF, K_PAL, K_CLIP, K_D3D, K_DEV, K_TEX, K_VP, K_MAT, K_LIGHT, K_DS, K_DSB, K_DI, K_DID, K_EFF };

/* create an interface pointer (guest address) for `o` of interface `iface_name` */
u32 com_make(struct comobj *o, const char *iface_name);
struct comobj *com_obj(u32 this_ptr);            /* host object behind a guest interface pointer */
void com_forget(struct comobj *o);               /* o was collected: free its id */
const char *com_iface(u32 this_ptr);             /* interface name of that pointer */
struct comobj *com_new(int kind, const char *name, void *priv);

/* override registration: COM(IDirectDraw, SetCooperativeLevel) { ... return hr; }  (A(0)=this) */
void com_override(const char *key, com_fn fn);
#define COM(ifc, m) \
    static u32 com_##ifc##_##m(struct comobj *o, u32 self); \
    __attribute__((constructor)) static void creg_##ifc##_##m(void) { com_override(#ifc "::" #m, com_##ifc##_##m); } \
    static u32 com_##ifc##_##m(struct comobj *o, u32 self)

#define DD_OK 0
#define E_NOINTERFACE 0x80004002u
#define DDERR_UNSUPPORTED 0x80004001u
#define DDERR_INVALIDPARAMS 0x80070057u
void com_log_guid(const char *what, u32 guid_ptr);
const char *com_iid_name(u32 guid_ptr);

/* ---- DirectDraw surface model (shared between shim_dx.c and the future renderer) ---- */
struct surf {
    int w, h, bpp, pitch;
    u32 data;                       /* guest address of pixel memory */
    u32 caps;                       /* DDSCAPS_* */
    u32 rmask, gmask, bmask, amask, pfflags, fourcc;
    struct comobj *back;            /* attached back buffer (primary flip chain) / next in chain */
    struct comobj *zbuf;            /* attached z-buffer */
    struct comobj *palette, *clipper;
    u32 ckey_lo, ckey_hi; int has_ckey;
    u32 *tcache; u8 *tkey; int tdirty;      /* rasterizer texture cache (ARGB8888 + colour-key mask), rebuilt when tdirty */
    void *ms;                       /* rasterizer multisample buffer (render targets with MSAA on) */
    u32 tver;                       /* bumped whenever tcache is rebuilt */
    void *gtex, *grt;               /* GPU backend: texture copy / render target resources */
    int is_primary, locked;
};
extern int dd_mode_w, dd_mode_h, dd_mode_bpp;
