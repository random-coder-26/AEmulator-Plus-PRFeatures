/*
 * Added for AEmulator Plus, 2026-12-26. GPL-3.0.
 *
 * aemu_drv.so: the X video driver of a Tizen guest. The firmware's own Xorg (1.16) comes with Samsung's sec_drv.so only, which needs the
 * SoC's DRM device; this one stands in for it. X draws into an ordinary 32-bit buffer in memory, and the parts it damages are copied to
 * the emulator's framebuffer (/dev/graphics/fb0, the file the app's screen view reads) in whatever format that reports: RGB565 or 32 bit.
 * No acceleration, no DRI2: EFL is told to render in software.
 */
#include <xorg-server.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>

#include "xorgVersion.h"
#include "xf86.h"
#include "xf86_OSproc.h"
#include "xf86Module.h"
#include "mipointer.h"
#include "micmap.h"
#include "fb.h"
#include "damage.h"
#include "xf86cmap.h"
#include "xf86Crtc.h"

#define NAME "aemu"
#define VERSION 1000

typedef struct {
    int fd;
    uint8_t *fbmem;
    size_t fbsize;
    int fbbpp, fbstride, width, height;
    uint32_t *shadow;
    DamagePtr damage;
    CreateScreenResourcesProcPtr CreateScreenResources;
    CloseScreenProcPtr CloseScreen;
    ScreenBlockHandlerProcPtr BlockHandler;
} AemuRec, *AemuPtr;

#define AEMUPTR(s) ((AemuPtr)((s)->driverPrivate))

static int envInt(const char *name, int def)
{
    const char *v = getenv(name);
    return v && atoi(v) > 0 ? atoi(v) : def;
}

/* The framebuffer's geometry: the translator answers the fbdev ioctls; a plain file (a PC test) has none, so the environment says it. */
static Bool aemuOpen(ScrnInfoPtr scrn, AemuPtr a)
{
    static const char *paths[] = { "/dev/graphics/fb0", "/dev/fb0" };
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    const char *env = getenv("AEMU_FB");
    unsigned i;

    a->fd = env ? open(env, O_RDWR) : -1;
    for (i = 0; a->fd < 0 && i < 2; i++)
        a->fd = open(paths[i], O_RDWR);
    if (a->fd < 0) {
        xf86DrvMsg(scrn->scrnIndex, X_ERROR, "no framebuffer\n");
        return FALSE;
    }
    a->width = envInt("AEMU_FB_WIDTH", 0);
    a->height = envInt("AEMU_FB_HEIGHT", 0);
    a->fbbpp = envInt("AEMU_FB_BPP", 0);
    memset(&var, 0, sizeof var);
    memset(&fix, 0, sizeof fix);
    if (ioctl(a->fd, FBIOGET_VSCREENINFO, &var) == 0 && var.xres && var.yres) {
        a->width = var.xres;
        a->height = var.yres;
        a->fbbpp = var.bits_per_pixel;
        if (ioctl(a->fd, FBIOGET_FSCREENINFO, &fix) != 0)
            fix.line_length = 0;
    }
    if (a->width <= 0 || a->height <= 0) {
        xf86DrvMsg(scrn->scrnIndex, X_ERROR, "framebuffer size unknown\n");
        return FALSE;
    }
    if (a->fbbpp != 16)
        a->fbbpp = 32;
    a->fbstride = fix.line_length ? (int)fix.line_length : a->width * a->fbbpp / 8;
    a->fbsize = (size_t)a->fbstride * a->height;
    if (lseek(a->fd, 0, SEEK_END) >= 0 && lseek(a->fd, 0, SEEK_END) < (off_t)a->fbsize)
        if (ftruncate(a->fd, a->fbsize) != 0)
            xf86DrvMsg(scrn->scrnIndex, X_WARNING, "cannot grow the framebuffer file\n");
    a->fbmem = mmap(NULL, a->fbsize, PROT_READ | PROT_WRITE, MAP_SHARED, a->fd, 0);
    if (a->fbmem == MAP_FAILED) {
        xf86DrvMsg(scrn->scrnIndex, X_ERROR, "cannot map the framebuffer\n");
        a->fbmem = NULL;
        return FALSE;
    }
    xf86DrvMsg(scrn->scrnIndex, X_INFO, "framebuffer %dx%d, %d bpp, stride %d\n", a->width, a->height, a->fbbpp, a->fbstride);
    return TRUE;
}

static void aemuCopy(AemuPtr a, int x1, int y1, int x2, int y2)
{
    int x, y;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > a->width) x2 = a->width;
    if (y2 > a->height) y2 = a->height;
    if (x2 <= x1 || y2 <= y1)
        return;
    for (y = y1; y < y2; y++) {
        const uint32_t *src = a->shadow + (size_t)y * a->width + x1;
        uint8_t *line = a->fbmem + (size_t)y * a->fbstride;
        if (a->fbbpp == 16) {
            uint16_t *dst = (uint16_t *)line + x1;
            for (x = x1; x < x2; x++) {
                uint32_t p = *src++;
                *dst++ = (uint16_t)(((p >> 8) & 0xf800) | ((p >> 5) & 0x07e0) | ((p >> 3) & 0x001f));
            }
        } else {
            /* RGBA in memory, as the emulator's 32-bit screens are */
            uint32_t *dst = (uint32_t *)line + x1;
            for (x = x1; x < x2; x++) {
                uint32_t p = *src++;
                *dst++ = 0xff000000u | ((p & 0xff) << 16) | (p & 0xff00) | ((p >> 16) & 0xff);
            }
        }
    }
}

static void aemuFlush(ScreenPtr screen)
{
    AemuPtr a = AEMUPTR(xf86ScreenToScrn(screen));
    RegionPtr region;
    BoxPtr box;
    int n;

    if (!a->damage)
        return;
    region = DamageRegion(a->damage);
    if (!RegionNotEmpty(region))
        return;
    n = RegionNumRects(region);
    box = RegionRects(region);
    for (; n > 0; n--, box++)
        aemuCopy(a, box->x1, box->y1, box->x2, box->y2);
    DamageEmpty(a->damage);
}

static void aemuBlockHandler(ScreenPtr screen, pointer timeout, pointer readmask)
{
    AemuPtr a = AEMUPTR(xf86ScreenToScrn(screen));

    screen->BlockHandler = a->BlockHandler;
    screen->BlockHandler(screen, timeout, readmask);
    a->BlockHandler = screen->BlockHandler;
    screen->BlockHandler = aemuBlockHandler;
    aemuFlush(screen);
}

static Bool aemuCreateScreenResources(ScreenPtr screen)
{
    AemuPtr a = AEMUPTR(xf86ScreenToScrn(screen));
    PixmapPtr pixmap;
    Bool ok;

    screen->CreateScreenResources = a->CreateScreenResources;
    ok = screen->CreateScreenResources(screen);
    screen->CreateScreenResources = aemuCreateScreenResources;
    if (!ok)
        return FALSE;
    pixmap = screen->GetScreenPixmap(screen);
    a->damage = DamageCreate(NULL, NULL, DamageReportNone, TRUE, screen, screen);
    if (!a->damage)
        return FALSE;
    DamageRegister(&pixmap->drawable, a->damage);
    return TRUE;
}

static Bool aemuCloseScreen(ScreenPtr screen)
{
    ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
    AemuPtr a = AEMUPTR(scrn);

    if (a->damage) {
#if XORG_VERSION_CURRENT < XORG_VERSION_NUMERIC(1, 14, 99, 2, 0)
        /* (the drawable is an argument up to 1.14: Tizen 2.2's 1.13) */
        DamageUnregister(&screen->GetScreenPixmap(screen)->drawable, a->damage);
#else
        DamageUnregister(a->damage);
#endif
        DamageDestroy(a->damage);
        a->damage = NULL;
    }
    screen->BlockHandler = a->BlockHandler;
    screen->CreateScreenResources = a->CreateScreenResources;
    screen->CloseScreen = a->CloseScreen;
    scrn->vtSema = FALSE;
    return screen->CloseScreen(screen);
}

/* one output, one mode: what RandR tells Enlightenment about the screen */
static Bool aemuResize(ScrnInfoPtr scrn, int width, int height)
{
    return width == scrn->virtualX && height == scrn->virtualY;
}
static const xf86CrtcConfigFuncsRec aemuConfigFuncs = { aemuResize };

static void aemuCrtcDpms(xf86CrtcPtr c, int mode) { }
static Bool aemuCrtcModeFixup(xf86CrtcPtr c, DisplayModePtr m, DisplayModePtr a) { return TRUE; }
static void aemuCrtcPrepare(xf86CrtcPtr c) { }
static void aemuCrtcModeSet(xf86CrtcPtr c, DisplayModePtr m, DisplayModePtr a, int x, int y) { }
static void aemuCrtcCommit(xf86CrtcPtr c) { }
static void aemuCrtcGamma(xf86CrtcPtr c, CARD16 *r, CARD16 *g, CARD16 *b, int size) { }

static const xf86CrtcFuncsRec aemuCrtcFuncs = {
    .dpms = aemuCrtcDpms,
    .mode_fixup = aemuCrtcModeFixup,
    .prepare = aemuCrtcPrepare,
    .mode_set = aemuCrtcModeSet,
    .commit = aemuCrtcCommit,
    .gamma_set = aemuCrtcGamma,
};

static void aemuOutputDpms(xf86OutputPtr o, int mode) { }
static int aemuOutputModeValid(xf86OutputPtr o, DisplayModePtr m) { return MODE_OK; }
static Bool aemuOutputModeFixup(xf86OutputPtr o, DisplayModePtr m, DisplayModePtr a) { return TRUE; }
static void aemuOutputPrepare(xf86OutputPtr o) { }
static void aemuOutputCommit(xf86OutputPtr o) { }
static void aemuOutputModeSet(xf86OutputPtr o, DisplayModePtr m, DisplayModePtr a) { }
static xf86OutputStatus aemuOutputDetect(xf86OutputPtr o) { return XF86OutputStatusConnected; }
static void aemuOutputDestroy(xf86OutputPtr o) { }

static DisplayModePtr aemuOutputModes(xf86OutputPtr o)
{
    ScrnInfoPtr scrn = o->scrn;
    DisplayModePtr m = xf86CVTMode(scrn->virtualX, scrn->virtualY, 60, FALSE, FALSE);
    m->HDisplay = scrn->virtualX;       /* CVT rounds the width to a multiple of 8 */
    m->VDisplay = scrn->virtualY;
    m->type = M_T_DRIVER | M_T_PREFERRED;
    xf86SetModeDefaultName(m);
    return m;
}

static const xf86OutputFuncsRec aemuOutputFuncs = {
    .dpms = aemuOutputDpms,
    .mode_valid = aemuOutputModeValid,
    .mode_fixup = aemuOutputModeFixup,
    .prepare = aemuOutputPrepare,
    .commit = aemuOutputCommit,
    .mode_set = aemuOutputModeSet,
    .detect = aemuOutputDetect,
    .get_modes = aemuOutputModes,
    .destroy = aemuOutputDestroy,
};

static Bool aemuPreInit(ScrnInfoPtr scrn, int flags)
{
    AemuPtr a;
    rgb zeros = { 0, 0, 0 };
    Gamma gzeros = { 0.0, 0.0, 0.0 };
    xf86CrtcPtr crtc;
    xf86OutputPtr output;
    int dpi;

    if (flags & PROBE_DETECT)
        return FALSE;
    a = calloc(1, sizeof *a);
    if (!a)
        return FALSE;
    scrn->driverPrivate = a;
    scrn->monitor = scrn->confScreen->monitor;
    if (!aemuOpen(scrn, a))
        return FALSE;
    if (!xf86SetDepthBpp(scrn, 24, 0, 32, Support32bppFb))
        return FALSE;
    if (!xf86SetWeight(scrn, zeros, zeros) || !xf86SetDefaultVisual(scrn, -1) || !xf86SetGamma(scrn, gzeros))
        return FALSE;
    scrn->rgbBits = 8;
    scrn->progClock = TRUE;
    scrn->chipset = (char *)"framebuffer";
    scrn->videoRam = a->fbsize / 1024;
    scrn->virtualX = scrn->displayWidth = a->width;
    scrn->virtualY = a->height;

    xf86CrtcConfigInit(scrn, &aemuConfigFuncs);
    xf86CrtcSetSizeRange(scrn, 1, 1, a->width, a->height);
    crtc = xf86CrtcCreate(scrn, &aemuCrtcFuncs);
    output = xf86OutputCreate(scrn, &aemuOutputFuncs, "LVDS1");
    if (!crtc || !output)
        return FALSE;
    output->possible_crtcs = 1;
    dpi = envInt("AEMU_DPI", 207);
    output->mm_width = (a->width * 254 + dpi * 5) / (dpi * 10);
    output->mm_height = (a->height * 254 + dpi * 5) / (dpi * 10);
    scrn->xDpi = scrn->yDpi = dpi;
    if (!xf86InitialConfiguration(scrn, TRUE))
        return FALSE;
    scrn->currentMode = scrn->modes;
    if (!scrn->currentMode)
        return FALSE;
    if (!xf86LoadSubModule(scrn, "fb"))
        return FALSE;
    return TRUE;
}

/* the app's screen is the panel: the server's screen saver has nothing to switch */
static Bool aemuSaveScreen(ScreenPtr screen, int mode) { return TRUE; }

#if XORG_VERSION_CURRENT < XORG_VERSION_NUMERIC(1, 14, 99, 2, 0)
/*
 * Tizen 2.2 (Galaxy Gear): Samsung's extensions built into its X server wrap screen->ConfigNotify and call what they wrapped
 * without looking whether there was anything. On the watch its own driver (DRI2) has put a handler there; without one the server
 * jumps to address 0 at the first window that is moved or resized.
 */
static int aemuConfigNotify(WindowPtr w, int x, int y, int width, int height, int bw, WindowPtr sibling) { return Success; }
#endif

static Bool aemuScreenInit(ScreenPtr screen, int argc, char **argv)
{
    ScrnInfoPtr scrn = xf86ScreenToScrn(screen);
    AemuPtr a = AEMUPTR(scrn);

    a->shadow = calloc((size_t)a->width * a->height, 4);
    if (!a->shadow)
        return FALSE;
    miClearVisualTypes();
    if (!miSetVisualTypes(scrn->depth, miGetDefaultVisualMask(scrn->depth), scrn->rgbBits, scrn->defaultVisual))
        return FALSE;
    if (!miSetPixmapDepths())
        return FALSE;
    if (!fbScreenInit(screen, a->shadow, a->width, a->height, scrn->xDpi, scrn->yDpi, a->width, scrn->bitsPerPixel))
        return FALSE;
    if (scrn->bitsPerPixel > 8) {
        VisualPtr v;
        for (v = screen->visuals + screen->numVisuals; --v >= screen->visuals;) {
            if ((v->class | DynamicClass) == DirectColor) {
                v->offsetRed = scrn->offset.red;
                v->offsetGreen = scrn->offset.green;
                v->offsetBlue = scrn->offset.blue;
                v->redMask = scrn->mask.red;
                v->greenMask = scrn->mask.green;
                v->blueMask = scrn->mask.blue;
            }
        }
    }
    fbPictureInit(screen, 0, 0);
    xf86SetBlackWhitePixels(screen);
    xf86SetBackingStore(screen);
    miDCInitialize(screen, xf86GetPointerScreenFuncs());
    scrn->vtSema = TRUE;
    if (!xf86CrtcScreenInit(screen))
        return FALSE;
    if (!miCreateDefColormap(screen))
        return FALSE;
    a->CreateScreenResources = screen->CreateScreenResources;
    screen->CreateScreenResources = aemuCreateScreenResources;
    a->BlockHandler = screen->BlockHandler;
    screen->BlockHandler = aemuBlockHandler;
    a->CloseScreen = screen->CloseScreen;
    screen->CloseScreen = aemuCloseScreen;
    screen->SaveScreen = aemuSaveScreen;
#if XORG_VERSION_CURRENT < XORG_VERSION_NUMERIC(1, 14, 99, 2, 0)
    if (!screen->ConfigNotify)
        screen->ConfigNotify = aemuConfigNotify;
#endif
    return TRUE;
}

static Bool aemuSwitchMode(ScrnInfoPtr scrn, DisplayModePtr mode) { return TRUE; }
static void aemuAdjustFrame(ScrnInfoPtr scrn, int x, int y) { }
static Bool aemuEnterVT(ScrnInfoPtr scrn) { return TRUE; }
static void aemuLeaveVT(ScrnInfoPtr scrn) { }
static void aemuFreeScreen(ScrnInfoPtr scrn) { }
static ModeStatus aemuValidMode(ScrnInfoPtr scrn, DisplayModePtr m, Bool verbose, int flags) { return MODE_OK; }

static const OptionInfoRec *aemuOptions(int chipid, int busid)
{
    static const OptionInfoRec none[] = { { -1, NULL, OPTV_NONE, { 0 }, FALSE } };
    return none;
}
static void aemuIdentify(int flags) { xf86Msg(X_INFO, NAME ": AEmulator Plus framebuffer\n"); }

static Bool aemuProbe(DriverPtr drv, int flags)
{
    GDevPtr *sections;
    int i, n, entity;
    Bool found = FALSE;

    if (flags & PROBE_DETECT)
        return FALSE;
    n = xf86MatchDevice(NAME, &sections);
    for (i = 0; i < n; i++) {
        ScrnInfoPtr scrn;
        entity = xf86ClaimNoSlot(drv, 0, sections[i], TRUE);
        scrn = xf86AllocateScreen(drv, 0);
        if (!scrn)
            continue;
        xf86AddEntityToScreen(scrn, entity);
        scrn->driverVersion = VERSION;
        scrn->driverName = (char *)NAME;
        scrn->name = (char *)NAME;
        scrn->Probe = aemuProbe;
        scrn->PreInit = aemuPreInit;
        scrn->ScreenInit = aemuScreenInit;
        scrn->SwitchMode = aemuSwitchMode;
        scrn->AdjustFrame = aemuAdjustFrame;
        scrn->EnterVT = aemuEnterVT;
        scrn->LeaveVT = aemuLeaveVT;
        scrn->FreeScreen = aemuFreeScreen;
        scrn->ValidMode = aemuValidMode;
        found = TRUE;
    }
    free(sections);
    return found;
}

static Bool aemuDriverFunc(ScrnInfoPtr scrn, xorgDriverFuncOp op, pointer ptr)
{
    if (op == GET_REQUIRED_HW_INTERFACES) {
        *(xorgHWFlags *)ptr = HW_SKIP_CONSOLE;      /* no VT, no I/O ports */
        return TRUE;
    }
    return FALSE;
}

_X_EXPORT DriverRec AEMU = {
    VERSION, (char *)NAME, aemuIdentify, aemuProbe, aemuOptions, NULL, 0, aemuDriverFunc
};

static pointer aemuSetup(pointer module, pointer opts, int *errmaj, int *errmin)
{
    static Bool done = FALSE;
    if (!done) {
        done = TRUE;
        xf86AddDriver(&AEMU, module, HaveDriverFuncs);
        return (pointer)1;
    }
    if (errmaj)
        *errmaj = LDR_ONCEONLY;
    return NULL;
}

static XF86ModuleVersionInfo aemuVersion = {
    NAME, MODULEVENDORSTRING, MODINFOSTRING1, MODINFOSTRING2, XORG_VERSION_CURRENT,
    1, 0, 0, ABI_CLASS_VIDEODRV, ABI_VIDEODRV_VERSION, MOD_CLASS_VIDEODRV, { 0, 0, 0, 0 }
};

_X_EXPORT XF86ModuleData aemuModuleData = { &aemuVersion, aemuSetup, NULL };
