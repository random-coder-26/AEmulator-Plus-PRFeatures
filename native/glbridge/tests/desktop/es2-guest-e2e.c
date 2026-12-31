/* What a program is offered by the guest driver (guest.c) when the host renderer has GLES 2.0 only (AEMU_CAP_ES2_HOST), and when it has
 * GLES 3. Added for AEmulator Plus (2026-12-30). The test reads what the host says it is (the capability) and checks the driver against it:
 * ES 2 host: no EGL_OPENGL_ES3_BIT on any config, an ES 3 context is refused with EGL_BAD_ATTRIBUTE, an ES 2 one is made and draws;
 * ES 3 host: the ES 3 bit is there and an ES 3 context is made. */
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include "../../guest.c"
int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    (void)prio; va_list ap; va_start(ap, fmt);
    if (getenv("GL_VERBOSE")) { fprintf(stderr, "  [%s] ", tag); vfprintf(stderr, fmt, ap); fputc('\n', stderr); }
    va_end(ap); return 0;
}
int __system_property_get(const char *name, char *value) { (void)name; value[0] = 0; return 0; }
static int bad, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)
int main(void) {
    int tries = 0;
    setvbuf(stdout, 0, _IOLBF, 0);
    for (; tries < 50; tries++) { struct ts *T = ts_get(); if (T) break; usleep(100000); }
    if (tries == 50) { printf("no host at %s: start hostmain first (see run-es2-guest.sh)\n", AEMU_GL_SOCKET); return 2; }
    int es2 = (ts_get()->caps & AEMU_CAP_ES2_HOST) != 0;
    printf("guest driver against a GLES %d host\n", es2 ? 2 : 3);
    CHECK(solo());
    CHECK(host_es2() == es2);
    EGLDisplay d = eglGetDisplay(0);
    CHECK(eglInitialize(d, 0, 0));
    /* every config: the ES 3 bit is there only on an ES 3 host (renderable type and conformance), ES and ES 2 always */
    EGLConfig all[32]; EGLint n = 0;
    CHECK(eglGetConfigs(d, all, 32, &n) && n > 0);
    int es3_cfgs = 0, es2_cfgs = 0;
    for (int i = 0; i < n; i++) {
        EGLint r = 0, cf = 0;
        CHECK(eglGetConfigAttrib(d, all[i], 0x3040, &r) && eglGetConfigAttrib(d, all[i], 0x3042, &cf));
        if (r & 0x40) es3_cfgs++;
        if ((r & 0x5) == 0x5) es2_cfgs++;
        CHECK(((cf & 0x40) != 0) == ((r & 0x40) != 0));
    }
    CHECK(es2_cfgs == n);
    CHECK(es2 ? es3_cfgs == 0 : es3_cfgs == n);
    /* a program asking for an ES 3 config: matches on an ES 3 host, nothing on an ES 2 one */
    const EGLint want3[] = { 0x3040, 0x40, 0x3024, 8, 0x3023, 8, 0x3022, 8, EGL_NONE };
    const EGLint want2[] = { 0x3040, 0x4, 0x3024, 8, 0x3023, 8, 0x3022, 8, EGL_NONE };
    EGLConfig c3 = 0, c2 = 0; EGLint n3 = 0, n2 = 0;
    CHECK(eglChooseConfig(d, want3, &c3, 1, &n3));
    CHECK(eglChooseConfig(d, want2, &c2, 1, &n2) && n2 == 1);
    CHECK(es2 ? n3 == 0 : n3 == 1);
    /* contexts */
    const EGLint v3[] = { 0x3098, 3, EGL_NONE }, v2[] = { 0x3098, 2, EGL_NONE };
    t_err = EGL_SUCCESS;
    EGLContext x3 = eglCreateContext(d, c2, 0, v3);
    if (es2) { CHECK(x3 == 0); CHECK(eglGetError() == 0x3004); }
    else CHECK(x3 != 0);
    EGLContext x2 = eglCreateContext(d, c2, 0, v2);
    CHECK(x2 != 0);
    /* an ES 2 context works: it is current and the host answers its strings (the version the guest is told) */
    const EGLint pb[] = { 0x3057, 8, 0x3056, 8, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(d, c2, pb);
    CHECK(s != 0 && eglMakeCurrent(d, s, s, x2));
    const char *ver = (const char *)glGetString(0x1F02), *sl = (const char *)glGetString(0x8B8C);
    CHECK(ver != 0 && sl != 0);
    if (ver && sl) {
        printf("GL_VERSION=[%.40s] GLSL=[%s]\n", ver, sl);
        CHECK(es2 ? !strncmp(ver, "OpenGL ES 2.0", 13) && !strncmp(sl, "OpenGL ES GLSL ES 1.", 20) : !strncmp(ver, "OpenGL ES 3.", 12));
    }
    glClearColor(0, 1, 0, 1); glClear(0x4000);
    GLuint px = 0; glReadPixels(1, 1, 1, 1, 0x1908, 0x1401, &px);
    CHECK(px == 0xff00ff00u);
    CHECK(glGetError() == 0);
    printf("%s: %d checks, %d failed\n", "es2 guest end to end", checks, bad);
    return bad != 0;
}
