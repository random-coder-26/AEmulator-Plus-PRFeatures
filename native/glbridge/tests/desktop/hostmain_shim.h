/* host.c with what Mesa only hands out through eglGetProcAddress (the top of hostmain.c) */
#pragma once
#include "hostshim.h"
#include "host.c"

/* Mesa's libEGL / libGLESv2 hand these out through eglGetProcAddress only; Android's export them */
#define FWD(ret, name, params, args) ret name params { static ret (*fp_) params; if (!fp_) fp_ = (void *)eglGetProcAddress(#name); return fp_ ? fp_ args : (ret)0; }
FWD(EGLImageKHR, eglCreateImageKHR, (EGLDisplay d, EGLContext c, EGLenum t, EGLClientBuffer b, const EGLint *a), (d, c, t, b, a))
FWD(EGLBoolean, eglDestroyImageKHR, (EGLDisplay d, EGLImageKHR i), (d, i))
FWD(EGLSyncKHR, eglCreateSyncKHR, (EGLDisplay d, EGLenum t, const EGLint *a), (d, t, a))
FWD(EGLBoolean, eglDestroySyncKHR, (EGLDisplay d, EGLSyncKHR s), (d, s))
FWD(EGLint, eglClientWaitSyncKHR, (EGLDisplay d, EGLSyncKHR s, EGLint f, EGLTimeKHR t), (d, s, f, t))
void glEGLImageTargetTexture2DOES(GLenum t, GLeglImageOES i) { static void (*f)(GLenum, GLeglImageOES); if (!f) f = (void *)eglGetProcAddress("glEGLImageTargetTexture2DOES"); if (f) f(t, i); }
EGLClientBuffer eglGetNativeClientBufferANDROID(const struct AHardwareBuffer *b) { (void)b; return 0; }
