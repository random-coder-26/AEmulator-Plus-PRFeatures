/* A guest window's frame into the host's shared buffer (OP_SWAP_BUF, swap_buf in host.c) on Mesa, on a GLES 3 host and on a GLES 2.0 one
 * (g_es2: no glBlitFramebuffer, the frame is read back and written the other way up by the CPU, copy_window_es2). Added for AEmulator Plus
 * (2026-12-30). The window is drawn red in its top half and blue in its bottom half; the buffer must show red in its first rows. */
#include "hostmain_shim.h"
#include <assert.h>
static int fails, checks;
#define CHECK(x, what) do { checks++; if (!(x)) { fails++; printf("FAIL: %s\n", what); } } while (0)
#define W_ 64
#define H_ 32
static EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
static const EGLint pa[] = { EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_NONE };
/* what another context sees at (x,y) of the image (row 0: the first row of the buffer's memory) */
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
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint want[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    if (!eglChooseConfig(g_dpy, want, &g_cfg, 1, &n) || n < 1) { want[1] = EGL_OPENGL_ES2_BIT; g_es2 = 1; ca[1] = 2; }
    assert(eglChooseConfig(g_dpy, want, &g_cfg, 1, &n) && n);
    ahb_init();
    printf("swap_buf on a GLES %d host\n", g_es2 ? 2 : 3);

    /* the guest's window context, a window (key 7) of W_ x H_ made current like OP_MAKE_CURRENT does */
    uint32_t id = ctx_create(0, g_es2 ? 2 : 3);
    CHECK(id != 0, "context made");
    CHECK(make_current(id, 7, W_, H_, 0), "window made current");
    CHECK(C->ctx && C->surf && C->surf->fbo, "window has a framebuffer");
    GLint bound = -1;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
    CHECK((GLuint)bound == surf_fb(C->surf), "framebuffer 0 of the guest is the window");
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, H_ / 2, W_, H_ - H_ / 2); glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);     /* (GL's y goes up: the top half of the picture) */
    glScissor(0, 0, W_, H_ / 2); glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    CHECK(glGetError() == GL_NO_ERROR, "no GL error drawing the window");

    swap_buf(W_, H_, 42, 1, 1);
    struct hbuf *b = buf_get(42, W_, H_, 0);
    CHECK(b != 0, "the host has a buffer 42 after the swap");
    CHECK(b && b->gpu == 1 && b->frame == 1 && b->gen == 1, "the buffer is marked newer than the guest's memory, frame 1");
    CHECK(glGetError() == GL_NO_ERROR, "no GL error in swap_buf");
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
    CHECK((GLuint)bound == surf_fb(C->surf), "the guest's framebuffer binding is back");
    GLboolean sc = glIsEnabled(GL_SCISSOR_TEST);
    CHECK(!sc, "the guest's scissor state is back");
    release_current();

    /* what another context sees in the buffer */
    EGLContext mine = eglCreateContext(g_dpy, g_cfg, EGL_NO_CONTEXT, ca);
    EGLSurface pb = eglCreatePbufferSurface(g_dpy, g_cfg, pa);
    CHECK(mine != EGL_NO_CONTEXT && eglMakeCurrent(g_dpy, pb, pb, mine), "a second context");
    if (b) {
        buf_wait(b);
        CHECK(sample(b->img, 3, 1) == 0xff0000ffu, "first rows of the buffer are the window's top half (red)");
        CHECK(sample(b->img, W_ - 1, H_ - 2) == 0xffff0000u, "last rows of the buffer are the window's bottom half (blue)");
        CHECK(sample(b->img, W_ / 2, H_ / 2 - 1) == 0xff0000ffu && sample(b->img, W_ / 2, H_ / 2) == 0xffff0000u, "the halves meet in the middle");
    }
    /* the guest's gralloc fetching it (OP_BUF_READ): the same pixels, first row first */
    eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    buf_read(42, 1, W_, H_);
    uint32_t ok = 0; static uint32_t got[W_ * H_];
    CHECK(recv(sv[1], &ok, 4, MSG_WAITALL) == 4 && ok == 1, "read answered");
    if (ok) CHECK(recv(sv[1], got, sizeof got, MSG_WAITALL) == sizeof got && got[0] == 0xff0000ffu && got[W_ * H_ - 1] == 0xffff0000u, "read-back rows: red first, blue last");
    printf("swap_buf end to end: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
