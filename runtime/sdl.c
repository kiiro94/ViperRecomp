/* SDL3 front end: window, presentation of the DirectDraw primary surface, keyboard/mouse -> Win32 messages + DirectInput state.
 * Env: VIPER_SHOT=N:file.png  save the Nth presented frame;  VIPER_EXIT_AFTER=N  exit after N presented frames;
 *      VIPER_SCALE=k  window size, k x the game's mode (default: the Screen Resolution setting). */
#define _GNU_SOURCE
#include "com.h"
#include <SDL3/SDL.h>
#include <time.h>

double prof_present;
static SDL_Window *win; static SDL_Renderer *ren; static SDL_Texture *tex;
static SDL_GPUDevice *gdev; static int ren_gpu;      /* the GPU renderer's device, when presenting through it */
static SDL_Texture *htex; static void *htex_src; static int htex_w, htex_h;   /* hi-res window image */
static int hires_frame;                              /* this frame was presented from the hi-res image */
struct surf *present_back;
unsigned sdl_enter_count;                         /* Enter presses (gfxopts.c: apply the custom size now) */
static int tex_w, tex_h, tex_bpp;
u8 di_keys[256];                                  /* DirectInput keyboard state (DIK_* index, 0x80 = down) */
int mouse_x, mouse_y, mouse_buttons;
/* what the window shows, for mouse coordinates: an lw x lh image (SDL logical presentation, letterboxed) in which the
 * game's fw x fh frame occupies columns ox .. ox + cw (a widescreen hi-res image has extra columns on both sides) */
static int pres_lw, pres_lh, pres_ox, pres_cw, pres_fw = 640, pres_fh = 480;
static void set_presentation(int lw, int lh, int ox, int cw, int fw, int fh) {
    if (lw != pres_lw || lh != pres_lh) SDL_SetRenderLogicalPresentation(ren, lw, lh, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    pres_lw = lw; pres_lh = lh; pres_ox = ox; pres_cw = cw; pres_fw = fw; pres_fh = fh;
}
static u64 frames;
/* FPS counter, top right during a race: frames presented per second, updated twice a second. Drawn in the window's
 * logical coordinates with SDL's debug font, scaled with the image height (about 2.5% of it). */
static void fps_counter(void) {
    static u64 n, t0; static char text[16];
    u64 t = SDL_GetTicksNS(); n++;
    if (!t0) t0 = t;
    if (t - t0 >= 500000000ull) { snprintf(text, sizeof text, "%.0f FPS", n * 1e9 / (double)(t - t0)); n = 0; t0 = t; }
    extern int camera_racing(void);
    extern int gfx_fps_counter(void);
    if (!gfx_fps_counter() || !camera_racing() || !text[0]) return;   /* setting on, and a race (its camera) runs */
    float sc = pres_lh / 400.0f; if (sc < 1) sc = 1;
    float w = (float)strlen(text) * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE * sc, m = 6 * sc;
    float x = (pres_lw - w - m) / sc, y = m / sc;
    SDL_SetRenderScale(ren, sc, sc);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderDebugText(ren, x + 1, y + 1, text);
    SDL_SetRenderDrawColor(ren, 255, 230, 64, 255);
    SDL_RenderDebugText(ren, x, y, text);
    SDL_SetRenderScale(ren, 1, 1);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
}
/* multiplayer: a datagram from another ViperRecomp version was dropped (net.c): say so at the top of the screen, in
 * menus and races, two lines in the debug font on a dark band */
static void net_notice_draw(void) {
    extern const char *net_notice(void);
    const char *t = net_notice(); if (!t) return;
    char l1[160]; const char *l2 = strchr(t, '\n'); size_t n1 = l2 ? (size_t)(l2 - t) : strlen(t);
    memcpy(l1, t, n1); l1[n1] = 0; if (l2) l2++;
    size_t m = n1 > (l2 ? strlen(l2) : 0) ? n1 : strlen(l2);
    float ch = SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE, sc = pres_lh / 400.0f;
    if (sc * ch * (m + 2) > pres_lw) sc = pres_lw / (ch * (m + 2));
    SDL_SetRenderScale(ren, sc, sc);
    float W = pres_lw / sc, y = 30;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 200);
    SDL_FRect r = {0, y - 4, W, ch * (l2 ? 3.5f : 2) + 8}; SDL_RenderFillRect(ren, &r);
    SDL_SetRenderDrawColor(ren, 255, 230, 64, 255);
    SDL_RenderDebugText(ren, (W - n1 * ch) / 2, y, l1);
    if (l2) SDL_RenderDebugText(ren, (W - strlen(l2) * ch) / 2, y + ch * 1.5f, l2);
    SDL_SetRenderScale(ren, 1, 1);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
}
static int shot_at; static char shot_file[512]; static u64 exit_after;
static int wshot_at; static char wshot_file[512];   /* what the window renderer drew (SDL_RenderReadPixels) */

/* ---- message queue for GetMessage/PeekMessage ---- */
struct qmsg { u32 hwnd, msg, wp, lp; };
static struct qmsg q[1024]; static unsigned qh, qt;
u32 main_hwnd;
void msg_post(u32 hwnd, u32 msg, u32 wp, u32 lp) { if (qt - qh < 1024) q[qt++ & 1023] = (struct qmsg){hwnd ? hwnd : main_hwnd, msg, wp, lp}; }
int msg_peek(u32 *out, int remove) { if (qh == qt) return 0; struct qmsg *m = &q[qh & 1023]; out[0] = m->hwnd; out[1] = m->msg; out[2] = m->wp; out[3] = m->lp; if (remove) qh++; return 1; }

/* SDL scancode -> DIK (PC set 1) and Win32 virtual key */
static u8 sc_dik[SDL_SCANCODE_COUNT]; static u8 sc_vk[SDL_SCANCODE_COUNT];
static void init_maps(void) {
    static const char *row1 = "1234567890"; (void)row1;
    static const u8 letters_dik[26] = {0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C};
    for (int i = 0; i < 26; i++) { sc_dik[SDL_SCANCODE_A + i] = letters_dik[i]; sc_vk[SDL_SCANCODE_A + i] = 'A' + i; }
    for (int i = 0; i < 9; i++) { sc_dik[SDL_SCANCODE_1 + i] = 0x02 + i; sc_vk[SDL_SCANCODE_1 + i] = '1' + i; }
    sc_dik[SDL_SCANCODE_0] = 0x0B; sc_vk[SDL_SCANCODE_0] = '0';
    for (int i = 0; i < 10; i++) { sc_dik[SDL_SCANCODE_F1 + i] = 0x3B + i; sc_vk[SDL_SCANCODE_F1 + i] = 0x70 + i; }
    sc_dik[SDL_SCANCODE_F11] = 0x57; sc_vk[SDL_SCANCODE_F11] = 0x7A; sc_dik[SDL_SCANCODE_F12] = 0x58; sc_vk[SDL_SCANCODE_F12] = 0x7B;
#define K(s, d, v) sc_dik[SDL_SCANCODE_##s] = d; sc_vk[SDL_SCANCODE_##s] = v;
    K(ESCAPE, 0x01, 0x1B) K(RETURN, 0x1C, 0x0D) K(SPACE, 0x39, 0x20) K(TAB, 0x0F, 0x09) K(BACKSPACE, 0x0E, 0x08)
    K(LSHIFT, 0x2A, 0x10) K(RSHIFT, 0x36, 0x10) K(LCTRL, 0x1D, 0x11) K(RCTRL, 0x9D, 0x11) K(LALT, 0x38, 0x12) K(RALT, 0xB8, 0x12)
    K(UP, 0xC8, 0x26) K(DOWN, 0xD0, 0x28) K(LEFT, 0xCB, 0x25) K(RIGHT, 0xCD, 0x27)
    K(PAGEUP, 0xC9, 0x21) K(PAGEDOWN, 0xD1, 0x22) K(HOME, 0xC7, 0x24) K(END, 0xCF, 0x23) K(INSERT, 0xD2, 0x2D) K(DELETE, 0xD3, 0x2E)
    K(MINUS, 0x0C, 0xBD) K(EQUALS, 0x0D, 0xBB) K(LEFTBRACKET, 0x1A, 0xDB) K(RIGHTBRACKET, 0x1B, 0xDD) K(SEMICOLON, 0x27, 0xBA)
    K(APOSTROPHE, 0x28, 0xDE) K(GRAVE, 0x29, 0xC0) K(BACKSLASH, 0x2B, 0xDC) K(COMMA, 0x33, 0xBC) K(PERIOD, 0x34, 0xBE) K(SLASH, 0x35, 0xBF)
    K(CAPSLOCK, 0x3A, 0x14) K(KP_ENTER, 0x9C, 0x0D) K(KP_PLUS, 0x4E, 0x6B) K(KP_MINUS, 0x4A, 0x6D) K(KP_MULTIPLY, 0x37, 0x6A) K(KP_DIVIDE, 0xB5, 0x6F)
    K(KP_0, 0x52, 0x60) K(KP_1, 0x4F, 0x61) K(KP_2, 0x50, 0x62) K(KP_3, 0x51, 0x63) K(KP_4, 0x4B, 0x64) K(KP_5, 0x4C, 0x65)
    K(KP_6, 0x4D, 0x66) K(KP_7, 0x47, 0x67) K(KP_8, 0x48, 0x68) K(KP_9, 0x49, 0x69) K(KP_PERIOD, 0x53, 0x6E) K(PAUSE, 0xC5, 0x13)
#undef K
}

/* With the Vulkan renderer on, the window is presented through the same GPU device (SDL's GPU renderer), so the
 * hi-res image can be shown without leaving the GPU. Otherwise, or if that fails, SDL picks a renderer. */
static void make_renderer(void) {
    ren_gpu = 0;
    if (gdev) {
        ren = SDL_CreateGPURenderer(gdev, win);
        if (ren) ren_gpu = 1;
        else fprintf(stderr, "[sdl] GPU renderer for the window failed (%s), using SDL's default\n", SDL_GetError());
    }
    if (!ren && !(ren = SDL_CreateRenderer(win, NULL))) { fprintf(stderr, "SDL renderer: %s\n", SDL_GetError()); exit(1); }
    extern int gfx_fps_mode(void);
    SDL_SetRenderVSync(ren, gfx_fps_mode() == 2 ? 0 : 1);     /* Frame rate: uncapped presents without vsync */
    fprintf(stderr, "[sdl] presenting with %s\n", SDL_GetRendererName(ren));
}
void sdl_apply_vsync(void) {
    extern int gfx_fps_mode(void);
    if (ren) SDL_SetRenderVSync(ren, gfx_fps_mode() == 2 ? 0 : 1);
}
void sdl_gpu_device(SDL_GPUDevice *d) {           /* called once the Vulkan renderer's device exists */
    gdev = d;
    if (!win) return;                             /* ensure_window will use it */
    if (tex) SDL_DestroyTexture(tex); tex = NULL; tex_w = 0;
    if (htex) SDL_DestroyTexture(htex); htex = NULL; htex_src = NULL;
    SDL_DestroyRenderer(ren); ren = NULL;
    make_renderer();
}
/* window size: VIPER_SCALE x the game's mode, else the Screen Resolution setting (640x480 ... 1024x768, or the Custom
 * size; gfxopts.c), kept within the desktop's usable area, same aspect */
static void window_size(int *pw, int *ph) {
    int ww, wh;
    if (getenv("VIPER_SCALE")) { int k = atoi(getenv("VIPER_SCALE")); if (k < 1) k = 1; *pw = dd_mode_w * k; *ph = dd_mode_h * k; return; }
    extern void gfx_window_size(int *w, int *h); gfx_window_size(&ww, &wh);
    SDL_Rect ub;
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &ub) && ub.w > 0 && ub.h > 0) {
        int mh = ub.h - 40;                        /* room for the title bar */
        if (wh > mh) { ww = ww * mh / wh; wh = mh; }
        if (ww > ub.w) { wh = wh * ub.w / ww; ww = ub.w; }
    }
    *pw = ww; *ph = wh;
}
/* the monitor the window is on (the primary one before the window exists), in pixels */
int sdl_monitor_size(int *w, int *h) {
    if (!SDL_WasInit(SDL_INIT_VIDEO)) return 0;
    SDL_DisplayID d = win ? SDL_GetDisplayForWindow(win) : SDL_GetPrimaryDisplay();
    const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(d ? d : SDL_GetPrimaryDisplay());
    if (!m || m->w <= 0 || m->h <= 0) return 0;
    *w = m->w; *h = m->h; return 1;
}
/* borderless fullscreen (the desktop's own mode) on or off, as Options > Graphics > Fullscreen says */
void sdl_apply_fullscreen(void) {
    if (!win) return;
    extern int gfx_fullscreen(void); int on = gfx_fullscreen();
    SDL_SetWindowFullscreenMode(win, NULL);           /* borderless: the desktop's own mode */
    SDL_SetWindowFullscreen(win, on);
    SDL_SyncWindow(win);
    if (!on) { extern void sdl_window_follow_force(void); sdl_window_follow_force(); }
    int w = 0, h = 0; SDL_GetWindowSizeInPixels(win, &w, &h);
    fprintf(stderr, "[sdl] %s (%dx%d)\n", on ? "fullscreen" : "windowed", w, h);
}
/* the Screen Resolution setting changed (Options page closed): resize the window to it */
static void follow(int force) {
    if (!win || getenv("VIPER_SCALE")) return;
    extern int gfx_fullscreen(void);
    if (gfx_fullscreen() || (!force && (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN))) return;
    int w, h; window_size(&w, &h);
    SDL_SetWindowSize(win, w, h);
    fprintf(stderr, "[sdl] window %dx%d (Screen Resolution)\n", w, h);
}
void sdl_window_follow(void) { follow(0); }
void sdl_window_follow_force(void) { follow(1); }   /* leaving fullscreen */
static void ensure_window(void) {
    if (win) return;
    init_maps();
    const char *s = getenv("VIPER_SHOT"); if (s) sscanf(s, "%d:%511s", &shot_at, shot_file);
    s = getenv("VIPER_EXIT_AFTER"); if (s) exit_after = strtoull(s, 0, 10);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) { fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); exit(1); }
    int ww, wh; window_size(&ww, &wh);
    /* not resizable: the size follows Options > Graphics > Screen Resolution (sdl_window_follow) */
    if (!(win = SDL_CreateWindow("Viper Racing (recompiled)", ww, wh, 0))) {
        fprintf(stderr, "SDL window: %s\n", SDL_GetError()); exit(1);
    }
    make_renderer();
    SDL_HideCursor();      /* the game draws its own cursor (it ran fullscreen); SDL hides ours only over this window */
    fprintf(stderr, "[sdl] window %dx%d (video driver %s)\n", ww, wh, SDL_GetCurrentVideoDriver());
    sdl_apply_fullscreen();
}

static u32 win_time(void) { return (u32)SDL_GetTicks(); }

void sdl_pump(void) {
    if (!win) return;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            fprintf(stderr, "[sdl] window closed\n"); fflush(NULL); exit(0);
        case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
            int down = e.type == SDL_EVENT_KEY_DOWN; SDL_Scancode sc = e.key.scancode;
            if (sc >= SDL_SCANCODE_COUNT) break;
            u8 dik = sc_dik[sc], vk = sc_vk[sc];
            if (dik) di_keys[dik] = down ? 0x80 : 0;
            if (down && sc == SDL_SCANCODE_RETURN && (e.key.mod & SDL_KMOD_ALT) && !e.key.repeat) {   /* Alt+Enter */
                extern int gfx_fullscreen(void); extern void gfx_set_fullscreen(int on);
                gfx_set_fullscreen(!gfx_fullscreen());
                break;
            }
            if (down && (sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER)) sdl_enter_count++;
            if (vk) {
                u32 lp = ((u32)(dik & 0x7f) << 16) | 1 | ((dik & 0x80) ? 1u << 24 : 0) | (down ? (e.key.repeat ? 1u << 30 : 0) : 0xC0000000u);
                int sys = (vk == 0x12) || (SDL_GetModState() & SDL_KMOD_ALT);
                msg_post(0, down ? (sys ? 0x104 : 0x100) : (sys ? 0x105 : 0x101), vk, lp);
            }
            break;
        }
        case SDL_EVENT_TEXT_INPUT:
            for (const char *c = e.text.text; *c; c++) if ((u8)*c < 128) msg_post(0, 0x102 /*WM_CHAR*/, (u8)*c, 1);
            break;
        case SDL_EVENT_MOUSE_MOTION: case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
            float x = e.type == SDL_EVENT_MOUSE_MOTION ? e.motion.x : e.button.x, y = e.type == SDL_EVENT_MOUSE_MOTION ? e.motion.y : e.button.y;
            SDL_RenderCoordinatesFromWindow(ren, x, y, &x, &y);
            if (pres_cw > 0 && pres_lh > 0) { x = (x - pres_ox) * pres_fw / pres_cw; y = y * pres_fh / pres_lh; }
            if (x < 0) x = 0; if (x > pres_fw - 1) x = pres_fw - 1; if (y < 0) y = 0; if (y > pres_fh - 1) y = pres_fh - 1;
            mouse_x = (int)x; mouse_y = (int)y;
            u32 lp = ((u32)(u16)mouse_y << 16) | (u16)mouse_x;
            if (e.type == SDL_EVENT_MOUSE_MOTION) msg_post(0, 0x200, mouse_buttons, lp);
            else {
                int b = e.button.button == SDL_BUTTON_LEFT ? 1 : e.button.button == SDL_BUTTON_RIGHT ? 2 : 16;
                int dn = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                if (dn) mouse_buttons |= b; else mouse_buttons &= ~b;
                u32 m = b == 1 ? (dn ? 0x201 : 0x202) : b == 2 ? (dn ? 0x204 : 0x205) : (dn ? 0x207 : 0x208);
                msg_post(0, m, mouse_buttons, lp);
            }
            break;
        }
        }
    }
}

static struct surf *last_front;
void sdl_surf_free(struct surf *s) { if (last_front == s) last_front = NULL; }
static void save_shot(void) {                    /* the game's frame (hi-res image if any), not the scaled window */
    struct surf *f = last_front; if (!f || f->bpp != 16) return;
    static u32 *hb; extern int gpu_compose_read(u32 *out);
    SDL_Surface *s;
    if (hires_frame && (hb = realloc(hb, (size_t)htex_w * htex_h * 4)) && gpu_compose_read(hb))
        s = SDL_CreateSurfaceFrom(htex_w, htex_h, SDL_PIXELFORMAT_XRGB8888, hb, htex_w * 4);
    else s = SDL_CreateSurfaceFrom(f->w, f->h, SDL_PIXELFORMAT_RGB565, G + f->data, f->pitch);
    if (s) { if (!SDL_SavePNG(s, shot_file)) fprintf(stderr, "[sdl] SavePNG: %s\n", SDL_GetError()); else fprintf(stderr, "[sdl] saved %s (frame %llu, %dx%d)\n", shot_file, (unsigned long long)frames, s->w, s->h); SDL_DestroySurface(s); }
}

/* scripted input for automated runs: VIPER_SCRIPT="frame:click:x,y;frame:key:VK;frame:shot:file.png" (logical 640x480 coords).
 * With VIPER_SCRIPT_MS=1 the numbers (and VIPER_EXIT_AFTER) are milliseconds since the window opened, not frames:
 * the same script then does the same thing at any frame rate. */
static int script_ms(void) { static int v = -1; if (v < 0) v = getenv("VIPER_SCRIPT_MS") != NULL; return v; }
static u64 script_clock(void) { static u64 t0; if (!t0) t0 = SDL_GetTicks(); return script_ms() ? SDL_GetTicks() - t0 : frames; }
static void do_action(const char *act, const char *arg) {
    if (!strcmp(act, "click")) {
        int x, y; sscanf(arg, "%d,%d", &x, &y); mouse_x = x; mouse_y = y; u32 lp = ((u32)y << 16) | (u16)x;
        msg_post(0, 0x200, 0, lp); msg_post(0, 0x201, 1, lp); msg_post(0, 0x202, 0, lp);
    } else if (!strcmp(act, "key")) {
        u32 vk = strtoul(arg, 0, 0); msg_post(0, 0x100, vk, 1); msg_post(0, 0x101, vk, 0xC0000001u);
        if (vk == 13) sdl_enter_count++;
    } else if (!strcmp(act, "wclick")) {                    /* a left click at window coordinates, through SDL */
        float x, y; sscanf(arg, "%f,%f", &x, &y); SDL_Event ev; memset(&ev, 0, sizeof ev);   /* {0} zeroes only the first member */
        ev.type = SDL_EVENT_MOUSE_MOTION; ev.motion.windowID = SDL_GetWindowID(win); ev.motion.x = x; ev.motion.y = y; SDL_PushEvent(&ev);
        memset(&ev, 0, sizeof ev); ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN; ev.button.windowID = SDL_GetWindowID(win);
        ev.button.button = SDL_BUTTON_LEFT; ev.button.down = true; ev.button.x = x; ev.button.y = y; SDL_PushEvent(&ev);
        ev.type = SDL_EVENT_MOUSE_BUTTON_UP; ev.button.down = false; SDL_PushEvent(&ev);
    } else if (!strcmp(act, "wkey")) {                      /* an SDL key press: wkey:SCANCODE[,alt] (40 = Return) */
        int sc = atoi(arg); SDL_Event ev; memset(&ev, 0, sizeof ev);
        ev.type = SDL_EVENT_KEY_DOWN; ev.key.windowID = SDL_GetWindowID(win); ev.key.scancode = (SDL_Scancode)sc;
        ev.key.down = true; ev.key.mod = strstr(arg, "alt") ? SDL_KMOD_LALT : 0; SDL_PushEvent(&ev);
        ev.type = SDL_EVENT_KEY_UP; ev.key.down = false; SDL_PushEvent(&ev);
    } else if (!strcmp(act, "type")) {                      /* text, as WM_CHAR messages */
        for (const char *c = arg; *c; c++) msg_post(0, 0x102, (u8)*c, 1);
    } else if (!strcmp(act, "dik")) {                       /* hold a DirectInput key: dik:0xC8=1 / =0 */
        unsigned k, v; sscanf(arg, "%x=%u", &k, &v); if (k < 256) di_keys[k] = v ? 0x80 : 0;
    } else if (!strcmp(act, "pad") || !strcmp(act, "padb")) {      /* virtual gamepad: pad:AXIS=float (SDL axis idx), padb:BUTTON=0/1 */
        extern void vpad_set(int, int, float); int k; float v; sscanf(arg, "%d=%f", &k, &v); vpad_set(k, act[3] == 'b', v);
    } else if (!strcmp(act, "wshot")) {
        snprintf(wshot_file, sizeof wshot_file, "%s", arg); wshot_at = frames + 1;
    } else if (!strcmp(act, "shot")) {
        snprintf(shot_file, sizeof shot_file, "%s", arg); shot_at = frames + 1;
    }
}
static void run_script(void) {
    static char *scr; static int init; static unsigned char fired[512];
    if (!init) { init = 1; const char *e = getenv("VIPER_SCRIPT"); if (e) scr = strdup(e); }
    if (!scr) return;
    u64 now = script_clock();
    char *dup = strdup(scr), *save = NULL; int idx = -1;
    for (char *t = strtok_r(dup, ";", &save); t; t = strtok_r(NULL, ";", &save)) {
        unsigned long long fr; char act[16], arg[256]; idx++;
        if (sscanf(t, "%llu:%15[^:]:%255s", &fr, act, arg) != 3) continue;
        if (script_ms() ? (fr > now || (idx < 512 && fired[idx])) : fr != frames) continue;
        if (idx < 512) fired[idx] = 1;
        fprintf(stderr, "[script] frame %llu: %s %s\n", fr, act, arg);
        do_action(act, arg);
    }
    free(dup);
}
/* VIPER_CMD_FILE=path: actions typed while the game runs, one "action:argument" per line (as in VIPER_SCRIPT,
 * without the time), run once and then removed: `echo click:560,260 > path`. Checked twice a second. */
static void run_cmd_file(void) {
    static const char *path; static int init; static u64 last;
    if (!init) { init = 1; path = getenv("VIPER_CMD_FILE"); }
    if (!path || SDL_GetTicks() - last < 500) return;
    last = SDL_GetTicks();
    FILE *f = fopen(path, "r"); if (!f) return;
    char line[300];
    while (fgets(line, sizeof line, f)) {
        char act[16], arg[256];
        if (sscanf(line, "%15[^:]:%255s", act, arg) == 2) { fprintf(stderr, "[cmd] %s %s\n", act, arg); do_action(act, arg); }
    }
    fclose(f); remove(path);
}

void present_hook(struct surf *f) {
    extern void gfxopts_poll(void); gfxopts_poll();
    run_script(); run_cmd_file(); last_front = f;
    ensure_window();
    if (!tex || tex_w != f->w || tex_h != f->h || tex_bpp != f->bpp) {
        if (tex) SDL_DestroyTexture(tex);
        SDL_PixelFormat pf = f->bpp == 16 ? SDL_PIXELFORMAT_RGB565 : f->bpp == 32 ? SDL_PIXELFORMAT_XRGB8888 : SDL_PIXELFORMAT_RGB24;
        tex = SDL_CreateTexture(ren, pf, SDL_TEXTUREACCESS_STREAMING, f->w, f->h);
        SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_PIXELART);   /* sharp, even at non-integer scales (fullscreen) */
        tex_w = f->w; tex_h = f->h; tex_bpp = f->bpp;
    }
    /* hi-res: the composed window image (gpu.c); through the GPU renderer it stays on the GPU, otherwise read back */
    extern SDL_GPUTexture *gpu_compose(struct surf *front, struct surf *back, int *w, int *h, int *ox, int *cw); extern int gpu_compose_read(u32 *out);
    int hw = 0, hh = 0, hox = 0, hcw = 0; SDL_GPUTexture *ht = gpu_compose(f, present_back, &hw, &hh, &hox, &hcw);
    hires_frame = 0;
    if (ht) {
        if (!htex || htex_w != hw || htex_h != hh || (ren_gpu && htex_src != (void *)ht)) {
            if (htex) SDL_DestroyTexture(htex);
            if (ren_gpu) {
                SDL_PropertiesID p = SDL_CreateProperties();
                SDL_SetPointerProperty(p, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, ht);
                SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ARGB8888);   /* = B8G8R8A8_UNORM */
                SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, hw);
                SDL_SetNumberProperty(p, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, hh);
                htex = SDL_CreateTextureWithProperties(ren, p);
                SDL_DestroyProperties(p);
            } else htex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, hw, hh);
            if (htex) SDL_SetTextureScaleMode(htex, SDL_SCALEMODE_LINEAR);
            else fprintf(stderr, "[sdl] hi-res texture: %s\n", SDL_GetError());
            htex_src = ht; htex_w = hw; htex_h = hh;
        }
        if (htex && !ren_gpu) {
            static u32 *buf; buf = realloc(buf, (size_t)hw * hh * 4);
            if (!gpu_compose_read(buf)) { SDL_DestroyTexture(htex); htex = NULL; }
            else SDL_UpdateTexture(htex, NULL, buf, hw * 4);
        }
        hires_frame = htex != NULL;
    }
    /* the game's own frame: only uploaded when it is what is shown */
    if (!hires_frame) {
        if (f->bpp == 8) {               /* palettized: expand through the attached palette */
            static u32 *rgb; rgb = realloc(rgb, f->w * f->h * 4);
            u32 *pal = f->palette ? (u32 *)f->palette->priv : NULL;
            for (int y = 0; y < f->h; y++) for (int x = 0; x < f->w; x++) { u32 e = pal ? pal[R8(f->data + y * f->pitch + x)] : 0; rgb[y * f->w + x] = ((e & 0xff) << 16) | (e & 0xff00) | ((e >> 16) & 0xff); }
            SDL_UpdateTexture(tex, NULL, rgb, f->w * 4);
        } else SDL_UpdateTexture(tex, NULL, G + f->data, f->pitch);
    }
    if (hires_frame) set_presentation(hw, hh, hox, hcw, f->w, f->h);
    else set_presentation(f->w, f->h, 0, f->w, f->w, f->h);
    SDL_RenderClear(ren);
    SDL_RenderTexture(ren, hires_frame ? htex : tex, NULL, NULL);
    frames++;
    fps_counter();
    net_notice_draw();
    { extern double prof_raster; static double last; static struct timespec t0; struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
      if (getenv("VIPER_PROF") && frames % 100 == 0) { double el = (t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) * 1e-9;
        extern double prof_wait, prof_present; static double lw, lp;
        if (t0.tv_sec) fprintf(stderr, "[prof] frame %llu: %.1f fps, raster %.0f%% (gpu wait %.0f%%), present %.0f%%\n", (unsigned long long)frames, 100 / el, 100 * (prof_raster - last) / el, 100 * (prof_wait - lw) / el, 100 * (prof_present - lp) / el);
        lw = prof_wait; lp = prof_present;
        { extern void raster_prof_report(double); raster_prof_report(100); }
        last = prof_raster; t0 = t; } }
    if (shot_at && frames == (u64)shot_at) save_shot();
    if (wshot_at && frames == (u64)wshot_at) {
        SDL_Surface *s = SDL_RenderReadPixels(ren, NULL);
        if (s) { SDL_SavePNG(s, wshot_file); fprintf(stderr, "[sdl] saved window %s (%dx%d)\n", wshot_file, s->w, s->h); SDL_DestroySurface(s); }
        else fprintf(stderr, "[sdl] RenderReadPixels: %s\n", SDL_GetError());
    }
    { extern double prof_present; Uint64 t0 = SDL_GetTicksNS(); SDL_RenderPresent(ren); prof_present += (SDL_GetTicksNS() - t0) * 1e-9; }
    sdl_pump();
    if (exit_after && script_clock() >= exit_after) { fprintf(stderr, "[sdl] exit after %llu frames\n", (unsigned long long)frames); fflush(NULL); exit(0); }
}
u64 sdl_frames(void) { return frames; }
void sdl_window_shown(void) { ensure_window(); }
u32 msg_time(void) { return win ? win_time() : 0; }
