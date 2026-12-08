/* Minimal X input injector for driving games inside a headless gamescope/Xvfb display (no xdotool needed).
 *   xtool click X Y | move X Y | key KEYSYM | keydown KEYSYM | keyup KEYSYM | sleep MS | shot FILE.ppm   (several per call)
 * shot grabs the topmost visible top-level window (XGetImage on a composite-redirected window returns its contents).
 * Build: gcc -O2 -o build/xtool tools/xtool.c -lX11 /usr/lib64/libXtst.so.6 */
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int XTestFakeMotionEvent(Display *, int, int, int, unsigned long);
int XTestFakeButtonEvent(Display *, unsigned int, Bool, unsigned long);
int XTestFakeKeyEvent(Display *, unsigned int, Bool, unsigned long);
static int xerr;
static int on_xerr(Display *d, XErrorEvent *e) { (void)d; xerr = e->error_code; return 0; }
static int grab(Display *d, Window w, const char *file) {
    XWindowAttributes wa; if (!XGetWindowAttributes(d, w, &wa) || wa.map_state != IsViewable) return 1;
    int sw = DisplayWidth(d, DefaultScreen(d)), sh = DisplayHeight(d, DefaultScreen(d)), rx, ry; Window c;
    XTranslateCoordinates(d, w, DefaultRootWindow(d), 0, 0, &rx, &ry, &c);
    int x0 = rx < 0 ? -rx : 0, y0 = ry < 0 ? -ry : 0;                    /* clip to the visible screen area */
    int ww = wa.width - x0, hh = wa.height - y0;
    if (rx + x0 + ww > sw) ww = sw - rx - x0; if (ry + y0 + hh > sh) hh = sh - ry - y0;
    if (ww <= 0 || hh <= 0) return 1;
    xerr = 0; XImage *im = XGetImage(d, w, x0, y0, ww, hh, AllPlanes, ZPixmap); XSync(d, False);
    if (!im || xerr) return 1;
    FILE *f = fopen(file, "wb"); if (!f) return 1;
    fprintf(f, "P6\n%d %d\n255\n", ww, hh);
    for (int y = 0; y < hh; y++) for (int x = 0; x < ww; x++) {
        unsigned long px = XGetPixel(im, x, y); unsigned char c3[3] = {(px >> 16) & 255, (px >> 8) & 255, px & 255}; fwrite(c3, 1, 3, f); }
    fclose(f); XDestroyImage(im); return 0;
}
static int shot(Display *d, const char *file) {        /* topmost visible top-level window (stacking order), then the root */
    XSetErrorHandler(on_xerr);
    Window root = DefaultRootWindow(d), r, p, *kids = NULL; unsigned n = 0;
    XQueryTree(d, root, &r, &p, &kids, &n);                /* children come bottom-to-top */
    for (int i = (int)n - 1; i >= 0; i--) {
        XWindowAttributes wa;
        if (!XGetWindowAttributes(d, kids[i], &wa) || wa.map_state != IsViewable || wa.width < 320 || wa.height < 200) continue;
        if (!grab(d, kids[i], file)) { XFree(kids); return 0; }
    }
    if (kids) XFree(kids);
    if (!grab(d, root, file)) return 0;
    fprintf(stderr, "xtool: capture failed\n"); return 1;
}
int main(int argc, char **argv) {
    Display *d = XOpenDisplay(NULL); if (!d) { fprintf(stderr, "xtool: cannot open display\n"); return 1; }
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "click") || !strcmp(argv[i], "move")) {
            int x = atoi(argv[++i]), y = atoi(argv[++i]);
            XTestFakeMotionEvent(d, -1, x + 6, y + 6, 0); XSync(d, False); usleep(60000);   /* nudge so the game sees a hover */
            XTestFakeMotionEvent(d, -1, x, y, 0); XSync(d, False); usleep(120000);
            if (argv[i - 2][0] == 'c') { XTestFakeButtonEvent(d, 1, True, 0); XSync(d, False); usleep(80000); XTestFakeButtonEvent(d, 1, False, 0); }
        } else if (!strcmp(argv[i], "key") || !strcmp(argv[i], "keydown") || !strcmp(argv[i], "keyup")) {
            const char *a = argv[i]; KeySym ks = XStringToKeysym(argv[++i]); KeyCode kc = XKeysymToKeycode(d, ks);
            if (!kc) { fprintf(stderr, "xtool: unknown key %s\n", argv[i]); continue; }
            if (strcmp(a, "keyup")) XTestFakeKeyEvent(d, kc, True, 0);
            if (!strcmp(a, "key")) { XSync(d, False); usleep(80000); }
            if (strcmp(a, "keydown")) XTestFakeKeyEvent(d, kc, False, 0);
        } else if (!strcmp(argv[i], "shot")) { shot(d, argv[++i]);
        } else if (!strcmp(argv[i], "sleep")) { XSync(d, False); usleep(atoi(argv[++i]) * 1000); }
        XSync(d, False);
    }
    XCloseDisplay(d); return 0;
}
