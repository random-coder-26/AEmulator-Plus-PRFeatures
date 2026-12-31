/*
 * Added for AEmulator Plus. GPL-3.0.
 *
 * libaemu_tizen5.so: preloaded into the compositor (Enlightenment) of a Tizen 5.x guest. The firmware's display stack is
 * libtdm with a backend for the SoC (exynos deconfb) that needs a DRM device. libtdm ships "libtdm-dummy", a backend that has
 * no hardware: it takes the buffers and does nothing with them, and reports a 640x480 screen. The backend is made the default
 * one (see Tizen5.prepare) and this library turns it into the panel:
 *   - the dummy registers its function tables with libtdm; this library registers them again with three entries replaced
 *     (found by the dummy's own symbol names, so no table layout is assumed): the output's capability and current mode say
 *     what the app's screen is (AEMU_FB_WIDTH x AEMU_FB_HEIGHT), and a buffer set on a layer is copied to the framebuffer.
 *   - the framebuffer is /dev/graphics/fb0 (what the app's screen view reads), in the format its ioctls report.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <linux/fb.h>

typedef void *tdm_ptr;
typedef int tdm_error;

/* tbm_surface_info_s of libtbm */
typedef struct { uint8_t *ptr; uint32_t size, offset, stride; } plane_t;
typedef struct { uint32_t width, height, format, bpp, size, num_planes; plane_t planes[4]; } surf_info_t;

#define WORDS 64
#define TBM_FORMAT_ARGB8888 0x34325241u
#define TBM_FORMAT_XRGB8888 0x34325258u
#define TBM_FORMAT_ABGR8888 0x34324241u
#define TBM_FORMAT_XBGR8888 0x34324258u
#define TBM_FORMAT_RGB565   0x36314752u

static int trace, verbose;
static int fbw, fbh, fbbpp, fbstride, fbfd = -1;
static uint8_t *fbmem;
static size_t fbsize;

static int (*p_map)(void *, int, surf_info_t *);
static int (*p_unmap)(void *);

static int envInt(const char *n, int def) { const char *v = getenv(n); return v && atoi(v) > 0 ? atoi(v) : def; }

#define LOG(...) do { if (trace) { fprintf(stderr, "aemu5: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* the framebuffer, as aemu_drv.c opens it (a plain file named by AEMU_FB serves a PC test) */
static int fb_open(void)
{
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    const char *env;
    if (fbmem) return 1;
    env = getenv("AEMU_FB");
    fbfd = env ? open(env, O_RDWR) : -1;
    if (fbfd < 0) fbfd = open("/dev/graphics/fb0", O_RDWR);
    if (fbfd < 0) fbfd = open("/dev/fb0", O_RDWR);
    if (fbfd < 0) return 0;
    fbw = envInt("AEMU_FB_WIDTH", 0);
    fbh = envInt("AEMU_FB_HEIGHT", 0);
    fbbpp = envInt("AEMU_FB_BPP", 0);
    memset(&var, 0, sizeof var);
    memset(&fix, 0, sizeof fix);
    if (ioctl(fbfd, FBIOGET_VSCREENINFO, &var) == 0 && var.xres && var.yres) {
        fbw = var.xres; fbh = var.yres; fbbpp = var.bits_per_pixel;
        if (ioctl(fbfd, FBIOGET_FSCREENINFO, &fix) != 0) fix.line_length = 0;
    }
    if (fbw <= 0 || fbh <= 0) return 0;
    if (fbbpp != 16) fbbpp = 32;
    fbstride = fix.line_length ? (int)fix.line_length : fbw * fbbpp / 8;
    fbsize = (size_t)fbstride * fbh;
    if (lseek(fbfd, 0, SEEK_END) >= 0 && lseek(fbfd, 0, SEEK_END) < (off_t)fbsize) (void)ftruncate(fbfd, fbsize);
    fbmem = mmap(NULL, fbsize, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
    if (fbmem == MAP_FAILED) { fbmem = NULL; return 0; }
    LOG("framebuffer %dx%d %d bpp stride %d", fbw, fbh, fbbpp, fbstride);
    return 1;
}

static void present(void *surface)
{
    surf_info_t info;
    int y, x, w, h, swap, alpha;
    if (!surface || !fb_open()) return;
    if (!p_map) {
        p_map = dlsym(RTLD_DEFAULT, "tbm_surface_map");
        p_unmap = dlsym(RTLD_DEFAULT, "tbm_surface_unmap");
        if (!p_map || !p_unmap) return;
    }
    memset(&info, 0, sizeof info);
    if (p_map(surface, 1 /* TBM_SURF_OPTION_READ */, &info) != 0) { LOG("tbm_surface_map failed"); return; }
    w = info.width < (uint32_t)fbw ? (int)info.width : fbw;
    h = info.height < (uint32_t)fbh ? (int)info.height : fbh;
    swap = info.format == TBM_FORMAT_ABGR8888 || info.format == TBM_FORMAT_XBGR8888;
    alpha = info.format == TBM_FORMAT_ARGB8888 || info.format == TBM_FORMAT_ABGR8888;
    (void)alpha;
    if (info.planes[0].ptr && (info.bpp == 32 || info.format == TBM_FORMAT_RGB565)) {
        for (y = 0; y < h; y++) {
            uint8_t *line = fbmem + (size_t)y * fbstride;
            if (info.format == TBM_FORMAT_RGB565) {
                const uint16_t *s = (const uint16_t *)(info.planes[0].ptr + (size_t)y * info.planes[0].stride);
                if (fbbpp == 16) memcpy(line, s, (size_t)w * 2);
                else {
                    uint32_t *d = (uint32_t *)line;
                    for (x = 0; x < w; x++) {
                        uint32_t p = s[x], r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
                        *d++ = 0xff000000u | (((b << 3) | (b >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8) | ((r << 3) | (r >> 2));
                    }
                }
                continue;
            }
            const uint32_t *s = (const uint32_t *)(info.planes[0].ptr + (size_t)y * info.planes[0].stride);
            if (fbbpp == 16) {
                uint16_t *d = (uint16_t *)line;
                for (x = 0; x < w; x++) {
                    uint32_t p = s[x];
                    if (swap) p = (p & 0xff00ff00u) | ((p & 0xff) << 16) | ((p >> 16) & 0xff);
                    *d++ = (uint16_t)(((p >> 8) & 0xf800) | ((p >> 5) & 0x07e0) | ((p >> 3) & 0x001f));
                }
            } else {
                uint32_t *d = (uint32_t *)line;
                for (x = 0; x < w; x++) {
                    uint32_t p = s[x];
                    /* the emulator's 32-bit screens are RGBA in memory; ARGB8888 is BGRA in memory */
                    *d++ = swap ? (p | 0xff000000u)
                                : 0xff000000u | ((p & 0xff) << 16) | (p & 0xff00) | ((p >> 16) & 0xff);
                }
            }
        }
    }
    p_unmap(surface);
}

/* ---- the tables ---- */
static tdm_error (*o_out_caps)(tdm_ptr, void *);
static tdm_error (*o_out_get_mode)(tdm_ptr, const void **);
static tdm_error (*o_layer_set_buffer)(tdm_ptr, void *);

/* tdm_output_mode: clock, hdisplay, hsync_start, hsync_end, htotal, hskew, vdisplay, vsync_start, vsync_end, vtotal, vscan, vrefresh, flags, type, name[32] */
static void fix_mode(uint32_t *m)
{
    int w = envInt("AEMU_FB_WIDTH", 360), h = envInt("AEMU_FB_HEIGHT", 360);
    if (!m) return;
    m[1] = w; m[2] = w + 16; m[3] = w + 32; m[4] = w + 48; m[5] = 0;
    m[6] = h; m[7] = h + 4; m[8] = h + 6; m[9] = h + 16; m[10] = 0;
    m[11] = 60;
    m[0] = (uint32_t)((uint64_t)m[4] * m[9] * 60 / 1000);
}

/* tdm_caps_output: maker, model, name (64 each), status, type, type_id, mode_count, modes*, prop_count, props*, mmWidth, mmHeight, subpixel, min_w..max_h, preferred_align, cursor..., capabilities */
static tdm_error w_out_caps(tdm_ptr output, void *caps)
{
    tdm_error r = o_out_caps(output, caps);
    uint8_t *c = caps;
    uint32_t *count = (uint32_t *)(c + 204);
    uint32_t **modes = (uint32_t **)(c + 208);
    int dpi = envInt("AEMU_DPI", 282);
    int w = envInt("AEMU_FB_WIDTH", 360), h = envInt("AEMU_FB_HEIGHT", 360), i;
    if (r != 0) return r;
    for (i = 0; i < (int)*count && *modes; i++) fix_mode(*modes + i * 30 /* sizeof tdm_output_mode (120) / 4 */);
    *(uint32_t *)(c + 220) = (uint32_t)(w * 254 / (dpi * 10));
    *(uint32_t *)(c + 224) = (uint32_t)(h * 254 / (dpi * 10));
    *(int *)(c + 232) = 0; *(int *)(c + 236) = 0; *(int *)(c + 240) = w; *(int *)(c + 244) = h;
    LOG("output caps: %dx%d", w, h);
    return r;
}

static tdm_error w_out_get_mode(tdm_ptr output, const void **mode)
{
    tdm_error r = o_out_get_mode(output, mode);
    if (r == 0 && mode && *mode) fix_mode((uint32_t *)*mode);
    return r;
}

static tdm_error w_layer_set_buffer(tdm_ptr layer, void *surface)
{
    tdm_error r = o_layer_set_buffer(layer, surface);
    if (r == 0) present(surface);
    return r;
}

/* copy the table, replace what the dummy backend registered under these names, register the copy */
static void patch(void *src, void **dst)
{
    int i;
    memset(dst, 0, WORDS * sizeof(void *));
    memcpy(dst, src, WORDS * sizeof(void *));
    for (i = 0; i < WORDS; i++) {
        Dl_info di;
        if (!dst[i] || !dladdr(dst[i], &di) || !di.dli_sname || di.dli_saddr != dst[i]) continue;
        if (!strcmp(di.dli_sname, "dummy_output_get_capability")) { o_out_caps = dst[i]; dst[i] = (void *)w_out_caps; LOG("output caps at slot %d", i); }
        else if (!strcmp(di.dli_sname, "dummy_output_get_mode")) { o_out_get_mode = dst[i]; dst[i] = (void *)w_out_get_mode; LOG("output mode at slot %d", i); }
        else if (!strcmp(di.dli_sname, "dummy_layer_set_buffer")) { o_layer_set_buffer = dst[i]; dst[i] = (void *)w_layer_set_buffer; LOG("layer buffer at slot %d", i); }
    }
}

static tdm_error forward(const char *name, tdm_ptr display, void *table, int patchit)
{
    static tdm_error (*fn[3])(tdm_ptr, void *);
    void *copy[WORDS];
    int k = name[strlen(name) - 1] == 'y' ? 0 : name[strlen(name) - 1] == 't' ? 1 : 2;   /* display, output, layer */
    if (!fn[k]) fn[k] = dlsym(RTLD_NEXT, name);
    if (!fn[k]) return -1;
    if (patchit) { patch(table, copy); table = copy; }
    return fn[k](display, table);
}

tdm_error tdm_backend_register_func_display(tdm_ptr display, void *t) { return forward("tdm_backend_register_func_display", display, t, 0); }
tdm_error tdm_backend_register_func_output(tdm_ptr display, void *t) { return forward("tdm_backend_register_func_output", display, t, 1); }
tdm_error tdm_backend_register_func_layer(tdm_ptr display, void *t) { return forward("tdm_backend_register_func_layer", display, t, 1); }

__attribute__((constructor)) static void init(void) { const char *t = getenv("AEMU_TRACE"); trace = t != NULL; verbose = t && atoi(t) >= 2; }

/* tracing of what the compositor asks of libtdm (AEMU_TRACE=1) */
#define SPY(ret, name, proto, args) \
    ret name proto { static ret (*real) proto; if (!real) real = dlsym(RTLD_NEXT, #name); LOG(#name); return real args; }
SPY(tdm_error, tdm_layer_commit, (tdm_ptr l, void *h, void *d), (l, h, d))
SPY(tdm_error, tdm_layer_set_buffer, (tdm_ptr l, void *b), (l, b))
SPY(tdm_error, tdm_output_commit, (tdm_ptr o, int s, void *h, void *d), (o, s, h, d))
SPY(tdm_error, tdm_output_set_dpms, (tdm_ptr o, int m), (o, m))
SPY(tdm_error, tdm_output_set_mode, (tdm_ptr o, const void *m), (o, m))
SPY(tdm_error, tdm_layer_set_info, (tdm_ptr l, void *i), (l, i))
SPY(tdm_error, tdm_layer_unset_buffer, (tdm_ptr l), (l))

/* Tizen logs through dlog; without its daemon the messages are lost. With AEMU_TRACE they go to stderr. */
#include <stdarg.h>
static int vlog(int prio, const char *tag, const char *fmt, va_list ap)
{
    if (!trace || (prio < 4 && !verbose)) return 0;
    fprintf(stderr, "dlog[%d] %s: ", prio, tag ? tag : "?");
    vfprintf(stderr, fmt, ap);
    if (!fmt || !*fmt || fmt[strlen(fmt) - 1] != '\n') fputc('\n', stderr);
    return 0;
}
int dlog_print(int prio, const char *tag, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog(prio, tag, fmt, ap); va_end(ap); return 0; }
int __dlog_print(int id, int prio, const char *tag, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vlog(prio, tag, fmt, ap); va_end(ap); return 0; }
int dlog_vprint(int prio, const char *tag, const char *fmt, va_list ap) { return vlog(prio, tag, fmt, ap); }
int __dlog_vprint(int id, int prio, const char *tag, const char *fmt, va_list ap) { return vlog(prio, tag, fmt, ap); }

/*
 * Tizen's services identify a caller by its SMACK label, read from the peer of a socket (SO_PEERSEC) and handed to cynara. The host kernel has
 * no SMACK, so the question fails and buxton2d (vconf) and amd then refuse everyone. Without a label every caller is "System" (a trusted
 * service); the policy the firmware ships for that label is applied as on a device.
 */
#include <errno.h>
#include <sys/socket.h>
static unsigned aemu_uid(void);
static unsigned aemu_gid(void);
#ifndef SO_PEERSEC
#define SO_PEERSEC 31
#endif
int getsockopt(int fd, int level, int name, void *val, socklen_t *len)
{
    static int (*real)(int, int, int, void *, socklen_t *);
    int r;
    if (!real) real = dlsym(RTLD_NEXT, "getsockopt");
    r = real(fd, level, name, val, len);
    if (r == 0 && level == SOL_SOCKET && name == SO_PEERCRED && val && len && *len >= 12) {
        unsigned *c = val;   /* struct ucred: pid, uid, gid */
        c[1] = (unsigned)aemu_uid();
        c[2] = (unsigned)aemu_gid();
        return 0;
    }
    if (r < 0 && level == SOL_SOCKET && name == SO_PEERSEC && len) {
        /* as the kernel answers: the label with its end, or ERANGE and the size when the buffer is too small */
        if (!val || *len < 7) { *len = 7; errno = ERANGE; return -1; }
        memcpy(val, "System", 7);
        *len = 7;
        LOG("SO_PEERSEC of fd %d answered \"System\"", fd);
        return 0;
    }
    return r;
}

/*
 * One host user runs every program of the guest, but Tizen's application framework is per user: amd keeps a table of apps for the logged-in
 * user (a device's "owner", uid 5001) and launches for the uid of the caller. Every program is told it is that user (AEMU_UID, default
 * 5001, gid 100), and so is every peer of a socket (SO_PEERCRED), so that the two agree as they do on a device. Files are not affected:
 * access is the host's own.
 */
#include <sys/types.h>
static unsigned aemu_uid(void) { const char *v = getenv("AEMU_UID"); return v && *v ? (unsigned)atoi(v) : 5001; }
static unsigned aemu_gid(void) { const char *v = getenv("AEMU_GID"); return v && *v ? (unsigned)atoi(v) : 100; }
uid_t getuid(void) { return aemu_uid(); }
uid_t geteuid(void) { return aemu_uid(); }
gid_t getgid(void) { return aemu_gid(); }
gid_t getegid(void) { return aemu_gid(); }
int getresuid(uid_t *r, uid_t *e, uid_t *s) { *r = *e = *s = aemu_uid(); return 0; }
int getresgid(gid_t *r, gid_t *e, gid_t *s) { *r = *e = *s = aemu_gid(); return 0; }

/* amd asks the mount table whether /opt/usr (the user partition) is there before it loads the user's apps */
#include <mntent.h>
FILE *setmntent(const char *file, const char *mode)
{
    static FILE *(*real)(const char *, const char *);
    FILE *f, *t;
    char line[4096];
    int have = 0;
    if (!real) real = dlsym(RTLD_NEXT, "setmntent");
    f = real(file, mode);
    if (!file || !(strstr(file, "mounts") || strstr(file, "mtab")) || (mode && mode[0] != 'r')) return f;
    t = tmpfile();
    if (!t) return f;
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (strstr(line, " /opt/usr ")) have = 1;
            fputs(line, t);
        }
        fclose(f);
    }
    if (!have) fputs("/dev/mmcblk0p10 /opt/usr ext4 rw,noatime 0 0\n", t);
    rewind(t);
    return t;
}

/* the other place a SMACK label is read: /proc/PID/attr/current (EINVAL on a kernel without SMACK). Every program is "System". */
#include <stdarg.h>
#include <sys/syscall.h>
static int is_attr(const char *p) { return p && strncmp(p, "/proc/", 6) == 0 && strstr(p, "/attr/current") != NULL; }
static int attr_fd(void)
{
    int fd = (int)syscall(385 /* memfd_create (arm) */, "attr", 0);
    if (fd >= 0) { if (write(fd, "System", 6) != 6) { close(fd); return -1; } lseek(fd, 0, SEEK_SET); }
    return fd;
}

/*
 * The rotating bezel: an evdev device named "tizen_detent" (what Enlightenment's e_devicemgr_detent_is_detent compares a wheel event's
 * device name with; it turns the wheel into a detent for the focused app, eext_rotary_event_handler_add). It is not the translator's:
 * the app serves a socket (dev/aemu_rotary, input_event records of 16 bytes) and this library makes open("/dev/input/event1") return
 * a connection to it and answers the EVIOC* questions libinput asks. The node, its udev entry and its sysfs are made by the app
 * (Tizen.prepareBezel); libinput looks the device up by number, so stat() and fstat() say "character device 13:65".
 * To libinput it is a mouse that only ever sends REL_WHEEL: x and y are declared so that it is accepted as a pointer.
 */
#include <sys/sysmacros.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <linux/input.h>
#define BEZEL_NODE "/dev/input/event1"
#define BEZEL_NAME "tizen_detent"
static volatile char bezel_fds[4096];
static int is_bezel(const char *p) { return p && !strcmp(p, BEZEL_NODE); }
static int is_bezel_fd(int fd) { return fd >= 0 && fd < (int)sizeof bezel_fds && bezel_fds[fd]; }
static int bezel_open(int flags)
{
    struct sockaddr_un a;
    const char *path = getenv("AEMU_ROTARY_SOCKET");
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, path && *path ? path : "/dev/aemu_rotary", sizeof a.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) { LOG("bezel: no server at %s", a.sun_path); close(fd); return -1; }
    /* the translator's own sockets are blocking whatever open() asked; libevdev reads until EAGAIN */
    if (flags & O_NONBLOCK) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    if (fd < (int)sizeof bezel_fds) bezel_fds[fd] = 1;
    LOG("bezel: opened as fd %d", fd);
    return fd;
}
int __open_2(const char *path, int flags)
{
    static int (*real)(const char *, int);
    if (!real) real = dlsym(RTLD_NEXT, "__open_2");
    if (is_bezel(path)) { int fd = bezel_open(flags); if (fd >= 0) return fd; }
    return real ? real(path, flags) : open(path, flags);
}
int __open64_2(const char *path, int flags)
{
    static int (*real)(const char *, int);
    if (!real) real = dlsym(RTLD_NEXT, "__open64_2");
    if (is_bezel(path)) { int fd = bezel_open(flags); if (fd >= 0) return fd; }
    return real ? real(path, flags) : open64(path, flags);
}
int close(int fd)
{
    static int (*real)(int);
    if (!real) real = dlsym(RTLD_NEXT, "close");
    if (is_bezel_fd(fd)) bezel_fds[fd] = 0;
    return real(fd);
}
#define AS_EVENT1(b) do { (b)->st_mode = S_IFCHR | 0660; (b)->st_rdev = makedev(13, 65); } while (0)
#define XSTAT(name, type, argtype, test)                                           \
    int name(int v, argtype a, struct type *b)                                     \
    {                                                                              \
        static int (*real)(int, argtype, struct type *);                           \
        int rc;                                                                    \
        if (!real) real = dlsym(RTLD_NEXT, #name);                                 \
        rc = real(v, a, b);                                                        \
        if (rc == 0 && test(a)) AS_EVENT1(b);                                      \
        return rc;                                                                 \
    }
XSTAT(__xstat, stat, const char *, is_bezel)
XSTAT(__xstat64, stat64, const char *, is_bezel)
XSTAT(__lxstat, stat, const char *, is_bezel)
XSTAT(__lxstat64, stat64, const char *, is_bezel)
XSTAT(__fxstat, stat, int, is_bezel_fd)
XSTAT(__fxstat64, stat64, int, is_bezel_fd)

static void put_bits(void *out, unsigned size, const unsigned *bits, int n)
{
    unsigned char *o = out;
    int i;
    memset(o, 0, size);
    for (i = 0; i < n; i++) if (bits[i] / 8 < size) o[bits[i] / 8] |= 1u << (bits[i] % 8);
}

static int bezel_ioctl(unsigned long req, void *arg)
{
    unsigned nr = _IOC_NR(req), size = _IOC_SIZE(req);
    if (_IOC_TYPE(req) != 'E') { errno = ENOTTY; return -1; }
    if (nr == 0x01) { *(int *)arg = 0x010001; return 0; }                                                   /* EVIOCGVERSION */
    if (nr == 0x02) { unsigned short *id = arg; id[0] = 0x19; id[1] = 1; id[2] = 2; id[3] = 1; return 0; }  /* EVIOCGID: virtual bus */
    if (nr == 0x06) {                                                                                       /* EVIOCGNAME */
        unsigned n = (unsigned)strlen(BEZEL_NAME) + 1;
        if (n > size) n = size;
        memcpy(arg, BEZEL_NAME, n);
        return (int)n;
    }
    if (nr == 0x07 || nr == 0x08) { errno = ENOENT; return -1; }                                            /* EVIOCGPHYS, EVIOCGUNIQ */
    if (nr == 0x09) { memset(arg, 0, size); return (int)size; }                                             /* EVIOCGPROP */
    if (nr == 0x18 || nr == 0x19 || nr == 0x1b) { memset(arg, 0, size); return (int)size; }                 /* key, led, switch state */
    if (nr >= 0x20 && nr < 0x40) {                                                                          /* EVIOCGBIT(type) */
        unsigned type = nr - 0x20;
        static const unsigned ev[] = { EV_SYN, EV_KEY, EV_REL };
        static const unsigned syn[] = { SYN_REPORT };
        static const unsigned key[] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE };
        static const unsigned rel[] = { REL_X, REL_Y, REL_HWHEEL, REL_WHEEL };
        if (type == 0) put_bits(arg, size, ev, 3);
        else if (type == EV_SYN) put_bits(arg, size, syn, 1);
        else if (type == EV_KEY) put_bits(arg, size, key, 3);
        else if (type == EV_REL) put_bits(arg, size, rel, 4);
        else memset(arg, 0, size);
        return (int)size;
    }
    if (nr >= 0x40 && nr < 0x80) { errno = EINVAL; return -1; }                                             /* EVIOCGABS: no axes */
    if (nr == 0x90 || nr == 0xa0) return 0;                                                                 /* EVIOCGRAB, EVIOCSCLOCKID */
    errno = EINVAL;
    return -1;
}
int ioctl(int fd, unsigned long req, ...)
{
    static int (*real)(int, unsigned long, ...);
    va_list ap;
    void *arg;
    if (!real) real = dlsym(RTLD_NEXT, "ioctl");
    va_start(ap, req);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (is_bezel_fd(fd)) return bezel_ioctl(req, arg);
    return real(fd, req, arg);
}

int open(const char *path, int flags, ...)
{
    static int (*real)(const char *, int, ...);
    mode_t mode = 0;
    if (!real) real = dlsym(RTLD_NEXT, "open");
    if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = va_arg(ap, mode_t); va_end(ap); }
    if (is_attr(path) && (flags & O_ACCMODE) == O_RDONLY) { int fd = attr_fd(); if (fd >= 0) return fd; }
    if (is_bezel(path)) { int fd = bezel_open(flags); if (fd >= 0) return fd; }
    return real(path, flags, mode);
}
int open64(const char *path, int flags, ...)
{
    static int (*real)(const char *, int, ...);
    mode_t mode = 0;
    if (!real) real = dlsym(RTLD_NEXT, "open64");
    if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = va_arg(ap, mode_t); va_end(ap); }
    if (is_attr(path) && (flags & O_ACCMODE) == O_RDONLY) { int fd = attr_fd(); if (fd >= 0) return fd; }
    if (is_bezel(path)) { int fd = bezel_open(flags); if (fd >= 0) return fd; }
    return real(path, flags, mode);
}
FILE *fopen(const char *path, const char *mode)
{
    static FILE *(*real)(const char *, const char *);
    if (!real) real = dlsym(RTLD_NEXT, "fopen");
    if (is_attr(path) && mode && mode[0] == 'r') { int fd = attr_fd(); if (fd >= 0) return fdopen(fd, "r"); }
    return real(path, mode);
}
FILE *fopen64(const char *path, const char *mode)
{
    static FILE *(*real)(const char *, const char *);
    if (!real) real = dlsym(RTLD_NEXT, "fopen64");
    if (is_attr(path) && mode && mode[0] == 'r') { int fd = attr_fd(); if (fd >= 0) return fdopen(fd, "r"); }
    return real(path, mode);
}

/*
 * The security-manager client sandboxes a process by switching mount namespaces and dropping to the app's user: neither is possible for an
 * unprivileged host process (and "too many threads" stops launchpad before that). On the guest every app runs as the one host user.
 */
int security_manager_prepare_app_candidate(const char *a) { (void)a; return 0; }
int security_manager_prepare_app(const char *a) { (void)a; return 0; }
int security_manager_set_process_label_from_appid(const char *a) { (void)a; return 0; }
int security_manager_set_process_groups_from_appid(const char *a) { (void)a; return 0; }
int security_manager_drop_process_privileges(void) { return 0; }
