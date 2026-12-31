/*
 * Added for AEmulator Plus, 2026-12-26. GPL-3.0.
 *
 * aemuinput_drv.so: the X input driver of a Tizen guest. It reads the emulator's event stream (struct input_event from
 * /dev/input/event0, which the translator connects to the app's InputService) with plain read() and nothing else: no udev and no
 * EVIOC questions. One device is the touch screen (an absolute pointer whose button 1 is the finger), a second one, without a
 * descriptor of its own, carries the hardware keys the same stream delivers.
 */
#include <xorg-server.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <linux/input.h>

#include "xorgVersion.h"
#include "xf86.h"
#include "xf86Xinput.h"
#include "xf86Module.h"
#include "exevents.h"
#include "xkbsrv.h"
#include "xserver-properties.h"
#include <X11/Xatom.h>
#include <X11/extensions/XI2.h>

typedef struct {
    int keyboard;               /* this is the key device */
    int width, height;
    int x, y, down, wantDown, moved, slot;
    unsigned have;
    uint32_t id;
    ValuatorMask *mask;
    unsigned char buf[16 * 64];
} AemuInput;

static InputInfoPtr keysDevice;

static int envInt(const char *name, int def)
{
    const char *v = getenv(name);
    return v && atoi(v) > 0 ? atoi(v) : def;
}

/* A character device under the translator, or (a PC test) a unix socket with the same stream. */
static int openSource(const char *path)
{
    struct stat st;
    int fd;
    if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode)) {
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd >= 0 && connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
            close(fd);
            fd = -1;
        }
    } else {
        fd = open(path, O_RDONLY);
    }
    if (fd >= 0)
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

/*
 * Keys as Tizen's keymap names them (/var/xkb/tizen_key_layout_temp.txt): Home is KEY_MENU, the menu key KEY_PHONE, Back KEY_BACK,
 * volume and power their own codes. The app sends Android's idea of Home and Menu.
 */
static int tizenKey(int code)
{
    switch (code) {
    case KEY_HOME:
    case KEY_HOMEPAGE: return KEY_MENU;
    case KEY_MENU: return KEY_PHONE;
    case KEY_APPSELECT: return 184;     /* XF86TaskPane */
    default: return code;
    }
}

static void touchPost(InputInfoPtr info, AemuInput *p, int type)
{
    valuator_mask_zero(p->mask);
    valuator_mask_set(p->mask, 0, p->x);
    valuator_mask_set(p->mask, 1, p->y);
    xf86PostTouchEvent(info->dev, p->id, type, 0, p->mask);
}

/* A real XI 2.2 touch: toolkits that ask for touches get them, everybody else gets the pointer events the server emulates. */
static void touchReport(InputInfoPtr info, AemuInput *p)
{
#if XORG_VERSION_CURRENT < XORG_VERSION_NUMERIC(1, 14, 99, 2, 0)
    /*
     * Tizen 2.2 (X server 1.13, Samsung's): the server crashes on the first XI 2.2 touch event. The finger is the pointer and
     * button 1 instead. Added 2026-12-30.
     */
    if (p->wantDown || p->down) {
        if (p->wantDown)
            xf86PostMotionEvent(info->dev, TRUE, 0, 2, p->x, p->y);
        if (p->wantDown != p->down)
            xf86PostButtonEvent(info->dev, TRUE, 1, p->wantDown, 0, 2, p->x, p->y);
        p->down = p->wantDown;
    }
    p->moved = 0;
#else
    if (p->wantDown && !p->down) {
        p->id++;
        touchPost(info, p, XI_TouchBegin);
    } else if (!p->wantDown && p->down) {
        touchPost(info, p, XI_TouchEnd);
    } else if (p->down && p->moved) {
        touchPost(info, p, XI_TouchUpdate);
    }
    p->down = p->wantDown;
    p->moved = 0;
#endif
}

static void readEvents(InputInfoPtr info)
{
    AemuInput *p = info->private;

    for (;;) {
        ssize_t n = read(info->fd, p->buf + p->have, sizeof p->buf - p->have);
        unsigned off;
        if (n <= 0)
            break;
        p->have += n;
        for (off = 0; off + sizeof(struct input_event) <= p->have; off += sizeof(struct input_event)) {
            struct input_event e;
            memcpy(&e, p->buf + off, sizeof e);
            if (e.type == EV_ABS) {
                /* only the first finger: slot 0, or the first position of a protocol A frame */
                if (e.code == ABS_MT_SLOT)
                    p->slot = e.value;
                else if (e.code == ABS_X) {
                    p->x = e.value;
                    p->moved = 1;
                } else if (e.code == ABS_Y) {
                    p->y = e.value;
                    p->moved = 1;
                }
            } else if (e.type == EV_KEY) {
                if (e.code == BTN_TOUCH || e.code == BTN_LEFT) {
                    p->wantDown = e.value != 0;
                } else if (e.code < 248 && keysDevice && keysDevice->dev->public.on && e.value != 2) {
                    xf86PostKeyboardEvent(keysDevice->dev, tizenKey(e.code) + 8, e.value);
                }
            } else if (e.type == EV_SYN && e.code == SYN_REPORT) {
                touchReport(info, p);
            }
        }
        memmove(p->buf, p->buf + off, p->have - off);
        p->have -= off;
    }
}

static void pointerCtrl(DeviceIntPtr dev, PtrCtrl *ctrl) { }
static void bell(int percent, DeviceIntPtr dev, pointer ctrl, int unused) { }
static void kbdCtrl(DeviceIntPtr dev, KeybdCtrl *ctrl) { }

static int initPointer(DeviceIntPtr dev, AemuInput *p)
{
    unsigned char map[4] = { 0, 1, 2, 3 };
    Atom buttons[3], axes[2];

    buttons[0] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_LEFT);
    buttons[1] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_MIDDLE);
    buttons[2] = XIGetKnownProperty(BTN_LABEL_PROP_BTN_RIGHT);
    axes[0] = XIGetKnownProperty(AXIS_LABEL_PROP_ABS_X);
    axes[1] = XIGetKnownProperty(AXIS_LABEL_PROP_ABS_Y);
    if (!InitPointerDeviceStruct((DevicePtr)dev, map, 3, buttons, pointerCtrl, GetMotionHistorySize(), 2, axes))
        return BadAlloc;
    xf86InitValuatorAxisStruct(dev, 0, axes[0], 0, p->width - 1, 1000, 0, 1000, Absolute);
    xf86InitValuatorDefaults(dev, 0);
    xf86InitValuatorAxisStruct(dev, 1, axes[1], 0, p->height - 1, 1000, 0, 1000, Absolute);
    xf86InitValuatorDefaults(dev, 1);
#if XORG_VERSION_CURRENT >= XORG_VERSION_NUMERIC(1, 14, 99, 2, 0)
    if (!InitTouchClassDeviceStruct(dev, 10, XIDirectTouch, 2))
        return BadAlloc;
#endif
    p->mask = valuator_mask_new(2);
    return p->mask ? Success : BadAlloc;
}

static int aemuControl(DeviceIntPtr dev, int what)
{
    InputInfoPtr info = dev->public.devicePrivate;
    AemuInput *p = info->private;

    switch (what) {
    case DEVICE_INIT:
        if (p->keyboard)
            return InitKeyboardDeviceStruct(dev, NULL, bell, kbdCtrl) ? Success : BadAlloc;
        return initPointer(dev, p);
    case DEVICE_ON:
        if (!p->keyboard && info->fd < 0) {
            const char *path = getenv("AEMU_INPUT_DEVICE");
            info->fd = openSource(path ? path : "/dev/input/event0");
            if (info->fd >= 0)
                xf86AddEnabledDevice(info);
            else
                xf86IDrvMsg(info, X_ERROR, "no event device: %s\n", strerror(errno));
        }
        dev->public.on = TRUE;
        return Success;
    case DEVICE_OFF:
    case DEVICE_CLOSE:
        if (info->fd >= 0) {
            xf86RemoveEnabledDevice(info);
            close(info->fd);
            info->fd = -1;
        }
        dev->public.on = FALSE;
        return Success;
    }
    return BadValue;
}

static int aemuPreInit(InputDriverPtr drv, InputInfoPtr info, int flags)
{
    AemuInput *p = calloc(1, sizeof *p);
    char *type;

    if (!p)
        return BadAlloc;
    type = xf86SetStrOption(info->options, "Role", "touch");
    p->keyboard = type && !strcmp(type, "keys");
    free(type);
    p->width = envInt("AEMU_FB_WIDTH", 480);
    p->height = envInt("AEMU_FB_HEIGHT", 800);
    info->private = p;
    info->device_control = aemuControl;
    info->read_input = readEvents;
    info->type_name = (char *)(p->keyboard ? XI_KEYBOARD : XI_TOUCHSCREEN);
    info->fd = -1;
    if (p->keyboard)
        keysDevice = info;
    return Success;
}

static void aemuUnInit(InputDriverPtr drv, InputInfoPtr info, int flags)
{
    if (info == keysDevice)
        keysDevice = NULL;
    free(info->private);
    info->private = NULL;
    xf86DeleteInput(info, 0);
}

_X_EXPORT InputDriverRec AEMUINPUT = { 1, (char *)"aemuinput", NULL, aemuPreInit, aemuUnInit, NULL };

static pointer aemuPlug(pointer module, pointer options, int *errmaj, int *errmin)
{
    xf86AddInputDriver(&AEMUINPUT, module, 0);
    return module;
}

static XF86ModuleVersionInfo aemuInputVersion = {
    "aemuinput", MODULEVENDORSTRING, MODINFOSTRING1, MODINFOSTRING2, XORG_VERSION_CURRENT,
    1, 0, 0, ABI_CLASS_XINPUT, ABI_XINPUT_VERSION, MOD_CLASS_XINPUT, { 0, 0, 0, 0 }
};

_X_EXPORT XF86ModuleData aemuinputModuleData = { &aemuInputVersion, aemuPlug, NULL };
