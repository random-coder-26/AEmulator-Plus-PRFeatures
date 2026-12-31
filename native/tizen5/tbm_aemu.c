/*
 * Added for AEmulator Plus. GPL-3.0.
 *
 * libtbm_aemu.so: the TBM buffer manager backend of a Tizen 5.x guest. Samsung's own backend (libtbm-exynos-tgm) allocates buffers
 * from the SoC's DRM device, which does not exist here. These buffers are plain memfd files: the compositor and its clients share
 * them as file descriptors (wayland-tbm passes the fd, the capability below says so), and the CPU maps them for drawing.
 * The ABI is libtbm 1.0.0 of Tizen 5.5 (backend ABI 3.0): one module record, a bufmgr table of nine slots, a bo table of ten.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <stdio.h>

typedef void *bufmgr_data_t;
typedef void *bo_data_t;
typedef void *tbm_bufmgr_t;
typedef int tbm_error_e;
typedef union { void *ptr; int32_t s32; uint32_t u32; int64_t s64; uint64_t u64; } tbm_bo_handle;

#define TBM_ERROR_NONE 0
#define TBM_ERROR_INVALID_PARAMETER (-EINVAL)
#define TBM_ERROR_OUT_OF_MEMORY (-ENOMEM)
#define TBM_ERROR_INVALID_OPERATION (-EPERM)
#define TBM_ERROR_NOT_SUPPORTED (-ENOTSUP)

#define CAP_SHARE_FD 2
enum { DEV_DEFAULT = 0, DEV_CPU = 1, DEV_2D = 2, DEV_3D = 3, DEV_MM = 4 };

#define FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

/* what libtbm hands out for a backend to fill in */
typedef struct {
    int (*get_capabilities)(bufmgr_data_t, tbm_error_e *);
    tbm_error_e (*bind_native_display)(bufmgr_data_t, void *);
    tbm_error_e (*get_supported_formats)(bufmgr_data_t, uint32_t **, uint32_t *);
    tbm_error_e (*get_plane_data)(bufmgr_data_t, uint32_t, int, int, int, uint32_t *, uint32_t *, uint32_t *, int *);
    bo_data_t (*alloc_bo)(bufmgr_data_t, unsigned int, int, tbm_error_e *);
    bo_data_t (*alloc_bo_with_format)(bufmgr_data_t, int, int, unsigned int, int, tbm_error_e *);
    bo_data_t (*alloc_bo_with_tiled_format)(bufmgr_data_t, int, int, int, int, unsigned int, int, tbm_error_e *);
    bo_data_t (*import_fd)(bufmgr_data_t, int, tbm_error_e *);
    bo_data_t (*import_key)(bufmgr_data_t, unsigned int, tbm_error_e *);
} bufmgr_func_t;

typedef struct {
    void (*bo_free)(bo_data_t);
    int (*get_size)(bo_data_t, tbm_error_e *);
    int (*get_memory_types)(bo_data_t, tbm_error_e *);
    tbm_bo_handle (*get_handle)(bo_data_t, int, tbm_error_e *);
    tbm_bo_handle (*map)(bo_data_t, int, int, tbm_error_e *);
    tbm_error_e (*unmap)(bo_data_t);
    tbm_error_e (*lock)(bo_data_t, int, int);
    tbm_error_e (*unlock)(bo_data_t);
    int (*export_fd)(bo_data_t, tbm_error_e *);
    unsigned int (*export_key)(bo_data_t, tbm_error_e *);
} bo_func_t;

typedef struct {
    const char *name, *vendor;
    uint32_t abi;
    bufmgr_data_t (*init)(tbm_bufmgr_t, tbm_error_e *);
    void (*deinit)(bufmgr_data_t);
} module_t;

extern bufmgr_func_t *tbm_backend_bufmgr_alloc_bufmgr_func(tbm_bufmgr_t, tbm_error_e *);
extern int tbm_backend_bufmgr_register_bufmgr_func(tbm_bufmgr_t, bufmgr_func_t *);
extern bo_func_t *tbm_backend_bufmgr_alloc_bo_func(tbm_bufmgr_t, tbm_error_e *);
extern int tbm_backend_bufmgr_register_bo_func(tbm_bufmgr_t, bo_func_t *);

typedef struct { int fd; int size; void *map; int maps; } bo_t;

static void set(tbm_error_e *e, tbm_error_e v) { if (e) *e = v; }

static int make_fd(unsigned size)
{
    int fd = syscall(385 /* memfd_create, arm */, "tbm", 1 /* MFD_CLOEXEC */);
    if (fd < 0) { /* a kernel without it: an unlinked file */
        char p[64];
        snprintf(p, sizeof p, "/tmp/.tbm-%d-%u", getpid(), (unsigned)random());
        fd = open(p, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0) unlink(p);
    }
    if (fd >= 0 && ftruncate(fd, size) != 0) { close(fd); return -1; }
    return fd;
}

static bo_t *bo_new(int fd, int size)
{
    bo_t *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->fd = fd;
    b->size = size;
    return b;
}

static int caps(bufmgr_data_t d, tbm_error_e *e) { set(e, TBM_ERROR_NONE); return CAP_SHARE_FD; }
static tbm_error_e bind_display(bufmgr_data_t d, void *nd) { return TBM_ERROR_NONE; }

static tbm_error_e formats(bufmgr_data_t d, uint32_t **out, uint32_t *num)
{
    static const uint32_t f[] = {
        FOURCC('A','R','2','4'), FOURCC('X','R','2','4'), FOURCC('A','B','2','4'), FOURCC('X','B','2','4'),
        FOURCC('R','G','1','6'), FOURCC('N','V','1','2'), FOURCC('Y','U','1','2'), FOURCC('Y','V','1','2'),
    };
    uint32_t *c = malloc(sizeof f);
    if (!c) return TBM_ERROR_OUT_OF_MEMORY;
    memcpy(c, f, sizeof f);
    *out = c;
    *num = sizeof f / sizeof f[0];
    return TBM_ERROR_NONE;
}

static tbm_error_e plane_data(bufmgr_data_t d, uint32_t fmt, int plane, int w, int h,
                              uint32_t *size, uint32_t *offset, uint32_t *pitch, int *bo_idx)
{
    uint32_t bpp = 0;
    *bo_idx = 0;
    switch (fmt) {
    case FOURCC('A','R','2','4'): case FOURCC('X','R','2','4'): case FOURCC('A','B','2','4'): case FOURCC('X','B','2','4'):
    case FOURCC('R','A','2','4'): case FOURCC('R','X','2','4'): case FOURCC('B','A','2','4'): case FOURCC('B','X','2','4'):
        bpp = 4; break;
    case FOURCC('R','G','1','6'): case FOURCC('B','G','1','6'): case FOURCC('Y','U','Y','V'): case FOURCC('U','Y','V','Y'):
        bpp = 2; break;
    case FOURCC('R','G','2','4'): case FOURCC('B','G','2','4'):
        bpp = 3; break;
    case FOURCC('N','V','1','2'): case FOURCC('N','V','2','1'):
        if (plane == 0) { *pitch = w; *offset = 0; *size = w * h; return TBM_ERROR_NONE; }
        if (plane == 1) { *pitch = w; *offset = w * h; *size = w * (h / 2); return TBM_ERROR_NONE; }
        return TBM_ERROR_INVALID_PARAMETER;
    case FOURCC('Y','U','1','2'): case FOURCC('Y','V','1','2'):
        if (plane == 0) { *pitch = w; *offset = 0; *size = w * h; return TBM_ERROR_NONE; }
        if (plane == 1) { *pitch = w / 2; *offset = w * h; *size = (w / 2) * (h / 2); return TBM_ERROR_NONE; }
        if (plane == 2) { *pitch = w / 2; *offset = w * h + (w / 2) * (h / 2); *size = (w / 2) * (h / 2); return TBM_ERROR_NONE; }
        return TBM_ERROR_INVALID_PARAMETER;
    default:
        return TBM_ERROR_NOT_SUPPORTED;
    }
    if (plane != 0) return TBM_ERROR_INVALID_PARAMETER;
    *pitch = w * bpp;
    *offset = 0;
    *size = w * bpp * h;
    return TBM_ERROR_NONE;
}

static bo_data_t alloc_bo(bufmgr_data_t d, unsigned int size, int flags, tbm_error_e *e)
{
    int fd;
    bo_t *b;
    if (!size) { set(e, TBM_ERROR_INVALID_PARAMETER); return NULL; }
    size = (size + 4095) & ~4095u;
    fd = make_fd(size);
    if (fd < 0) { set(e, TBM_ERROR_OUT_OF_MEMORY); return NULL; }
    b = bo_new(fd, size);
    if (!b) { close(fd); set(e, TBM_ERROR_OUT_OF_MEMORY); return NULL; }
    set(e, TBM_ERROR_NONE);
    return b;
}

static bo_data_t import_fd(bufmgr_data_t d, int fd, tbm_error_e *e)
{
    struct stat st;
    int own;
    bo_t *b;
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size <= 0) { set(e, TBM_ERROR_INVALID_PARAMETER); return NULL; }
    own = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    if (own < 0) { set(e, TBM_ERROR_OUT_OF_MEMORY); return NULL; }
    b = bo_new(own, (int)st.st_size);
    if (!b) { close(own); set(e, TBM_ERROR_OUT_OF_MEMORY); return NULL; }
    set(e, TBM_ERROR_NONE);
    return b;
}

static bo_data_t import_key(bufmgr_data_t d, unsigned int key, tbm_error_e *e) { set(e, TBM_ERROR_NOT_SUPPORTED); return NULL; }

static void bo_free(bo_data_t bo)
{
    bo_t *b = bo;
    if (!b) return;
    if (b->map) munmap(b->map, b->size);
    close(b->fd);
    free(b);
}

static int bo_size(bo_data_t bo, tbm_error_e *e) { set(e, TBM_ERROR_NONE); return ((bo_t *)bo)->size; }
static int bo_mem_types(bo_data_t bo, tbm_error_e *e) { set(e, TBM_ERROR_NONE); return 0; /* TBM_BO_DEFAULT */ }

static void *map_it(bo_t *b)
{
    if (!b->map) {
        void *p = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
        if (p == MAP_FAILED) return NULL;
        b->map = p;
    }
    return b->map;
}

/* the CPU gets the address; every device gets the descriptor (what a GPU or display would import) */
static tbm_bo_handle bo_handle(bo_data_t bo, int dev, tbm_error_e *e)
{
    bo_t *b = bo;
    tbm_bo_handle h;
    memset(&h, 0, sizeof h);
    set(e, TBM_ERROR_NONE);
    if (dev == DEV_CPU) {
        h.ptr = map_it(b);
        if (!h.ptr) set(e, TBM_ERROR_OUT_OF_MEMORY);
    } else {
        h.s32 = b->fd;
    }
    return h;
}

static tbm_bo_handle bo_map(bo_data_t bo, int dev, int opt, tbm_error_e *e)
{
    bo_t *b = bo;
    tbm_bo_handle h = bo_handle(bo, dev, e);
    if (h.ptr || h.s32) b->maps++;
    return h;
}

static tbm_error_e bo_unmap(bo_data_t bo) { bo_t *b = bo; if (b->maps > 0) b->maps--; return TBM_ERROR_NONE; }
static tbm_error_e bo_lock(bo_data_t bo, int dev, int opt) { return TBM_ERROR_NONE; }
static tbm_error_e bo_unlock(bo_data_t bo) { return TBM_ERROR_NONE; }

static int bo_export_fd(bo_data_t bo, tbm_error_e *e)
{
    int fd = fcntl(((bo_t *)bo)->fd, F_DUPFD_CLOEXEC, 3);
    set(e, fd < 0 ? TBM_ERROR_OUT_OF_MEMORY : TBM_ERROR_NONE);
    return fd;
}

static unsigned int bo_export_key(bo_data_t bo, tbm_error_e *e) { set(e, TBM_ERROR_NOT_SUPPORTED); return 0; }

static bufmgr_data_t mod_init(tbm_bufmgr_t bufmgr, tbm_error_e *error)
{
    bufmgr_func_t *bf;
    bo_func_t *of;
    tbm_error_e err = 0;
    bufmgr_data_t data = calloc(1, 16);
    if (!data) { set(error, TBM_ERROR_OUT_OF_MEMORY); return NULL; }

    bf = tbm_backend_bufmgr_alloc_bufmgr_func(bufmgr, &err);
    if (!bf) { free(data); set(error, err ? err : TBM_ERROR_OUT_OF_MEMORY); return NULL; }
    bf->get_capabilities = caps;
    bf->bind_native_display = bind_display;
    bf->get_supported_formats = formats;
    bf->get_plane_data = plane_data;
    bf->alloc_bo = alloc_bo;
    bf->import_fd = import_fd;
    bf->import_key = import_key;
    if (tbm_backend_bufmgr_register_bufmgr_func(bufmgr, bf) != 0) { free(data); set(error, TBM_ERROR_INVALID_OPERATION); return NULL; }

    of = tbm_backend_bufmgr_alloc_bo_func(bufmgr, &err);
    if (!of) { free(data); set(error, err ? err : TBM_ERROR_OUT_OF_MEMORY); return NULL; }
    of->bo_free = bo_free;
    of->get_size = bo_size;
    of->get_memory_types = bo_mem_types;
    of->get_handle = bo_handle;
    of->map = bo_map;
    of->unmap = bo_unmap;
    of->lock = bo_lock;
    of->unlock = bo_unlock;
    of->export_fd = bo_export_fd;
    of->export_key = bo_export_key;
    if (tbm_backend_bufmgr_register_bo_func(bufmgr, of) != 0) { free(data); set(error, TBM_ERROR_INVALID_OPERATION); return NULL; }

    set(error, TBM_ERROR_NONE);
    return data;
}

static void mod_deinit(bufmgr_data_t d) { free(d); }

module_t tbm_backend_module_data = { "aemu", "AEmulator", 3u << 16, mod_init, mod_deinit };
