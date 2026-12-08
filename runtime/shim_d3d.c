/* Direct3D (IDirect3D2 / Device2 / Viewport2 / Material2 / Texture2): object plumbing + caps. Rendering comes later. */
#define _GNU_SOURCE
#include "com.h"

struct dev { struct comobj *target; u32 handles; u32 guid[4]; };
static void rd_guid(u32 g, u32 out[4]) { for (int i = 0; i < 4; i++) out[i] = R32(g + 4 * i); }

static void fill_primcaps(u32 p) {      /* D3DPRIMCAPS (56 bytes) */
    W32(p, 56); W32(p + 4, 0x1 | 0x2);                        /* misc: mask planes, conform */
    W32(p + 8, 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40 | 0x80 | 0x100 | 0x400 | 0x800 | 0x1000 | 0x2000 | 0x4000);   /* raster caps */
    W32(p + 12, 0xFF);                                         /* z compare: all */
    W32(p + 16, 0x1FFF); W32(p + 20, 0x1FFF);                  /* src/dest blend: all */
    W32(p + 24, 0xFF);                                         /* alpha compare: all */
    W32(p + 28, 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40 | 0x80 | 0x100 | 0x200 | 0x400 | 0x800 | 0x1000 | 0x2000);    /* shading */
    W32(p + 32, 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40);  /* texture caps: perspective, pow2, alpha, transparency, ... */
    W32(p + 36, 0x1 | 0x2);                                    /* filter: nearest, linear */
    W32(p + 40, 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20);          /* blend: decal, modulate, decalalpha, modulatealpha, decalmask, copy */
    W32(p + 44, 0x1 | 0x2 | 0x4 | 0x8 | 0x10);                 /* address: wrap, mirror, clamp, border, indep uv */
    W32(p + 48, 0); W32(p + 52, 0);
}
static void fill_devdesc_full(u32 d, int hal) {      /* D3DDEVICEDESC (DX5, 252 bytes) */
    memset(GS(d), 0, 252); W32(d, 252);
    if (!hal) return;
    W32(d + 4, 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40 | 0x80 | 0x100 | 0x200 | 0x400 | 0x800 | 0x1000);   /* flags: all sub-structs valid */
    W32(d + 8, 2);                                                       /* D3DCOLOR_RGB */
    W32(d + 12, 0x1 | 0x2 | 0x10 | 0x20 | 0x40 | 0x80 | 0x100 | 0x200 | 0x400 | 0x800);   /* dev caps */
    W32(d + 16, 8); W32(d + 20, 1);                                      /* transform caps: clipping */
    W32(d + 24, 1);                                                      /* bClipping */
    W32(d + 28, 16); W32(d + 32, 0x1); W32(d + 36, 0x1); W32(d + 40, 8);  /* lighting: directional, RGB, 8 lights */
    fill_primcaps(d + 44); fill_primcaps(d + 100);                       /* line, tri caps */
    W32(d + 156, 0x400 | 0x800 | 0x100);                                 /* render depths 16|32 (DDBD_*) */
    W32(d + 160, 0x400 | 0x200 | 0x100);                                 /* z depths */
    W32(d + 164, 0); W32(d + 168, 65535);
    W32(d + 172, 1); W32(d + 176, 1); W32(d + 180, 1024); W32(d + 184, 1024);   /* min/max texture w/h */
}

/* callers built against older headers pass a smaller struct (DX3: 204 bytes): never write past their dwSize */
static void fill_devdesc(u32 d, int hal) {
    u32 sz = R32(d); if (sz < 8 || sz > 252) sz = 252;
    static u32 tmp; if (!tmp) tmp = gh_alloc(256, 1);
    fill_devdesc_full(tmp, hal); memcpy(G + d + 4, G + tmp + 4, sz - 4);
}

COM(IDirect3D2, EnumDevices) {                  /* (cb(GUID*, desc, name, HAL*, HEL*, ctx), ctx) */
    u32 cb = A(1), ctx = A(2), g = gh_alloc(16, 1), desc = gh_alloc(64, 1), nm = gh_alloc(64, 1), hal = gh_alloc(256, 1), hel = gh_alloc(256, 1);
    static const u8 hal_guid[16] = {0xE0, 0x3D, 0xE6, 0x84, 0xAA, 0x46, 0xCF, 0x11, 0x81, 0x6F, 0x00, 0x00, 0xC0, 0x20, 0x15, 0x6E};
    memcpy(GS(g), hal_guid, 16); strcpy(GS(desc), "Direct3D HAL"); strcpy(GS(nm), "Direct3D HAL");
    fill_devdesc(hal, 1); fill_devdesc(hel, 0);
    guest_call(cb, 6, g, desc, nm, hal, hel, ctx);
    return 0;
}
COM(IDirect3D2, CreateDevice) {                 /* (CLSID*, IDirectDrawSurface*, IDirect3DDevice2**) */
    com_log_guid("D3D CreateDevice", A(1));
    struct dev *d = calloc(1, sizeof *d); rd_guid(A(1), d->guid); d->target = com_obj(A(2));
    struct comobj *no = com_new(K_DEV, "D3DDevice", d); { extern struct comobj *d3d_last_target; d3d_last_target = d->target; }
    W32(A(3), com_make(no, "IDirect3DDevice2")); return 0;
}
COM(IDirect3D2, CreateViewport) { struct comobj *n = com_new(K_VP, "Viewport", calloc(1, 64)); W32(A(1), com_make(n, "IDirect3DViewport2")); return 0; }
COM(IDirect3D2, CreateMaterial) { struct comobj *n = com_new(K_MAT, "Material", calloc(1, 64)); W32(A(1), com_make(n, "IDirect3DMaterial2")); return 0; }
COM(IDirect3D2, CreateLight) { struct comobj *n = com_new(K_LIGHT, "Light", NULL); W32(A(1), com_make(n, "IDirect3DLight")); return 0; }

COM(IDirect3DDevice2, GetCaps) { fill_devdesc(A(1), 1); fill_devdesc(A(2), 0); return 0; }
COM(IDirect3DDevice2, EnumTextureFormats) {     /* (cb(DDSURFACEDESC*, ctx), ctx) */
    struct { int bpp; u32 flags, r, g, b, a; } f[] = {
        {16, 0x40,        0xF800, 0x07E0, 0x001F, 0},          /* RGB565 */
        {16, 0x40 | 0x1,  0x7C00, 0x03E0, 0x001F, 0x8000},     /* ARGB1555 */
        {16, 0x40 | 0x1,  0x0F00, 0x00F0, 0x000F, 0xF000},     /* ARGB4444 */
    };
    u32 cb = A(1), ctx = A(2), d = gh_alloc(112, 1);
    for (unsigned i = 0; i < sizeof f / sizeof *f; i++) {
        memset(GS(d), 0, 108); W32(d, 108); W32(d + 4, 0x1000);
        W32(d + 72, 32); W32(d + 76, f[i].flags); W32(d + 84, f[i].bpp); W32(d + 88, f[i].r); W32(d + 92, f[i].g); W32(d + 96, f[i].b); W32(d + 100, f[i].a);
        if (guest_call(cb, 2, d, ctx) != 1) break;
    }
    return 0;
}
COM(IDirect3DDevice2, AddViewport) { return 0; }
COM(IDirect3DDevice2, DeleteViewport) { return 0; }
COM(IDirect3DDevice2, SetCurrentViewport) { return 0; }
COM(IDirect3DDevice2, SetLightState) { return 0; }
COM(IDirect3DDevice2, GetStats) { return 0; }


