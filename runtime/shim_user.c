/* USER32 / GDI32 / ADVAPI32 (registry) / DirectX entry points (stubs for now). */
#define _GNU_SOURCE
#include "shim.h"

/* ---------------- registry (in-memory, seeded from viper.reg) ---------------- */
struct regval { char key[512]; char name[128]; u32 type; u8 data[512]; u32 len; };
static struct regval *reg; static int nreg;
static char *lower(char *s) { for (char *p = s; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32; return s; }

static void reg_add(const char *key, const char *name, u32 type, const void *data, u32 len) {
    char k[512], n[128]; snprintf(k, sizeof k, "%s", key); snprintf(n, sizeof n, "%s", name); lower(k); lower(n);
    for (int i = 0; i < nreg; i++) if (!strcmp(reg[i].key, k) && !strcmp(reg[i].name, n)) { reg[i].type = type; reg[i].len = len > 512 ? 512 : len; memcpy(reg[i].data, data, reg[i].len); return; }
    reg = realloc(reg, (nreg + 1) * sizeof *reg);
    struct regval *r = &reg[nreg++]; memset(r, 0, sizeof *r);
    snprintf(r->key, sizeof r->key, "%s", k); snprintf(r->name, sizeof r->name, "%s", n);
    r->type = type; r->len = len > 512 ? 512 : len; memcpy(r->data, data, r->len);
}
static void reg_key_only(const char *key) { reg_add(key, "\x01", 0, "", 0); }

void shim_init_registry(const char *file) {
    FILE *f = fopen(file, "r"); if (!f) return;
    char line[1024], key[512] = "";
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line); while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (line[0] == '[') {
            char *e = strrchr(line, ']'); if (e) *e = 0;
            char *p = strchr(line + 1, '\\'); snprintf(key, sizeof key, "%s", p ? p + 1 : ""); reg_key_only(key);
        } else if (line[0] == '"') {
            char *q = strstr(line + 1, "\"="); if (!q) continue; *q = 0;
            const char *name = line + 1, *v = q + 2;
            if (*v == '"') {
                char out[512]; int k = 0; v++;
                while (*v && !(*v == '"' && v[1] == 0) && k < 510) { if (*v == '\\' && v[1]) v++; out[k++] = *v++; }
                out[k++] = 0; reg_add(key, name, 1, out, k);
            } else if (!strncmp(v, "dword:", 6)) { u32 d = strtoul(v + 6, 0, 16); reg_add(key, name, 4, &d, 4); }
        }
    }
    fclose(f);
}
static char hkeys[64][512]; static int nhk = 1;
static const char *hkey_path(u32 h) { if (h == 0x80000002u || h == 0x80000001u) return ""; u32 i = h - 0x7000; return i < 64 && i ? hkeys[i] : NULL; }
SHIM(RegOpenKeyExA, 5) {
    const char *base = hkey_path(A(0)); if (!base) return 6;
    char path[512]; snprintf(path, sizeof path, "%s%s%s", base, (*base && *GS(A(1))) ? "\\" : "", GS(A(1))); lower(path);
    int found = 0; size_t L = strlen(path);
    for (int i = 0; i < nreg && !found; i++) if (!strncmp(reg[i].key, path, L) && (reg[i].key[L] == 0 || reg[i].key[L] == '\\')) found = 1;
    if (trace_imports) fprintf(stderr, "[RegOpenKeyEx %s -> %s]\n", path, found ? "ok" : "not found");
    if (!found) return 2;
    if (nhk >= 64) return 8;
    snprintf(hkeys[nhk], 512, "%s", path); W32(A(4), 0x7000 + nhk); nhk++;
    return 0;
}
SHIM(RegQueryValueExA, 6) {
    const char *base = hkey_path(A(0)); if (!base) return 6;
    char n[128]; snprintf(n, sizeof n, "%s", A(1) ? GS(A(1)) : ""); lower(n);
    for (int i = 0; i < nreg; i++) if (!strcmp(reg[i].key, base) && !strcmp(reg[i].name, n)) {
        if (A(3)) W32(A(3), reg[i].type);
        if (A(5)) { u32 cap = R32(A(5)); if (A(4)) { if (cap < reg[i].len) { W32(A(5), reg[i].len); return 234; } memcpy(G + A(4), reg[i].data, reg[i].len); } W32(A(5), reg[i].len); }
        return 0;
    }
    if (trace_imports) fprintf(stderr, "[RegQueryValueEx %s\\%s -> not found]\n", base, n);
    return 2;
}
SHIM(RegSetValueExA, 6) { const char *base = hkey_path(A(0)); if (!base) return 6; reg_add(base, A(1) ? GS(A(1)) : "", A(3), G + A(4), A(5)); return 0; }
STUB(RegEnumKeyExA, 8, 259)
STUB(RegCloseKey, 1, 0)
STUB(RegFlushKey, 1, 0)

/* ---------------- windows / messages (SDL front end in sdl.c) ---------------- */
extern void msg_post(u32 hwnd, u32 msg, u32 wp, u32 lp);
extern int msg_peek(u32 *out, int remove);
extern void sdl_pump(void), sdl_window_shown(void);
extern u32 main_hwnd, msg_time(void);
extern int mouse_x, mouse_y;
extern void gsleep(u32 ms);
static struct { char name[64]; u32 proc; } classes[64]; static int nclasses;
static u32 wnd_proc[64]; static int nwnd = 1;
static u32 proc_of(u32 hwnd) { u32 i = (hwnd - 0x10000) / 4; return (hwnd >= 0x10000 && i < 64) ? wnd_proc[i] : 0; }
static u32 send(u32 hwnd, u32 m, u32 wp, u32 lp) { u32 p = proc_of(hwnd); return p ? guest_call(p, 4, hwnd, m, wp, lp) : 0; }
SHIM(RegisterClassA, 1) {
    u32 wc = A(0); u32 cn = R32(wc + 36);
    snprintf(classes[nclasses].name, 64, "%s", cn > 0xffff ? GS(cn) : "");
    classes[nclasses].proc = R32(wc + 4);
    return 0xC000 + nclasses++;
}
SHIM(CreateWindowExA, 12) {
    u32 hwnd = 0x10000 + nwnd * 4;
    const char *cls = A(1) > 0xffff ? GS(A(1)) : "";
    if (trace_imports) fprintf(stderr, "[CreateWindowEx class=%s title=%s style=%x %d,%d %dx%d]\n", cls, A(2) ? GS(A(2)) : "", A(3), (s32)A(4), (s32)A(5), (s32)A(6), (s32)A(7));
    u32 proc = 0;
    for (int i = 0; i < nclasses; i++) if ((A(1) > 0xffff && !strcmp(classes[i].name, cls)) || A(1) == 0xC000u + i) proc = classes[i].proc;
    wnd_proc[nwnd++] = proc;
    main_hwnd = hwnd;
    if (proc) {
        u32 cs = gh_alloc(64, 1);                     /* CREATESTRUCT */
        W32(cs, A(11)); W32(cs + 12, A(7)); W32(cs + 16, A(6)); W32(cs + 20, A(5)); W32(cs + 24, A(4)); W32(cs + 28, A(3));
        send(hwnd, 0x81 /*WM_NCCREATE*/, 0, cs);
        send(hwnd, 0x01 /*WM_CREATE*/, 0, cs);
    }
    return hwnd;
}
SHIM(DefWindowProcA, 4) { if (A(1) == 0x10 /*WM_CLOSE*/) { send(A(0), 0x02 /*WM_DESTROY*/, 0, 0); } return 0; }
SHIM(ShowWindow, 2) {
    if (A(1) && A(0) == main_hwnd) {             /* activation sequence Windows sends synchronously */
        send(A(0), 0x1C /*WM_ACTIVATEAPP*/, 1, 0);
        send(A(0), 0x86 /*WM_NCACTIVATE*/, 1, 0);
        send(A(0), 0x06 /*WM_ACTIVATE*/, 1, 0);
        send(A(0), 0x07 /*WM_SETFOCUS*/, 0, 0);
    }
    return 0;
}
STUB(UpdateWindow, 1, 1)
SHIM(DestroyWindow, 1) { send(A(0), 0x02, 0, 0); u32 i = (A(0) - 0x10000) / 4; if (i < 64) wnd_proc[i] = 0; return 1; }
SHIM(IsWindow, 1) { return proc_of(A(0)) != 0; }
STUB(FindWindowA, 2, 0)
STUB(SetForegroundWindow, 1, 1)
SHIM(GetForegroundWindow, 0) { return main_hwnd; }
STUB(SetFocus, 1, 0)
SHIM(PostQuitMessage, 1) { msg_post(0, 0x12 /*WM_QUIT*/, A(0), 0); return 0; }
static void fill_msg(u32 p, u32 *m) { W32(p, m[0]); W32(p + 4, m[1]); W32(p + 8, m[2]); W32(p + 12, m[3]); W32(p + 16, msg_time()); W32(p + 20, mouse_x); W32(p + 24, mouse_y); }
SHIM(PeekMessageA, 5) {                           /* (MSG*, hwnd, min, max, flags) */
    extern void gyield(void);
    sdl_pump(); gyield();                         /* Windows would preempt here; let the game's timer/input threads run */
    u32 m[4]; if (!msg_peek(m, A(4) & 1)) return 0;
    fill_msg(A(0), m); return 1;
}
SHIM(GetMessageA, 4) {
    u32 m[4];
    for (;;) { sdl_pump(); if (msg_peek(m, 1)) break; gsleep(5); }
    fill_msg(A(0), m);
    return m[1] != 0x12;
}
SHIM(TranslateMessage, 1) {                        /* WM_KEYDOWN -> WM_CHAR for printable keys */
    u32 p = A(0), m = R32(p + 4), vk = R32(p + 8);
    if (m != 0x100) return 0;
    extern u8 di_keys[256]; int shift = (di_keys[0x2A] | di_keys[0x36]) & 0x80;
    int c = 0;
    if (vk >= 'A' && vk <= 'Z') c = shift ? vk : vk + 32;
    else if (vk >= '0' && vk <= '9' && !shift) c = vk;
    else if (vk == 0x20 || vk == 0x0D || vk == 0x08 || vk == 0x1B || vk == 0x09) c = vk;
    else if (vk == 0xBE) c = '.'; else if (vk == 0xBD) c = shift ? '_' : '-';
    if (c) msg_post(R32(p), 0x102, c, R32(p + 12));
    return c != 0;
}
SHIM(DispatchMessageA, 1) { u32 p = A(0); return send(R32(p), R32(p + 4), R32(p + 8), R32(p + 12)); }
SHIM(MessageBoxA, 4) { fprintf(stderr, "[MessageBox] %s: %s\n", A(2) ? GS(A(2)) : "", A(1) ? GS(A(1)) : ""); return 1; }
SHIM(GetSystemMetrics, 1) { switch (A(0)) { case 0: return 1024; case 1: return 768; case 4: return 19; case 5: case 6: return 1; default: return 0; } }
STUB(LoadIconA, 2, 0x20001)
STUB(LoadCursorA, 2, 0x20002)
STUB(LoadBitmapA, 2, 0x20003)
STUB(SetCursor, 1, 0)
SHIM(ShowCursor, 1) { static int c = 0; c += A(0) ? 1 : -1; return (u32)c; }
STUB(ClipCursor, 1, 1)
STUB(SetCursorPos, 2, 1)
STUB(MapVirtualKeyA, 2, 0)
STUB(SetWindowsHookExA, 4, 0x30001)
STUB(UnhookWindowsHookEx, 1, 1)
STUB(CallNextHookEx, 4, 0)
SHIM(BeginPaint, 2) { memset(GS(A(1)), 0, 64); return 0x40001; }
STUB(EndPaint, 2, 1)
STUB(OpenClipboard, 1, 0)
STUB(CloseClipboard, 0, 1)
STUB(EmptyClipboard, 0, 1)
STUB(SetClipboardData, 2, 0)
STUB(GetClipboardData, 1, 0)
STUB(CreateCompatibleDC, 1, 0x50001)
STUB(SelectObject, 2, 0x50002)
STUB(BitBlt, 9, 1)
STUB(DeleteDC, 1, 1)
STUB(DeleteObject, 1, 1)

