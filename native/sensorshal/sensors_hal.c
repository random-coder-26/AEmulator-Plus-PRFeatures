/*
 * sensors.default.so — sensors HAL of AEmulator for Android 2.3–7.x: an accelerometer fed by the phone.
 *
 * The host writes fixed 16-byte records into the FIFO /dev/aemu_sensors: int32 type, float x, y, z (the phone's own
 * accelerometer, m/s²). poll() turns them into sensors_event_t while the guest has the sensor activated.
 *
 * On 32-bit ARM the layouts used here are identical from 2.3 to 7.1: sensor_t is 68 bytes (the 4.4/5.0 fields
 * fifo*, stringType, requiredPermission, maxDelay, flags took the place of the old reserved words) and
 * sensors_event_t is 104 bytes. The device API version is chosen from ro.build.version.sdk: 0.1 up to 4.3,
 * 1.1 on 4.4, 1.3 from 5.0 (SensorService of 7.x refuses 1.0 devices).
 */
#include <stdint.h>

extern int open(const char *path, int flags, ...);
extern long read(int fd, void *buf, unsigned long n);
extern int close(int fd);
extern int access(const char *path, int mode);
extern long write(int fd, const void *buf, unsigned long n);
extern void *calloc(unsigned long n, unsigned long size);
extern void free(void *p);
extern int __system_property_get(const char *name, char *value);
struct timespec_ { long sec; long nsec; };
extern int clock_gettime(int clk, struct timespec_ *ts);
extern int nanosleep(const struct timespec_ *a, struct timespec_ *b);
struct pollfd_ { int fd; short events, revents; };
extern int poll(struct pollfd_ *fds, unsigned long nfds, int timeout_ms);

#define O_RDWR 2
#define O_CLOEXEC 02000000
#define EXPORT __attribute__((visibility("default")))

struct hw_module;
struct hw_device;
struct hw_module_methods { int (*open)(const struct hw_module *m, const char *id, struct hw_device **dev); };
struct hw_module {
    uint32_t tag;
    uint16_t module_api_version, hal_api_version;
    const char *id, *name, *author;
    struct hw_module_methods *methods;
    void *dso;
    unsigned long reserved[25]; /* uint32 on 32-bit, uint64 on 64-bit */
};
struct hw_device {
    uint32_t tag, version;
    struct hw_module *module;
    unsigned long reserved[12];
    int (*close)(struct hw_device *dev);
};

struct sensor_t {
    const char *name, *vendor;
    int version, handle, type;
    float maxRange, resolution, power;
    int32_t minDelay;
    uint32_t fifoReservedEventCount, fifoMaxEventCount;
    const char *stringType, *requiredPermission;
    long maxDelay;          /* 64-bit wide on LP64 */
    unsigned long flags;
    void *reserved[2];
};
struct sensors_event_t {
    int32_t version, sensor, type, reserved0;
    int64_t timestamp;
    float data[16];
    uint32_t flags, reserved1[3];
};
struct sensors_module {
    struct hw_module common;
    int (*get_sensors_list)(struct sensors_module *m, const struct sensor_t **list);
    void (*set_operation_mode)(unsigned mode);  /* 5.0+, unused here */
};
struct poll_device {
    struct hw_device common;
    int (*activate)(struct poll_device *d, int handle, int enabled);
    int (*setDelay)(struct poll_device *d, int handle, int64_t ns);
    int (*poll)(struct poll_device *d, struct sensors_event_t *data, int count);
    int (*batch)(struct poll_device *d, int handle, int flags, int64_t period_ns, int64_t timeout);
    int (*flush)(struct poll_device *d, int handle);
    int (*inject_sensor_data)(struct poll_device *d, const struct sensors_event_t *data);
    /* Xiaomi's 5.0 SensorService (MI 2, MIUI 7) has four vendor calls between poll and batch: there batch is
     * the slot at 0x5c and flush the one at 0x60, and 0x4c..0x58 take (dev, int[, int]). In AOSP these are the
     * first reserved slots, never called. */
    int (*vendor58)(struct poll_device *d, int a, int b);
    int (*batch_mi)(struct poll_device *d, int handle, int flags, int64_t period_ns, int64_t timeout);
    int (*flush_mi)(struct poll_device *d, int handle);
    void *reserved[5];
    /* ours */
    int fd;
    volatile unsigned active;           /* bit <handle>: the guest has that sensor activated */
    volatile unsigned dirty;            /* bit <handle>: an on-change event is owed (just activated, or the fold angle changed) */
    volatile int flush_pending[5];      /* per handle */
    volatile float angle;               /* hinge angle in degrees, as the host last said (180: flat) */
    int mi_layout;
    int bounded;    /* 8.0+: poll() returns after an idle wait instead of blocking for ever, see dev_poll */
};

#define HARDWARE_MODULE_TAG 0x484d4f44
#define HARDWARE_DEVICE_TAG 0x48574454
#define SENSOR_TYPE_ACCELEROMETER 1
#define SENSOR_TYPE_META_DATA 0
#define META_DATA_FLUSH_COMPLETE 1
#define HANDLE_ACCEL 1
#define GRAVITY 9.80665f

/*
 * Foldables (added 2026-12-27, Pixel Fold / Android 13): the firmware's FoldableDeviceStateProvider asks SensorManager for
 * the hinge angle and the hall sensors of the hinge, and dumps them by name while it decides the device state. With none
 * in the list getDefaultSensor() gives null and DeviceStateManagerService dies in its constructor ("Attempt to invoke
 * virtual method 'java.lang.String android.hardware.Sensor.getName()' on a null object reference"), which takes
 * system_server and zygote with it. These sensors are advertised only when the firmware declares the hinge angle feature
 * (android.hardware.sensor.hinge_angle), and the app's fold button drives them: the host sends one record
 * (FOLD_REC_TYPE, hinge angle in degrees, 0, 0) whenever the posture changes. The hall sensors follow the angle: 1.0
 * (magnet near) while the device is shut.
 * The hinge angle sensor MUST carry SENSOR_FLAG_WAKE_UP: sensors.h says to implement it only as a wake-up sensor, and
 * SensorManager.getDefaultSensor(TYPE_HINGE_ANGLE) looks for a wake-up one and returns null for a non-wake-up one even
 * though it is in the list (the 2026-12-27 20:04 boot: both fold lookups null, "sensor or listener is null" twice, then the
 * NPE).
 * The firmware picks the hall sensor out of getSensorList() by its name or string type. The app reads those out of the
 * firmware's own device state jar into HALL_ID_FILE (line 1: string type, line 2: name, either may be empty); without
 * the file the defaults below stand (the name is what a real Pixel Fold lists, the string type is a guess).
 *
 * The hinge angle EVENT must not carry type 36: the sensors@1.0 implementation only converts types up to 35 and private
 * ones, and convertFromSensorEvent() aborts the whole service on anything else (convert.cpp:202 CHECK_GE, 2026-12-27
 * 20:27 boot). So through HIDL the event goes out with a private type, whose data[] is copied as is; the framework
 * finds the Sensor by handle, so listeners still get it as the hinge angle sensor.
 */
#define SENSOR_TYPE_HINGE_ANGLE 36
#define SENSOR_TYPE_HINGE_EVENT 0x10024     /* private type of the hinge event through the 1.0 HIDL wrapper */
#define HALL_ID_FILE "/vendor/etc/aemu_hall_sensor"
#define SENSOR_TYPE_HALL 0x10019            /* SENSOR_TYPE_DEVICE_PRIVATE_BASE (0x10000) + 25 */
#define SENSOR_FLAG_WAKE_UP 1
#define SENSOR_FLAG_ON_CHANGE (1 << 1)      /* reporting mode on-change, REPORTING_MODE_SHIFT 1 */
#define HANDLE_HINGE 2
#define HANDLE_HALL1 3
#define HANDLE_HALL2 4
#define HANDLE_MAX 4
#define FOLD_MASK ((1u << HANDLE_HINGE) | (1u << HANDLE_HALL1) | (1u << HANDLE_HALL2))
#define FOLD_REC_TYPE SENSOR_TYPE_HINGE_ANGLE
#define FOLD_CLOSED_BELOW 20.0f             /* degrees: at or under this the hall sensors read "closed" */
#define FOLD_ANGLE_FLAT 180.0f

static struct sensor_t sensors[] = { {
    .name = "AEmulator 3-axis Accelerometer", .vendor = "AEmulator", .version = 1, .handle = HANDLE_ACCEL,
    .type = SENSOR_TYPE_ACCELEROMETER, .maxRange = 4.0f * GRAVITY, .resolution = 1.0f / 4096.0f, .power = 0.2f,
    .minDelay = 10000, .stringType = "android.sensor.accelerometer",
    /* never NULL: the sensors@1.0 wrapper of 8.0 copies it into a hidl_string, which calls strlen() on it */
    .requiredPermission = "", .maxDelay = 1000000, .flags = 0,
}, {
    .name = "AEmulator Hinge Angle", .vendor = "AEmulator", .version = 1, .handle = HANDLE_HINGE,
    .type = SENSOR_TYPE_HINGE_ANGLE, .maxRange = 360.0f, .resolution = 1.0f, .power = 0.1f,
    .minDelay = 0, .stringType = "android.sensor.hinge_angle",
    .requiredPermission = "", .maxDelay = 0, .flags = SENSOR_FLAG_WAKE_UP | SENSOR_FLAG_ON_CHANGE,
}, {
    .name = "DRV5032 Hall Effect Sensor", .vendor = "AEmulator", .version = 1, .handle = HANDLE_HALL1,
    .type = SENSOR_TYPE_HALL, .maxRange = 1.0f, .resolution = 1.0f, .power = 0.1f,
    .minDelay = 0, .stringType = "com.google.sensor.hall_effect",
    .requiredPermission = "", .maxDelay = 0, .flags = SENSOR_FLAG_WAKE_UP | SENSOR_FLAG_ON_CHANGE,
}, {
    .name = "AEmulator Hall Sensor 2", .vendor = "AEmulator", .version = 1, .handle = HANDLE_HALL2,
    .type = SENSOR_TYPE_HALL, .maxRange = 1.0f, .resolution = 1.0f, .power = 0.1f,
    .minDelay = 0, .stringType = "com.google.hardware.sensor.hall_effect",
    .requiredPermission = "", .maxDelay = 0, .flags = SENSOR_FLAG_ON_CHANGE,
} };

/* the firmware declares a hinge angle sensor: it is a foldable and the fold sensors are advertised */
static int is_foldable(void) {
    return access("/vendor/etc/permissions/android.hardware.sensor.hinge_angle.xml", 0) == 0 ||
           access("/system/etc/permissions/android.hardware.sensor.hinge_angle.xml", 0) == 0;
}

/* hall sensor 1 takes the identity the firmware asks for, when the app found it */
static void load_hall_id(void) {
    static char buf[256];
    static int done;
    if (done) return;
    done = 1;
    int fd = open(HALL_ID_FILE, O_CLOEXEC);
    if (fd < 0) return;
    long n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    char *type = buf, *p = buf;
    while (*p && *p != '\n') p++;
    if (*p) *p++ = 0;
    char *name = p;
    while (*p && *p != '\n') p++;
    *p = 0;
    if (*type) sensors[HANDLE_HALL1 - 1].stringType = type;
    if (*name) sensors[HANDLE_HALL1 - 1].name = name;
}

static int get_list(struct sensors_module *m, const struct sensor_t **list) {
    static int said;
    int n = is_foldable() ? HANDLE_MAX : 1;
    (void)m;
    load_hall_id();
    *list = sensors;
    if (!said) {   /* once, to the service's log (run/sensors-hal-1-0.log): did the fold sensors go out? */
        said = 1;
#define SAY(msg) write(2, msg, sizeof(msg) - 1)
        if (n == 1) SAY("sensors.default: not a foldable, 1 sensor\n");
        else SAY("sensors.default: foldable, 4 sensors (accel, hinge, hall x2)\n");
#undef SAY
    }
    return n;
}

static int is_fold_handle(int handle) { return handle >= HANDLE_HINGE && handle <= HANDLE_MAX; }

static int64_t now_ns(void) {
    struct timespec_ t;
    clock_gettime(1 /* CLOCK_MONOTONIC */, &t);
    return (int64_t)t.sec * 1000000000LL + t.nsec;
}

static int dev_activate(struct poll_device *d, int handle, int en) {
    if (handle < HANDLE_ACCEL || handle > HANDLE_MAX) return -22;
    if (en) {
        d->active |= 1u << handle;
        if (is_fold_handle(handle)) d->dirty |= 1u << handle;   /* on-change: the current value goes out at once */
    } else {
        d->active &= ~(1u << handle);
        d->dirty &= ~(1u << handle);
    }
    return 0;
}
static int dev_set_delay(struct poll_device *d, int handle, int64_t ns) { (void)d; (void)handle; (void)ns; return 0; }
static int dev_batch(struct poll_device *d, int handle, int flags, int64_t p, int64_t t) { (void)d; (void)handle; (void)flags; (void)p; (void)t; return 0; }
static int dev_flush(struct poll_device *d, int handle) {
    if (d->mi_layout) return 0;   /* a vendor call sits in this slot there */
    if (handle < HANDLE_ACCEL || handle > HANDLE_MAX) return -22;
    d->flush_pending[handle]++;
    return 0;
}
static int dev_vendor(struct poll_device *d, int a, int b) { (void)d; (void)a; (void)b; return 0; }
static int dev_batch_mi(struct poll_device *d, int handle, int flags, int64_t p, int64_t t) { (void)handle; (void)flags; (void)p; (void)t; d->mi_layout = 1; return 0; }
static int dev_flush_mi(struct poll_device *d, int handle) { d->mi_layout = 1; if (handle < HANDLE_ACCEL || handle > HANDLE_MAX) return -22; d->flush_pending[handle]++; return 0; }
static int dev_inject(struct poll_device *d, const struct sensors_event_t *e) { (void)d; (void)e; return -38; }

/* How long an idle poll() waits for a host record before it returns 0 events (8.0+ only). */
#define IDLE_POLL_MS 100

static void fill_flush_complete(struct sensors_event_t *e, int handle) {
    for (unsigned i = 0; i < sizeof(*e) / 4; i++) ((uint32_t *)e)[i] = 0;
    e->version = 3; /* META_DATA_VERSION */
    e->type = SENSOR_TYPE_META_DATA;
    ((int32_t *)e->data)[0] = META_DATA_FLUSH_COMPLETE; /* meta_data.what */
    ((int32_t *)e->data)[1] = handle;                   /* meta_data.sensor */
}

/*
 * 8.0+: ISensors::poll() of the AOSP sensors@1.0 implementation holds a lock around this call and, when a second
 * poll() arrives while the first one is still inside the HAL, logs "ISensors::poll() re-entry. I do not know what to do
 * except killing myself." and exit(-1)s the whole service. A poll() that never returns while no host record arrives
 * (host sensors off, screen hidden, accelerometer not activated) leaves exactly that trap armed: a client that is gone
 * (system_server restarted, Samsung's SensorService polling from a second thread) leaves its poll() stuck in here, the
 * next poll() kills the service, and SensorService aborts system_server on the DEAD_OBJECT it then gets
 * ("Abort due to ISensors hidl service failure"). So from 8.0 on an idle poll() returns 0 events after IDLE_POLL_MS;
 * SensorService just polls again. Before 8.0 the old blocking behaviour is kept: those SensorServices poll from one
 * thread and have no such check.
 */
static int dev_poll(struct poll_device *d, struct sensors_event_t *out, int count) {
    if (count <= 0) return 0;
    /* bounded (8.0+): give up after IDLE_POLL_MS without an event to report; records for a sensor nobody activated are
     * dropped here without ending the wait, or the host's feed would make SensorService spin on empty polls */
    int64_t deadline = d->bounded ? now_ns() + (int64_t)IDLE_POLL_MS * 1000000LL : 0;
    for (;;) {
        for (int h = HANDLE_ACCEL; h <= HANDLE_MAX; h++) {
            if (d->flush_pending[h] > 0) {
                d->flush_pending[h]--;
                fill_flush_complete(out, h);
                return 1;
            }
        }
        /* an on-change fold sensor owes its value (it was just activated, or the host moved the hinge) */
        unsigned owed = d->dirty & d->active & FOLD_MASK;
        if (owed) {
            int h = HANDLE_HINGE;
            while (!(owed & (1u << h))) h++;
            d->dirty &= ~(1u << h);
            float a = d->angle;
            struct sensors_event_t *e = out;
            for (unsigned i = 0; i < sizeof(*e) / 4; i++) ((uint32_t *)e)[i] = 0;
            e->version = (int32_t)sizeof(*e);
            e->sensor = h;
            /* bounded = 8.0+ = behind the HIDL wrapper, see SENSOR_TYPE_HINGE_EVENT */
            e->type = h != HANDLE_HINGE ? SENSOR_TYPE_HALL : d->bounded ? SENSOR_TYPE_HINGE_EVENT : SENSOR_TYPE_HINGE_ANGLE;
            e->timestamp = now_ns();
            e->data[0] = h == HANDLE_HINGE ? a : (a <= FOLD_CLOSED_BELOW ? 1.0f : 0.0f);
            return 1;
        }
        if (d->bounded && now_ns() >= deadline) return 0;
        if (d->fd < 0) {
            /* no host channel: never busy-loop, sleep like an idle sensor */
            struct timespec_ ts = { 0, d->bounded ? (long)IDLE_POLL_MS * 1000000L : 200000000L };
            nanosleep(&ts, 0);
            if (d->bounded) return 0;
            continue;
        }
        int32_t rec[4];
        struct pollfd_ p = { d->fd, 1 /* POLLIN */, 0 };
        int r = poll(&p, 1, d->bounded ? IDLE_POLL_MS : 200);
        if (r <= 0 || !(p.revents & 1)) continue;   /* idle: the deadline above decides */
        if (read(d->fd, rec, sizeof(rec)) != (long)sizeof(rec)) {
            /* readable but no record (hang-up/error): back off instead of spinning */
            struct timespec_ ts = { 0, 10000000 };
            nanosleep(&ts, 0);
            continue;
        }
        if (rec[0] == FOLD_REC_TYPE) {
            /* the host moved the hinge: remembered even while no fold sensor is activated (it is sent once at boot) */
            float a = *(float *)&rec[1];
            if (a != d->angle) { d->angle = a; d->dirty |= FOLD_MASK; }
            continue;
        }
        if (!(d->active & (1u << HANDLE_ACCEL)) || rec[0] != SENSOR_TYPE_ACCELEROMETER) continue;
        struct sensors_event_t *e = out;
        for (unsigned i = 0; i < sizeof(*e) / 4; i++) ((uint32_t *)e)[i] = 0;
        e->version = (int32_t)sizeof(*e);
        e->sensor = HANDLE_ACCEL;
        e->type = SENSOR_TYPE_ACCELEROMETER;
        e->timestamp = now_ns();
        e->data[0] = *(float *)&rec[1];
        e->data[1] = *(float *)&rec[2];
        e->data[2] = *(float *)&rec[3];
        ((int8_t *)&e->data[3])[0] = 3; /* SENSOR_STATUS_ACCURACY_HIGH */
        return 1;
    }
}

static int dev_close(struct hw_device *h) {
    struct poll_device *d = (struct poll_device *)h;
    if (d->fd >= 0) close(d->fd);
    free(d);
    return 0;
}

static int sensors_open(const struct hw_module *m, const char *id, struct hw_device **out) {
    (void)id;
    struct poll_device *d = calloc(1, sizeof(*d));
    if (!d) return -12;
    char sdk[92] = { 0 };
    __system_property_get("ro.build.version.sdk", sdk);
    int api = 0;
    for (int i = 0; sdk[i] >= '0' && sdk[i] <= '9'; i++) api = api * 10 + (sdk[i] - '0');
    d->bounded = api >= 26;
    d->angle = FOLD_ANGLE_FLAT;
    d->common.tag = HARDWARE_DEVICE_TAG;
    /* HARDWARE_DEVICE_API_VERSION(major, minor) = (major << 24) | (minor << 16) | header version */
    /* 8.0+: the HIDL wrapper compares with SENSORS_DEVICE_API_VERSION_1_3 exactly, header version (1) included */
    d->common.version = api >= 26 ? ((1u << 24) | (3u << 16) | 1) : api >= 21 ? ((1u << 24) | (3u << 16)) : api >= 19 ? ((1u << 24) | (1u << 16)) : 1;
    d->common.module = (struct hw_module *)m;
    d->common.close = dev_close;
    d->activate = dev_activate;
    d->setDelay = dev_set_delay;
    d->poll = dev_poll;
    d->batch = dev_batch;
    d->flush = dev_flush;
    d->inject_sensor_data = dev_inject;
    d->vendor58 = dev_vendor;
    d->batch_mi = dev_batch_mi;
    d->flush_mi = dev_flush_mi;
    /* O_RDWR: no EOF when the host has not started writing yet */
    d->fd = open("/dev/aemu_sensors", O_RDWR | O_CLOEXEC);
    *out = &d->common;
    return 0;
}

static struct hw_module_methods methods = { sensors_open };

EXPORT struct sensors_module HMI = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = 1,
        .hal_api_version = 0,
        .id = "sensors",
        .name = "AEmulator sensors",
        .author = "AEmulator",
        .methods = &methods,
    },
    .get_sensors_list = get_list,
};
