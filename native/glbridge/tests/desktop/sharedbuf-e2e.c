/* The shared window buffers without AHardwareBuffer (Android 5.0 - 7.1 hosts): host.c's own functions on Mesa. */
#include "hostmain_shim.h"
#include <assert.h>
static int fails, checks;
#define CHECK(x, what) do { checks++; if (!(x)) { fails++; printf("FAIL: %s\n", what); } } while (0)
#define W_ 64
#define H_ 32
static EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE }; static const EGLint pa[] = { EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_NONE };
/* what another context sees at (x,y) of the image */
static uint32_t sample(EGLImageKHR img, int x, int y) {
    GLuint t, f; uint32_t v = 0;
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, img);
    glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &v);
    glBindFramebuffer(GL_FRAMEBUFFER, 0); glDeleteFramebuffers(1, &f); glDeleteTextures(1, &t);
    return v;
}
int main(void) {
    static struct conn c; C = &c;
    int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv); c.fd = sv[0];
    PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    g_dpy = gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, 0);
    EGLint n = 0;
    assert(eglInitialize(g_dpy, 0, 0));
    EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    if (!eglChooseConfig(g_dpy, want, &g_cfg, 1, &n) || n < 1) { want[1] = EGL_OPENGL_ES2_BIT; g_es2 = 1; ca[1] = 2; }     /* (as GlHost.nativeStart) */
    assert(eglChooseConfig(g_dpy, want, &g_cfg, 1, &n) && n);
    ahb_init();
    CHECK(!g_use_ahb, "no AHardwareBuffer here");

    /* a caller with no context (a gralloc lock from a program that never touched GL) */
    struct hbuf *b = buf_get(1, W_, H_, 1);
    CHECK(b && b->img != EGL_NO_IMAGE_KHR, "buffer made with no context current");
    CHECK(eglGetCurrentContext() == EGL_NO_CONTEXT, "no context left current");
    if (!b) return 1;

    EGLContext mine = eglCreateContext(g_dpy, g_cfg, EGL_NO_CONTEXT, ca);
    EGLSurface pb = eglCreatePbufferSurface(g_dpy, g_cfg, pa);

    /* every pixel format of the guest, a stride wider than the window */
    enum { STRIDE = W_ + 5 };
    static uint8_t src[STRIDE * H_ * 4];
    for (int fmt = 1; fmt <= 4; fmt++) {
        int bpp = fmt <= 2 ? 4 : fmt == 3 ? 3 : 2;
        memset(src, 0, sizeof src);
        for (int y = 0; y < H_; y++) for (int x = 0; x < W_; x++) {
            uint8_t *p = src + (y * STRIDE + x) * bpp;
            int red = y < H_ / 2;                                  /* top half red, bottom half blue */
            if (fmt == 4) { uint16_t v = red ? 0xf800 : 0x001f; memcpy(p, &v, 2); }
            else { p[0] = red ? 255 : 0; p[2] = red ? 0 : 255; if (bpp == 4) p[3] = fmt == 1 ? 255 : 0; }
        }
        buf_fill(b, W_, H_, STRIDE, fmt, src, STRIDE * H_ * bpp);
        eglMakeCurrent(g_dpy, pb, pb, mine);
        CHECK(sample(b->img, 3, 1) == 0xff0000ffu, "first row seen by another context");
        CHECK(sample(b->img, W_ - 1, H_ - 1) == 0xffff0000u, "last row seen by another context");
        eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }

    /* rendering into the buffer from one context, the CPU reading it back */
    eglMakeCurrent(g_dpy, pb, pb, mine);
    GLuint t, f, keep;
    glGenTextures(1, &keep); glBindTexture(GL_TEXTURE_2D, keep);
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, b->img);
    glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    glClearColor(0, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    glBindTexture(GL_TEXTURE_2D, keep);
    b->sync = eglCreateSyncKHR(g_dpy, EGL_SYNC_FENCE_KHR, 0); glFlush();
    b->gpu = 1; b->frame = 1;
    buf_read(1, 1, W_, H_);
    uint32_t ok = 0; static uint32_t got[W_ * H_];
    CHECK(recv(sv[1], &ok, 4, MSG_WAITALL) == 4 && ok == 1, "read answered");
    if (ok) CHECK(recv(sv[1], got, sizeof got, MSG_WAITALL) == sizeof got && got[0] == 0xff00ff00u && got[W_ * H_ - 1] == 0xff00ff00u, "rendered pixels read back");
    GLint bound = 0, fb = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound); glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
    CHECK(eglGetCurrentContext() == mine && eglGetCurrentSurface(EGL_DRAW) == pb, "caller's context restored");
    CHECK((GLuint)bound == keep && (GLuint)fb == f, "caller's bindings untouched");

    /* a resize replaces the storage; a new allocation from inside a context leaves it current */
    b = buf_get(1, 16, 16, 1);
    CHECK(b && b->w == 16 && eglGetCurrentContext() == mine, "resized");
    for (int i = 0; i < 600; i++) buf_get(100 + i, 8, 8, 1);       /* more than the table: old ones are recycled */
    CHECK(buf_get(699, 8, 8, 0) != 0, "recycling");
    CHECK(glGetError() == GL_NO_ERROR, "no GL error in the caller");
    printf("shared buffers without AHardwareBuffer: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
