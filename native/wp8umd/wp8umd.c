/* Custom ARMNT Thumb-2 WDDM D3D11 User-Mode Display Driver (wp8umd.dll).
 * Zero external DLL imports: uses D3DDDI_DEVICECALLBACKS (Allocate, Deallocate,
 * Lock, Unlock, Escape) handed to CreateDevice by d3d11.dll. */
#include <stdint.h>
#include <stddef.h>
#include "../wp8nt/wp8umd_proto.h"

uint32_t _tls_index = 0;

static void z_memset(void *dst, int val, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = (uint8_t)val;
}
static void z_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

typedef int32_t HRESULT;
typedef struct { void *p; } Handle;

#define S_OK 0
#define E_FAIL ((HRESULT)0x80004005u)
#define E_INVALIDARG ((HRESULT)0x80070057u)

/* WDDM D3D10/11 Adapter & Device DDI structures (32-bit ARMNT layout) */
typedef struct {
    uint32_t type;
    void *info;
    void *data;
    uint32_t size;
} CapsArgs;

typedef struct {
    void **callbacks;
    void **funcs;
} DxgiArgs;

typedef struct {
    Handle runtime;
    uint32_t interface_version, version;
    void *const *kernel;
    void **funcs;
    Handle device;
    DxgiArgs dxgi;
    Handle core;
    void *const *core_callbacks;
    uint32_t flags;
    void **sub_object;
} CreateDeviceArgs;

typedef struct {
    size_t (*CalcPrivateDeviceSize)(Handle adapter, const uint32_t *versions);
    HRESULT (*CreateDevice)(Handle adapter, CreateDeviceArgs *args);
    HRESULT (*CloseAdapter)(Handle adapter);
    HRESULT (*GetSupportedVersions)(Handle adapter, uint32_t *count, uint64_t *versions);
    HRESULT (*GetCaps)(Handle adapter, const CapsArgs *args);
} AdapterFuncs;

typedef struct {
    Handle runtime, adapter;
    uint32_t interface_version, version;
    const void *callbacks;
    AdapterFuncs *funcs;
} OpenAdapterArgs;

/* D3DDDI kernel callback argument structs (32-bit) */
typedef struct {
    uint32_t hAllocation;
    const void *pSystemMem;
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    uint32_t VidPnSourceId;
    uint32_t Flags;
} AllocInfo;

typedef struct {
    const void *pPrivateResourceData;
    uint32_t PrivateResourceDataSize;
    void *hResource;
    uint32_t hKMResource;
    uint32_t NumAllocations;
    AllocInfo *pAllocationInfo;
} AllocateCbArgs;

typedef struct {
    void *hResource;
    uint32_t NumAllocations;
    const uint32_t *HandleList;
} DeallocateCbArgs;

typedef struct {
    uint32_t hAllocation;
    uint32_t PrivateDriverData;
    uint32_t NumPages;
    const uint32_t *pPages;
    void *pData;
    uint32_t Flags;
    uint64_t GpuVirtualAddress;
} LockCbArgs;

typedef struct {
    uint32_t NumAllocations;
    const uint32_t *phAllocations;
} UnlockCbArgs;

typedef struct {
    void *hDevice;
    uint32_t Flags;
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    void *hContext;
} EscapeCbArgs;

typedef struct {
    void *hDevice;
    void *hSurfaceToPresent;
    uint32_t SrcSubResourceIndex;
    void *hDstResource;
    uint32_t DstSubResourceIndex;
    void *pDXGIContext;
    uint32_t Flags;
    uint32_t FlipInterval;
} DxgiPresentArgs;

typedef struct {
    uint32_t hSrcAllocation;
    uint32_t hDstAllocation;
    void *pDXGIContext;
    void *hContext;
    uint32_t BroadcastContextCount;
    void *BroadcastContext[64];
} DxgiPresentCbArgs;

typedef struct {
    uint32_t *pMipInfoList;
    void *pInitialDataUP;
    uint32_t ResourceDimension;
    uint32_t Usage;
    uint32_t BindFlags;
    uint32_t MapFlags;
    uint32_t MiscFlags;
    uint32_t Format;
    uint32_t SampleCount;
    uint32_t SampleQuality;
    uint32_t MipLevels;
    uint32_t ArraySize;
    void *pPrimaryDesc;
} CreateResArgs;

typedef struct {
    Handle hDrvResource;
    uint32_t Format;
    uint32_t ResourceDimension;
} CreateRtvArgs;

typedef struct {
    uint32_t res_id;
    uint32_t alloc_handle;
    uint32_t width, height, stride, format, bind, size;
    void *mapped;
} ResObj;

typedef struct {
    uint32_t res_id;
    uint32_t alloc_handle;
    uint32_t width, height, stride, format;
    ResObj *res; /* views follow their resource across identity rotation */
} RtvObj;

/* The allocation currently behind a view. */
static uint32_t view_alloc(const RtvObj *v) {
    return v->res ? v->res->alloc_handle : v->alloc_handle;
}

typedef struct {
    void *rt_adapter;
    uint32_t used;
} AdapterObj;

typedef struct {
    Handle runtime;
    Handle core;
    void *rt_adapter;
    void *const *kernel;
    void *const *core_callbacks;
    void **dxgi_cb;
    void *present_ctx;
    uint32_t interface_version;
    uint32_t next_res_id;
    RtvObj cur_rtv;
    RtvObj cur_srv;
    uint32_t ps_solid;
    uint32_t vb_alloc, vb_stride, vb_offset;
    uint32_t ib_alloc, ib_fmt, ib_offset;
    uint32_t cb_alloc;
    float vp[4];
} DevObj;

static AdapterObj g_adapters[16];

static void send_esc_raw(DevObj *d, void *buf, uint32_t sz) {
    if (!d || !d->kernel || !d->kernel[9] || !d->rt_adapter) return;
    EscapeCbArgs arg;
    z_memset(&arg, 0, sizeof arg);
    arg.hDevice = d->runtime.p;
    arg.pPrivateDriverData = buf;
    arg.PrivateDriverDataSize = sz;
    arg.hContext = NULL;
    typedef HRESULT (*EscFn)(void *, EscapeCbArgs *);
    ((EscFn)d->kernel[9])(d->rt_adapter, &arg);
}

static void send_esc(DevObj *d, Wp8gEsc *e) {
    e->magic = WP8G_MAGIC;
    send_esc_raw(d, e, sizeof *e);
}

static uint32_t bpp_of(uint32_t fmt) {
    switch (fmt) {
    case 2: case 3: case 4: return 16; /* R32G32B32A32 */
    case 16: case 17: case 18: return 8; /* R32G32 */
    case 10: case 11: case 12: case 13: return 8; /* R16G16B16A16 */
    case 56: case 57: case 58: case 59: case 85: case 86: return 2;
    case 60: case 61: case 62: case 63: case 64: case 65: return 1;
    default: return 4; /* BGRA8/RGBA8/D24S8/R32 */
    }
}

/* --- D3D11 Device DDI stubs & implementations --- */
static void ddi_noop(void) {}
static size_t ddi_calc_small(Handle d, const void *a) { (void)d; (void)a; return 16; }
static size_t ddi_calc_res(Handle d, const CreateResArgs *a) { (void)d; (void)a; return sizeof(ResObj); }
static size_t ddi_calc_open_res(Handle d, const void *a) { (void)d; (void)a; return sizeof(ResObj); }
static size_t ddi_calc_rtv(Handle d, const void *a) { (void)d; (void)a; return sizeof(RtvObj); }

static void ddi_create_res(Handle hd, const CreateResArgs *a, Handle hres, Handle hrt) {
    DevObj *d = (DevObj *)hd.p;
    ResObj *r = (ResObj *)hres.p;
    z_memset(r, 0, sizeof *r);
    uint32_t w = 1, h = 1;
    if (a && a->pMipInfoList) {
        w = a->pMipInfoList[0] ? a->pMipInfoList[0] : 1;
        h = a->pMipInfoList[1] ? a->pMipInfoList[1] : 1;
    }
    uint32_t fmt = a ? a->Format : 87;
    uint32_t bpp = (a && a->ResourceDimension == 1) ? 1 : bpp_of(fmt);
    uint32_t stride = w * bpp;
    uint32_t sz = stride * h;
    if (sz < 4096) sz = 4096;
    r->res_id = ++d->next_res_id;
    r->width = w; r->height = h; r->stride = stride;
    r->format = fmt; r->bind = a ? a->BindFlags : 0; r->size = sz;

    /* Create a backing kernel allocation so Lock/Unlock/Present share real memory. */
    uint32_t priv[8] = { sz, w, h, fmt, r->bind, r->res_id, 0, 0 };
    AllocInfo info;
    z_memset(&info, 0, sizeof info);
    info.pPrivateDriverData = priv;
    info.PrivateDriverDataSize = sizeof priv;
    AllocateCbArgs cb;
    z_memset(&cb, 0, sizeof cb);
    cb.hResource = hrt.p;
    cb.NumAllocations = 1;
    cb.pAllocationInfo = &info;
    typedef HRESULT (*AllocFn)(void *, AllocateCbArgs *);
    if (d->kernel && d->kernel[0]) {
        if (((AllocFn)d->kernel[0])(d->runtime.p, &cb) == S_OK)
            r->alloc_handle = info.hAllocation;
    }
    Wp8gEsc esc = {0, WP8G_OP_CREATE_RES, r->res_id, r->alloc_handle, w, h, fmt, r->bind};
    send_esc(d, &esc);

    /* Copy initial data if provided */
    if (a && a->pInitialDataUP && r->alloc_handle && d->kernel && d->kernel[7] && d->kernel[8]) {
        const uint32_t *init = (const uint32_t *)a->pInitialDataUP;
        const void *src = (const void *)(uintptr_t)init[0];
        uint32_t spitch = init[1] ? init[1] : stride;
        if (src) {
            LockCbArgs lk; z_memset(&lk, 0, sizeof lk);
            lk.hAllocation = r->alloc_handle;
            typedef HRESULT (*LockFn)(void *, LockCbArgs *);
            typedef HRESULT (*UnlockFn)(void *, UnlockCbArgs *);
            if (((LockFn)d->kernel[7])(d->runtime.p, &lk) == S_OK && lk.pData) {
                uint8_t *dst = (uint8_t *)lk.pData;
                const uint8_t *sp = (const uint8_t *)src;
                for (uint32_t row = 0; row < h; row++) {
                    z_memcpy(dst + row * stride, sp + row * spitch, stride);
                }
                UnlockCbArgs ul = {1, &r->alloc_handle};
                ((UnlockFn)d->kernel[8])(d->runtime.p, &ul);
            }
        }
    }
}

typedef struct {
    uint32_t handle;
    const uint32_t *data;
    uint32_t length;
} OpenInfo;
typedef struct {
    uint32_t count;
    const OpenInfo *info;
} OpenResArgs;

/* Reconstruct the UMD descriptor from the same eight allocation words
 * produced by ddi_create_res. The kernel has already mapped the storage. */
static void ddi_open_res(Handle hd, const OpenResArgs *a, Handle hres, Handle hrt) {
    (void)hrt;
    DevObj *d=(DevObj *)hd.p;
    ResObj *r=(ResObj *)hres.p;
    z_memset(r,0,sizeof *r);
    if (!a || a->count!=1 || !a->info || a->info->length!=32 || !a->info->data) return;
    const uint32_t *v=a->info->data;
    r->res_id=++d->next_res_id;
    r->alloc_handle=a->info->handle;
    r->size=v[0]; r->width=v[1]; r->height=v[2]; r->format=v[3]; r->bind=v[4];
    r->stride=r->width*bpp_of(r->format);
    Wp8gEsc esc={0,WP8G_OP_CREATE_RES,r->res_id,r->alloc_handle,r->width,r->height,r->format,r->bind};
    send_esc(d,&esc);
}

static void ddi_destroy_res(Handle hd, Handle hres) {
    DevObj *d = (DevObj *)hd.p;
    ResObj *r = (ResObj *)hres.p;
    if (!r) return;
    if (r->alloc_handle && d->kernel && d->kernel[1]) {
        DeallocateCbArgs cb; z_memset(&cb, 0, sizeof cb);
        cb.NumAllocations = 1;
        cb.HandleList = &r->alloc_handle;
        typedef HRESULT (*DeallocFn)(void *, const DeallocateCbArgs *);
        ((DeallocFn)d->kernel[1])(d->runtime.p, &cb);
    }
    Wp8gEsc esc = {0, WP8G_OP_DESTROY_RES, r->res_id, r->alloc_handle, 0, 0, 0, 0};
    send_esc(d, &esc);
}

static void ddi_create_rtv(Handle hd, const CreateRtvArgs *a, Handle hrtv, Handle hrt) {
    (void)hd; (void)hrt;
    RtvObj *v = (RtvObj *)hrtv.p;
    z_memset(v, 0, sizeof *v);
    if (a && a->hDrvResource.p) {
        ResObj *r = (ResObj *)a->hDrvResource.p;
        v->res = r;
        v->res_id = r->res_id;
        v->alloc_handle = r->alloc_handle;
        v->width = r->width; v->height = r->height;
        v->stride = r->stride; v->format = a->Format ? a->Format : r->format;
    }
}

static void ddi_set_rtv(Handle hd, const Handle *rtvs, uint32_t num, uint32_t clear_slots, Handle dsv) {
    (void)clear_slots; (void)dsv;
    DevObj *d = (DevObj *)hd.p;
    if (!d) return;
    if (num > 0 && rtvs && rtvs[0].p) d->cur_rtv = *(RtvObj *)rtvs[0].p;
    else z_memset(&d->cur_rtv, 0, sizeof d->cur_rtv);
}

/* UIX keeps the last SRV bound across solid fills. Walk the shader
 * tokens and keep the texture only for shaders that declare a resource.
 * Unknown programs fall back to the original UV path. */
static void ddi_create_ps(Handle hd, const uint32_t *code, Handle shader, Handle rt, const void *sig) {
    (void)hd; (void)rt; (void)sig;
    if (!shader.p) return;
    uint32_t *solid = (uint32_t *)shader.p;
    *solid = 0;
    if (!code || code[0] >> 16 || code[1] < 3 || code[1] > 65536) return;
    for (uint32_t i = 2; i < code[1]; ) {
        uint32_t op = code[i] & 2047, len = (code[i] >> 24) & 127;
        if (op == 88 || !len || len > code[1]-i) return; /* dcl_resource */
        i += len;
    }
    *solid = 1;
}
static void ddi_set_ps(Handle hd, Handle shader) {
    if (hd.p) ((DevObj *)hd.p)->ps_solid = shader.p && *(const uint32_t *)shader.p;
}

static void ddi_ps_set_srv(Handle hd, uint32_t start, uint32_t n, const Handle *srvs) {
    DevObj *d = (DevObj *)hd.p;
    if (!d || !n || start > 0) return;
    if (srvs && srvs[0].p) d->cur_srv = *(RtvObj *)srvs[0].p;
    else z_memset(&d->cur_srv, 0, sizeof d->cur_srv);
}

static void ddi_ps_set_cb(Handle hd, uint32_t start, uint32_t n, const Handle *cbs) {
    DevObj *d = (DevObj *)hd.p;
    if (!d || !n || start > 0) return;
    d->cb_alloc = (cbs && cbs[0].p) ? ((ResObj *)cbs[0].p)->alloc_handle : 0;
}

static void ddi_ia_set_vb(Handle hd, uint32_t start, uint32_t n, const Handle *vbs, const uint32_t *strides, const uint32_t *offsets) {
    DevObj *d = (DevObj *)hd.p;
    if (!d || !n || start > 0) return;
    d->vb_alloc = (vbs && vbs[0].p) ? ((ResObj *)vbs[0].p)->alloc_handle : 0;
    d->vb_stride = strides ? strides[0] : 0;
    d->vb_offset = offsets ? offsets[0] : 0;
}

static void ddi_ia_set_ib(Handle hd, Handle ib, uint32_t fmt, uint32_t offset) {
    DevObj *d = (DevObj *)hd.p;
    if (!d) return;
    d->ib_alloc = ib.p ? ((ResObj *)ib.p)->alloc_handle : 0;
    d->ib_fmt = fmt;
    d->ib_offset = offset;
}

static void ddi_set_viewports(Handle hd, uint32_t n, uint32_t clear, const float (*v)[6]) {
    (void)clear;
    DevObj *d = (DevObj *)hd.p;
    if (!d || !n || !v) return;
    d->vp[0] = v[0][0]; d->vp[1] = v[0][1]; d->vp[2] = v[0][2]; d->vp[3] = v[0][3];
}

static uint32_t f_to_u8(float f) {
    if (f <= 0.0f) return 0;
    if (f >= 1.0f) return 255;
    return (uint32_t)(f * 255.0f + 0.5f);
}

static void ddi_clear_rtv(Handle hd, Handle hrtv, const float rgba[4]) {
    DevObj *d = (DevObj *)hd.p;
    RtvObj *v = (RtvObj *)hrtv.p;
    if (!v || !rgba) return;
    uint32_t bgra = (f_to_u8(rgba[3]) << 24) | (f_to_u8(rgba[0]) << 16) |
                    (f_to_u8(rgba[1]) << 8)  |  f_to_u8(rgba[2]);
    Wp8gEsc esc = {0, WP8G_OP_CLEAR_RTV, v->res_id, view_alloc(v), bgra, v->width, v->height, v->stride};
    send_esc(d, &esc);
}

static void ddi_map(Handle hd, Handle hres, uint32_t sub, uint32_t map_type, uint32_t flags, void *out) {
    (void)sub; (void)map_type; (void)flags;
    DevObj *d = (DevObj *)hd.p;
    ResObj *r = (ResObj *)hres.p;
    uint32_t *m = (uint32_t *)out;
    if (!r || !m) return;
    m[0] = 0; m[1] = r->stride; m[2] = r->size;
    if (r->alloc_handle && d->kernel && d->kernel[7]) {
        LockCbArgs lk; z_memset(&lk, 0, sizeof lk);
        lk.hAllocation = r->alloc_handle;
        typedef HRESULT (*LockFn)(void *, LockCbArgs *);
        if (((LockFn)d->kernel[7])(d->runtime.p, &lk) == S_OK) {
            r->mapped = lk.pData;
            m[0] = (uint32_t)(uintptr_t)lk.pData;
        }
    }
}

static void ddi_unmap(Handle hd, Handle hres, uint32_t sub) {
    (void)sub;
    DevObj *d = (DevObj *)hd.p;
    ResObj *r = (ResObj *)hres.p;
    if (r && r->alloc_handle && d->kernel && d->kernel[8]) {
        UnlockCbArgs ul = {1, &r->alloc_handle};
        typedef HRESULT (*UnlockFn)(void *, UnlockCbArgs *);
        ((UnlockFn)d->kernel[8])(d->runtime.p, &ul);
        r->mapped = NULL;
    }
}

static void ddi_update_sub(Handle hd, Handle hres, uint32_t sub, const void *box, const void *data, uint32_t row_pitch, uint32_t depth_pitch) {
    (void)sub; (void)box; (void)depth_pitch;
    DevObj *d = (DevObj *)hd.p;
    ResObj *r = (ResObj *)hres.p;
    if (!r || !data || !r->alloc_handle || !d->kernel || !d->kernel[7] || !d->kernel[8]) return;
    LockCbArgs lk; z_memset(&lk, 0, sizeof lk);
    lk.hAllocation = r->alloc_handle;
    typedef HRESULT (*LockFn)(void *, LockCbArgs *);
    typedef HRESULT (*UnlockFn)(void *, UnlockCbArgs *);
    if (((LockFn)d->kernel[7])(d->runtime.p, &lk) == S_OK && lk.pData) {
        uint32_t sp = row_pitch ? row_pitch : r->stride;
        uint8_t *dst = (uint8_t *)lk.pData;
        const uint8_t *src = (const uint8_t *)data;
        for (uint32_t row = 0; row < r->height; row++)
            z_memcpy(dst + row * r->stride, src + row * sp, r->stride);
        UnlockCbArgs ul = {1, &r->alloc_handle};
        ((UnlockFn)d->kernel[8])(d->runtime.p, &ul);
    }
    Wp8gEsc esc = {0, WP8G_OP_UPDATE_SUB, r->res_id, r->alloc_handle, r->width, r->height, 0, 0};
    send_esc(d, &esc);
}

/* Base mip, uncompressed 2D textures and buffers. */
static void ddi_copy_box(Handle hd, Handle to, uint32_t level, uint32_t x, uint32_t y,
                         uint32_t z, Handle from, uint32_t src_level, const uint32_t *box) {
    ResObj *dst=to.p, *src=from.p;
    if (!src || !dst || level || src_level || z || !src->width || !dst->width) return;
    uint32_t l=box?box[0]:0, t=box?box[1]:0, r=box?box[3]:src->width, b=box?box[4]:src->height;
    if (r<=l || b<=t || r>src->width || b>src->height || x>=dst->width || y>=dst->height ||
        r-l>dst->width-x || b-t>dst->height-y) return;
    uint32_t pixel=src->stride==src->width?1:bpp_of(src->format);
    if (!pixel || dst->stride!=pixel*dst->width || src->stride!=pixel*src->width || src->stride>65535 || dst->stride>65535 || b-t>65535) return;
    Wp8gEsc esc={0, WP8G_OP_COPY_BOX, dst->alloc_handle, src->alloc_handle,
                 y*dst->stride+x*pixel, t*src->stride+l*pixel,
                 dst->stride | (src->stride<<16), (r-l)*pixel | ((b-t)<<16)};
    send_esc(hd.p,&esc);
}

static void ddi_copy_res(Handle hd, Handle hdst, Handle hsrc) {
    DevObj *d = (DevObj *)hd.p;
    ResObj *dst = (ResObj *)hdst.p, *src = (ResObj *)hsrc.p;
    if (!dst || !src) return;
    Wp8gEsc esc = {0, WP8G_OP_COPY_RES, dst->alloc_handle, src->alloc_handle, dst->size < src->size ? dst->size : src->size, 0, 0, 0};
    send_esc(d, &esc);
}

static void emit_draw(DevObj *d, uint32_t indexed, uint32_t count, uint32_t start, int32_t base) {
    Wp8gDraw dr;
    z_memset(&dr, 0, sizeof dr);
    dr.magic = WP8G_MAGIC;
    dr.op = WP8G_OP_DRAW_EX;
    dr.indexed = indexed; dr.count = count; dr.start = start; dr.base = base;
    dr.rtv_alloc = view_alloc(&d->cur_rtv); dr.rtv_w = d->cur_rtv.width; dr.rtv_h = d->cur_rtv.height;
    dr.srv_alloc = d->ps_solid ? 0 : view_alloc(&d->cur_srv); dr.srv_w = d->cur_srv.width; dr.srv_h = d->cur_srv.height; dr.srv_stride = d->cur_srv.stride;
    dr.vb_alloc = d->vb_alloc; dr.vb_stride = d->vb_stride; dr.vb_offset = d->vb_offset;
    dr.ib_alloc = d->ib_alloc; dr.ib_fmt = d->ib_fmt; dr.ib_offset = d->ib_offset;
    dr.cb_alloc = d->cb_alloc;
    dr.vp[0] = d->vp[0]; dr.vp[1] = d->vp[1]; dr.vp[2] = d->vp[2]; dr.vp[3] = d->vp[3];
    send_esc_raw(d, &dr, sizeof dr);
}

static void ddi_draw(Handle hd, uint32_t count, uint32_t start) {
    emit_draw((DevObj *)hd.p, 0, count, start, 0);
}

static void ddi_draw_indexed(Handle hd, uint32_t count, uint32_t start, int32_t base) {
    emit_draw((DevObj *)hd.p, 1, count, start, base);
}

static void ddi_flush(Handle hd) {
    DevObj *d = (DevObj *)hd.p;
    Wp8gEsc esc = {0, WP8G_OP_FLUSH, 0, 0, 0, 0, 0, 0};
    send_esc(d, &esc);
}

static uint32_t fmt_caps(uint32_t fmt) {
    switch (fmt) {
    /* Color RT + blendable + sampled + MSAA (and their typeless families) */
    case 1: case 2: case 9: case 10: case 11: case 13: case 15: case 16:
    case 23: case 24: case 26: case 27: case 28: case 29: case 31:
    case 33: case 34: case 35: case 37: case 39: case 41:
    case 48: case 49: case 51: case 53: case 54: case 56: case 58:
    case 60: case 61: case 63: case 65:
    case 85: case 86: case 87: case 88: case 90: case 91: case 92: case 93: case 115:
        return 0x001fu;
    /* Integer RT + sampled + MSAA (not blendable) */
    case 3: case 4: case 12: case 14: case 17: case 18: case 25:
    case 30: case 32: case 36: case 38: case 42: case 43: case 50:
    case 52: case 57: case 59: case 62: case 64:
        return 0x001bu;
    /* R32G32B32 (sampled only + typeless) */
    case 5: case 6: case 7: case 8:
        return 0x0001u;
    /* Depth/stencil (and typeless families) */
    case 19: case 20: case 40: case 44: case 45: case 55:
        return 0x0019u;
    /* Depth plane SRV */
    case 21: case 22: case 46: case 47:
        return 0x0011u;
    /* BC1..BC7 compressed textures (and typeless) + RGB9E5/NV12 */
    case 67: case 103:
    case 70: case 71: case 72: case 73: case 74: case 75:
    case 76: case 77: case 78: case 79: case 80: case 81:
    case 82: case 83: case 84: case 94: case 95: case 96:
    case 97: case 98: case 99:
        return 0x0001u;
    default:
        return 0x80000000u;
    }
}

static void ddi_check_format(Handle hd, uint32_t fmt, uint32_t *caps) {
    (void)hd;
    if (caps) *caps = fmt_caps(fmt);
}

static void ddi_check_msaa(Handle hd, uint32_t fmt, uint32_t count, uint32_t *levels) {
    (void)hd;
    uint32_t c = fmt_caps(fmt);
    uint32_t ok = (count == 1) || ((count == 2 || count == 4 || count == 8) && (c & 8) && !(c >> 31));
    if (levels) *levels = ok;
}

static void ddi_check_counter_info(Handle hd, uint32_t *info) {
    (void)hd;
    if (info) { info[0] = 0; info[1] = 0; *(uint8_t *)(info + 2) = 0; }
}

static void ddi_deferred_sizes(Handle hd, uint32_t *count, void *sizes) {
    (void)hd; (void)sizes;
    if (count) *count = 0;
}

static void ddi_check_counter(Handle hd, uint32_t query, void *a, void *b, void *c, void *e, void *f, void *g) {
    (void)query; (void)a; (void)b; (void)c; (void)e; (void)f; (void)g;
    DevObj *d = (DevObj *)hd.p;
    if (d && d->core_callbacks && d->core_callbacks[0]) {
        typedef void (*ErrFn)(Handle, HRESULT);
        ((ErrFn)d->core_callbacks[0])(d->core, (HRESULT)0x887B0002u);
    }
}

static void ddi_destroy_device(Handle hd) {
    DevObj *d = (DevObj *)hd.p;
    if (d && d->present_ctx && d->kernel && d->kernel[15]) {
        typedef HRESULT (*DestroyCtxFn)(void *, const void *);
        ((DestroyCtxFn)d->kernel[15])(d->runtime.p, &d->present_ctx);
        d->present_ctx = NULL;
    }
}

static void ddi_direct_flip(Handle hd, Handle h1, Handle h2, uint32_t flags, uint32_t *can) {
    (void)hd; (void)h1; (void)h2; (void)flags;
    if (can) *can = 0;
}

static uint32_t ddi_is_staging_busy(Handle hd, Handle hres) { (void)hd; (void)hres; return 0; }

/* --- DXGI DDI functions --- */
static HRESULT dxgi_residency(void *a) {
    if (a) {
        /* DXGI_DDI_ARG_QUERYRESOURCERESIDENCY: hDevice(+0), pResources(+4), pStatus(+8), Resources(+12) */
        uint32_t *p = (uint32_t *)a;
        uint32_t *st = (uint32_t *)(uintptr_t)p[2];
        uint32_t n = p[3];
        if (st) for (uint32_t i = 0; i < n; i++) st[i] = 1; /* FULLY_RESIDENT */
    }
    return S_OK;
}

static HRESULT dxgi_reclaim(void *a) {
    if (a) {
        /* DXGI_DDI_ARG_RECLAIMRESOURCES: hDevice(+0), pResources(+4), pDiscarded(+8), Resources(+12) */
        uint32_t *p = (uint32_t *)a;
        uint32_t *disc = (uint32_t *)(uintptr_t)p[2];
        uint32_t n = p[3];
        if (disc) for (uint32_t i = 0; i < n; i++) disc[i] = 0;
    }
    return S_OK;
}
static HRESULT dxgi_present(DxgiPresentArgs *a) {
    if (!a || !a->hDevice) return E_INVALIDARG;
    DevObj *d = (DevObj *)a->hDevice;
    ResObj *r = (ResObj *)a->hSurfaceToPresent;
    uint32_t alloc = r ? r->alloc_handle : view_alloc(&d->cur_rtv);
    Wp8gEsc esc = {0, WP8G_OP_PRESENT, r ? r->res_id : 0, alloc, r ? r->width : 768, r ? r->height : 1280, a->Flags, 0};
    send_esc(d, &esc);
    if (d->dxgi_cb && d->dxgi_cb[0] && alloc) {
        DxgiPresentCbArgs cb; z_memset(&cb, 0, sizeof cb);
        cb.hSrcAllocation = alloc;
        cb.pDXGIContext = a->pDXGIContext;
        cb.hContext = d->present_ctx;
        typedef HRESULT (*PresCb)(void *, DxgiPresentCbArgs *);
        ((PresCb)d->dxgi_cb[0])(d->runtime.p, &cb);
    }
    return S_OK;
}

/* DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES. After a flip, each resource takes
 * over the storage of the next one and the last takes the first one's. */
typedef struct {
    void *hDevice;
    ResObj *const *pResources;
    uint32_t Resources;
} DxgiRotateArgs;

static HRESULT dxgi_rotate(DxgiRotateArgs *a) {
    if (!a || !a->pResources || a->Resources < 2) return S_OK;
    ResObj *const *r = a->pResources;
    uint32_t n = a->Resources;
    uint32_t alloc = r[0]->alloc_handle;
    void *mapped = r[0]->mapped;
    for (uint32_t i = 0; i + 1 < n; i++) {
        r[i]->alloc_handle = r[i + 1]->alloc_handle;
        r[i]->mapped = r[i + 1]->mapped;
    }
    r[n - 1]->alloc_handle = alloc;
    r[n - 1]->mapped = mapped;
    return S_OK;
}

static HRESULT dxgi_get_gamma_caps(void *a) {
    if (a) {
        uint32_t *p = (uint32_t *)a;
        /* DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS: hDevice(+0), pCaps(+4) */
        uint32_t *caps = (uint32_t *)(uintptr_t)p[1];
        if (caps) z_memset(caps, 0, 16);
    }
    return S_OK;
}

static HRESULT dxgi_ok(void *a) { (void)a; return S_OK; }

/* --- Adapter functions --- */
static size_t umd_calc_device_size(Handle adapter, const uint32_t *versions) {
    (void)adapter; (void)versions;
    return sizeof(DevObj);
}

static HRESULT umd_create_device(Handle adapter, CreateDeviceArgs *a) {
    if (!a || !a->device.p || !a->funcs) return E_INVALIDARG;
    DevObj *d = (DevObj *)a->device.p;
    z_memset(d, 0, sizeof *d);
    d->runtime = a->runtime;
    d->core = a->core;
    d->rt_adapter = adapter.p ? ((AdapterObj *)adapter.p)->rt_adapter : NULL;
    d->kernel = a->kernel;
    d->core_callbacks = a->core_callbacks;
    d->dxgi_cb = a->dxgi.callbacks;
    d->interface_version = a->interface_version;

    if (d->kernel && d->kernel[14]) {
        struct {
            uint32_t node, engine, flags;
            void *data; uint32_t size;
            void *context;
            void *cmd; uint32_t cmd_sz;
            void *allocs; uint32_t allocs_sz;
            void *patches; uint32_t patches_sz;
            uint64_t addr;
        } ctx;
        z_memset(&ctx, 0, sizeof ctx);
        typedef HRESULT (*CreateCtxFn)(void *, void *);
        if (((CreateCtxFn)d->kernel[14])(d->runtime.p, &ctx) == S_OK)
            d->present_ctx = ctx.context;
    }

    uint32_t nfn = (a->interface_version == 0x000B000Fu) ? 155 : 150;
    for (uint32_t i = 0; i < nfn; i++) a->funcs[i] = (void *)ddi_noop;

    /* Key D3D11DDI_DEVICEFUNCS slots */
    a->funcs[0]  = (void *)ddi_update_sub;       /* DefaultConstantBufferUpdateSubresourceUP */
    a->funcs[3] = (void *)ddi_set_ps;
    a->funcs[85] = (void *)ddi_create_ps;
    a->funcs[2]  = (void *)ddi_ps_set_srv;       /* PsSetShaderResources */
    a->funcs[6]  = (void *)ddi_draw_indexed;     /* DrawIndexed */
    a->funcs[7]  = (void *)ddi_draw;             /* Draw */
    a->funcs[8]  = (void *)ddi_map;              /* DynamicIABufferMapNoOverwrite */
    a->funcs[9]  = (void *)ddi_unmap;            /* DynamicIABufferUnmap */
    a->funcs[10] = (void *)ddi_map;              /* DynamicConstantBufferMapDiscard */
    a->funcs[11] = (void *)ddi_map;              /* DynamicIABufferMapDiscard */
    a->funcs[12] = (void *)ddi_unmap;            /* DynamicConstantBufferUnmap */
    a->funcs[13] = (void *)ddi_ps_set_cb;        /* PsSetConstantBuffers */
    a->funcs[15] = (void *)ddi_ia_set_vb;        /* IaSetVertexBuffers */
    a->funcs[16] = (void *)ddi_ia_set_ib;        /* IaSetIndexBuffer */
    a->funcs[19] = (void *)ddi_map;              /* DynamicResourceMapDiscard */
    a->funcs[20] = (void *)ddi_unmap;            /* DynamicResourceUnmap */
    a->funcs[24] = (void *)ddi_map;              /* StagingResourceMap */
    a->funcs[25] = (void *)ddi_unmap;            /* StagingResourceUnmap */
    a->funcs[30] = (void *)ddi_set_rtv;          /* SetRenderTargets */
    a->funcs[38] = (void *)ddi_copy_box;
    a->funcs[39] = (void *)ddi_update_sub;       /* ResourceUpdateSubresourceUP */
    a->funcs[42] = (void *)ddi_set_viewports;    /* SetViewports */
    a->funcs[44] = (void *)ddi_clear_rtv;        /* ClearRenderTargetView */
    a->funcs[48] = (void *)ddi_flush;            /* Flush */
    a->funcs[50] = (void *)ddi_copy_res;         /* ResourceCopy */
    a->funcs[52] = (void *)ddi_map;              /* ResourceMap */
    a->funcs[53] = (void *)ddi_unmap;            /* ResourceUnmap */
    a->funcs[54] = (void *)ddi_is_staging_busy;  /* ResourceIsStagingBusy */
    a->funcs[56] = (void *)ddi_calc_res;         /* CalcPrivateResourceSize */
    a->funcs[57] = (void *)ddi_calc_open_res;    /* CalcPrivateOpenedResourceSize */
    a->funcs[58] = (void *)ddi_create_res;       /* CreateResource */
    a->funcs[59] = (void *)ddi_open_res;         /* OpenResource */
    a->funcs[60] = (void *)ddi_destroy_res;      /* DestroyResource */
    a->funcs[61] = (void *)ddi_calc_rtv;         /* CalcPrivateShaderResourceViewSize */
    a->funcs[62] = (void *)ddi_create_rtv;       /* CreateShaderResourceView */
    a->funcs[64] = (void *)ddi_calc_rtv;         /* CalcPrivateRenderTargetViewSize */
    a->funcs[65] = (void *)ddi_create_rtv;       /* CreateRenderTargetView */
    a->funcs[67] = (void *)ddi_calc_small;       /* CalcPrivateDepthStencilViewSize */
    a->funcs[70] = (void *)ddi_calc_small;       /* CalcPrivateElementLayoutSize */
    a->funcs[73] = (void *)ddi_calc_small;       /* CalcPrivateBlendStateSize */
    a->funcs[76] = (void *)ddi_calc_small;       /* CalcPrivateDepthStencilStateSize */
    a->funcs[79] = (void *)ddi_calc_small;       /* CalcPrivateRasterizerStateSize */
    a->funcs[82] = (void *)ddi_calc_small;       /* CalcPrivateShaderSize */
    a->funcs[86] = (void *)ddi_calc_small;       /* CalcPrivateGeometryShaderWithStreamOutput */
    a->funcs[89] = (void *)ddi_calc_small;       /* CalcPrivateSamplerSize */
    a->funcs[92] = (void *)ddi_calc_small;       /* CalcPrivateQuerySize */
    a->funcs[95] = (void *)ddi_check_format;     /* CheckFormatSupport */
    a->funcs[96] = (void *)ddi_check_msaa;       /* CheckMultisampleQualityLevels */
    a->funcs[97] = (void *)ddi_check_counter_info; /* CheckCounterInfo */
    a->funcs[98] = (void *)ddi_check_counter;    /* CheckCounter */
    a->funcs[99] = (void *)ddi_destroy_device;   /* DestroyDevice */
    a->funcs[116] = (void *)ddi_deferred_sizes;  /* CheckDeferredContextHandleSizes */
    a->funcs[117] = (void *)ddi_calc_small;      /* CalcDeferredContextHandleSize */
    a->funcs[118] = (void *)ddi_calc_small;      /* CalcPrivateDeferredContextSize */
    a->funcs[121] = (void *)ddi_calc_small;      /* CalcPrivateCommandListSize */
    a->funcs[124] = (void *)ddi_calc_small;      /* CalcPrivateTessellationShaderSize */
    a->funcs[136] = (void *)ddi_calc_small;      /* CalcPrivateUnorderedAccessViewSize */
    if (nfn >= 155) {
        a->funcs[152] = (void *)ddi_map;         /* DynamicConstantBufferMapNoOverwrite */
        a->funcs[153] = (void *)ddi_direct_flip; /* CheckDirectFlipSupport */
        if (a->sub_object) *a->sub_object = NULL;
    }

    if (a->dxgi.funcs) {
        uint32_t ngx = (nfn >= 155) ? 11 : 8;
        for (uint32_t i = 0; i < ngx; i++) a->dxgi.funcs[i] = (void *)dxgi_ok;
        a->dxgi.funcs[0] = (void *)dxgi_present;
        a->dxgi.funcs[1] = (void *)dxgi_get_gamma_caps;
        a->dxgi.funcs[4] = (void *)dxgi_residency;
        a->dxgi.funcs[5] = (void *)dxgi_rotate;
        if (ngx > 10) a->dxgi.funcs[10] = (void *)dxgi_reclaim;
    }

    Wp8gEsc esc = {0, WP8G_OP_PING, a->interface_version, a->version, a->flags, 0, 0, 0};
    send_esc(d, &esc);
    return S_OK;
}

static HRESULT umd_close_adapter(Handle adapter) {
    if (adapter.p) ((AdapterObj *)adapter.p)->used = 0;
    return S_OK;
}

static HRESULT umd_get_supported_versions(Handle adapter, uint32_t *count, uint64_t *versions) {
    (void)adapter;
    static const uint64_t supported[] = { 0x000B000A00020009ULL };
    if (!count) return E_INVALIDARG;
    if (!versions) { *count = 1; return S_OK; }
    uint32_t n = (*count < 1) ? *count : 1;
    for (uint32_t i = 0; i < n; i++) versions[i] = supported[i];
    *count = n;
    return S_OK;
}

static HRESULT umd_get_caps(Handle adapter, const CapsArgs *c) {
    (void)adapter;
    if (!c || !c->data) return E_INVALIDARG;
    z_memset(c->data, 0, c->size);
    if (c->type == 130 && c->size >= 4) {
        /* D3D11DDICAPS_3DPIPELINESUPPORT: 10.0, 10.1, 11.0 */
        *(uint32_t *)c->data = 0x7u;
    } else if (c->type == 129 && c->size >= 4) {
        /* D3D11DDICAPS_SHADER: compute shaders */
        *(uint32_t *)c->data = 0x2u;
    } else if (c->type == 1062 && c->size >= 4) {
        *(uint32_t *)c->data = 0x1fu;
    }
    return S_OK;
}

__declspec(dllexport) HRESULT OpenAdapter10_2(OpenAdapterArgs *a) {
    if (!a || !a->funcs) return E_INVALIDARG;
    AdapterObj *slot = &g_adapters[0];
    for (uint32_t i = 0; i < 16; i++) {
        if (!g_adapters[i].used) { slot = &g_adapters[i]; break; }
    }
    slot->used = 1;
    slot->rt_adapter = a->runtime.p;
    a->adapter.p = slot;
    a->funcs->CalcPrivateDeviceSize = umd_calc_device_size;
    a->funcs->CreateDevice = umd_create_device;
    a->funcs->CloseAdapter = umd_close_adapter;
    a->funcs->GetSupportedVersions = umd_get_supported_versions;
    a->funcs->GetCaps = umd_get_caps;
    return S_OK;
}

int DllMain(void *inst, uint32_t reason, void *res) {
    (void)inst; (void)reason; (void)res;
    return 1;
}
