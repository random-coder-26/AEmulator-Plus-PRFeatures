/* AEmulator Plus, 2026-12-26: the windows of the Tizen build of guest.c. GPL-3.0.
 *
 * Tizen's native window is an X window (the firmware's libEGL is Mali's, drawing through TBM / DRI2, none of which exists here).
 * Every EGL window surface gets one RGBA buffer in the program's memory the size of its X window; queueing it puts the pixels into
 * that window with XPutImage, and Enlightenment composites it like any software client's. Each surface has its own connection to
 * the server: the program's Display belongs to another thread. libX11 is taken at run time. Included by guest.c. */
#include <X11/Xlib.h>
#include <X11/Xutil.h>

static struct {
    int up;
    Display *(*open)(const char *);
    int (*close)(Display *);
    Status (*attrs)(Display *, Window, XWindowAttributes *);
    GC (*gc)(Display *, Drawable, unsigned long, XGCValues *);
    int (*freegc)(Display *, GC);
    XImage *(*image)(Display *, Visual *, unsigned, int, int, char *, unsigned, unsigned, int, int);
    int (*put)(Display *, Drawable, GC, XImage *, int, int, int, int, unsigned, unsigned);
    int (*sync)(Display *, Bool);
    int (*free)(void *);
    XErrorHandler (*onerror)(XErrorHandler);
} xl;

struct xwin {
    struct ANativeWindow win;           /* first: guest.c holds a pointer to this */
    struct ANativeWindowBuffer buf;
    uint8_t *pixels;                    /* RGBA, top row first */
    uint32_t *out;                      /* the same as the server wants it */
    size_t out_n;
    Display *dpy;
    Window id;
    Visual *visual;
    GC gc;
    int depth, w, h, refs;
};

/* A window can be destroyed while a frame is on its way (an app closing): not a reason to exit, which Xlib's handler would. */
static int x_ignore(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }

static int x_load(void) {
    if (xl.up) return xl.up > 0;
    void *h = dlopen("libX11.so.6", RTLD_NOW);
    xl.up = -1;
    if (!h) return 0;
#define X(f, n) if (!(*(void **)&xl.f = dlsym(h, n))) return 0;
    X(open, "XOpenDisplay") X(close, "XCloseDisplay") X(attrs, "XGetWindowAttributes") X(gc, "XCreateGC") X(freegc, "XFreeGC")
    X(image, "XCreateImage") X(put, "XPutImage") X(sync, "XSync") X(free, "XFree") X(onerror, "XSetErrorHandler")
#undef X
    xl.up = 1;
    return 1;
}

static int x_size(struct xwin *x) {
    XWindowAttributes a;
    if (!xl.attrs(x->dpy, x->id, &a) || a.width <= 0 || a.height <= 0) return 0;
    x->visual = a.visual; x->depth = a.depth;
    if (x->pixels && a.width == x->w && a.height == x->h) return 1;
    uint8_t *p = calloc((size_t)a.width * a.height, 4);
    if (!p) return 0;
    free(x->pixels);
    x->pixels = p; x->w = a.width; x->h = a.height;
    x->buf.width = x->buf.stride = a.width; x->buf.height = a.height;
    return 1;
}

static void x_ref(struct native_base *b) { (void)b; }
static int x_interval(struct ANativeWindow *w, int i) { (void)w; (void)i; return 0; }
static int x_query(const struct ANativeWindow *w, int what, int *value) {
    struct xwin *x = (struct xwin *)w;
    x_size(x);
    *value = what == 0 ? x->w : what == 1 ? x->h : what == 2 ? 1 /* RGBA_8888 */ : 0;
    return 0;
}
static int x_perform(struct ANativeWindow *w, int op, ...) { (void)w; (void)op; return 0; }
static int x_dequeue(struct ANativeWindow *w, struct ANativeWindowBuffer **b, int *fence) {
    struct xwin *x = (struct xwin *)w;
    if (!x_size(x)) return -1;
    *b = &x->buf; *fence = -1;
    return 0;
}
static int x_cancel(struct ANativeWindow *w, struct ANativeWindowBuffer *b, int fence) { (void)w; (void)b; (void)fence; return 0; }
static int x_queue(struct ANativeWindow *w, struct ANativeWindowBuffer *b, int fence) {
    struct xwin *x = (struct xwin *)w;
    (void)b; (void)fence;
    size_t n = (size_t)x->w * x->h;
    if (x->out_n < n) {
        free(x->out);
        x->out = malloc(n * 4);
        x->out_n = x->out ? n : 0;
    }
    if (!x->out) return -1;
    const uint8_t *s = x->pixels;
    for (size_t i = 0; i < n; i++, s += 4)
        x->out[i] = (uint32_t)s[3] << 24 | (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
    XImage *im = xl.image(x->dpy, x->visual, x->depth, ZPixmap, 0, (char *)x->out, x->w, x->h, 32, 0);
    if (!im) return -1;
    xl.put(x->dpy, x->id, x->gc, im, 0, 0, 0, 0, x->w, x->h);
    im->data = 0;
    xl.free(im);
    xl.sync(x->dpy, False);
    return 0;
}

static struct ANativeWindow *x11_window(void *native) {
    if (!x_load()) { LOG("Tizen: no libX11"); return 0; }
    struct xwin *x = calloc(1, sizeof *x);
    if (!x) return 0;
    x->id = (Window)(uintptr_t)native;
    xl.onerror(x_ignore);
    x->dpy = xl.open(0);
    if (!x->dpy || !x_size(x)) {
        LOG("Tizen: cannot draw into window 0x%lx", (unsigned long)x->id);
        if (x->dpy) xl.close(x->dpy);
        free(x);
        return 0;
    }
    x->gc = xl.gc(x->dpy, x->id, 0, 0);
    x->buf.format = 1;
    x->buf.common.incRef = x->buf.common.decRef = x->win.common.incRef = x->win.common.decRef = x_ref;
    x->win.common.version = sizeof x->win;
    x->win.setSwapInterval = x_interval; x->win.query = x_query; x->win.perform = x_perform;
    x->win.dequeueBuffer = x_dequeue; x->win.queueBuffer = x_queue; x->win.cancelBuffer = x_cancel;
    LOG("Tizen: window 0x%lx %dx%d depth %d", (unsigned long)x->id, x->w, x->h, x->depth);
    return &x->win;
}

static void x11_window_free(struct ANativeWindow *w) {
    struct xwin *x = (struct xwin *)w;
    xl.freegc(x->dpy, x->gc);
    xl.close(x->dpy);
    free(x->pixels);
    free(x->out);
    free(x);
}
