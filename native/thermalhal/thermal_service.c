/*
 * android.hardware.thermal@1.0::IThermal/default for a 32-bit-only firmware whose own passthrough library is set aside
 * (TreeFixer.installThermalHal). The guest has no sensors or cooling devices to report, so all three methods answer
 * SUCCESS with an empty list. Raw hwbinder, on the same parcel code as native/radiohal. Build: sh build.sh
 */
#include "../radiohal/radio_binder.h"
#undef LOG
#define LOG(prio, ...) __android_log_print(prio, "aemu-thermal", __VA_ARGS__)

#define D_THERMAL "android.hardware.thermal@1.0::IThermal"
#define D_BASE "android.hidl.base@1.0::IBase"

static u8 g_node;
struct pfd { int fd; short events, revents; };

static void ibase(u32 code, int oneway) {
    static const char *const chain[] = { D_THERMAL, D_BASE };
    struct pb p;
    switch (code) {
    case IB_PING: case IB_DEBUG: reply_ok_empty(); return;
    case IB_CHAIN: case IB_DESCRIPTOR: case IB_HASH_CHAIN:
        pb_init(&p, 512, 8);
        pb_i32(&p, 0);
        if (code == IB_CHAIN) pb_string_vec(&p, chain, 2);
        else if (code == IB_DESCRIPTOR) pb_string(&p, D_THERMAL);
        else pb_empty_vec(&p);
        send_txn(BC_REPLY, 0, 0, 0, &p);
        return;
    default:
        if (!oneway) reply_status(UNKNOWN_TRANSACTION);
    }
}

/* getTemperatures (1), getCpuUsages (2), getCoolingDevices (3): ThermalStatus { code = SUCCESS, "" } and an empty hidl_vec */
static void reply_empty_list(void) {
    struct { u32 code, pad; struct hstr message; } *status = aalloc(sizeof *status);
    char *message = aalloc(1);
    struct pb p;
    pb_init(&p, 256, 8);
    pb_i32(&p, 0);
    status->message.ptr = (u64)(uptr)message;
    int parent = pb_ptr(&p, status, sizeof *status, -1, 0);
    pb_ptr(&p, message, 1, parent, 8);
    pb_empty_vec(&p);                 /* an empty hidl_vec has the same layout whatever its element type */
    send_txn(BC_REPLY, 0, 0, 0, &p);
}

static void handle_txn(const struct btd *tr) {
    int oneway = (tr->flags & TF_ONE_WAY) != 0;
    u64 buf = tr->buffer;
    if (tr->cookie != (u64)(uptr)&g_node) { if (!oneway) reply_status(UNKNOWN_TRANSACTION); }
    else if (tr->code >= 0x0f000000u) ibase(tr->code, oneway);
    else if (!oneway && tr->code >= 1 && tr->code <= 3) reply_empty_list();
    else if (!oneway) reply_status(UNKNOWN_TRANSACTION);
    w_cmd(BC_FREE_BUFFER, &buf, 8);
}

struct sync { int state; struct btd tr; };
static void process_br(const u8 *buf, size_t len, struct sync *s);
static int wait_reply(struct sync *s) {
    u8 rb[2048] __attribute__((aligned(8)));
    memset(s, 0, sizeof *s);
    int tries = 0;
    while (!s->state) {
        size_t n = 0;
        if (rw(rb, sizeof rb, &n) < 0) {
            struct pfd f;
            f.fd = g_fd; f.events = 1; f.revents = 0;
            poll(&f, 1, 500);
            if (++tries > 40) s->state = 2;
            continue;
        }
        process_br(rb, n, s);
    }
    return s->state == 1 ? 0 : -1;
}

static void process_br(const u8 *buf, size_t len, struct sync *s) {
    const u8 *p = buf, *end = buf + len;
    while (p + 4 <= end) {
        u32 cmd;
        memcpy(&cmd, p, 4);
        u32 sz = (cmd >> 16) & 0x3fff;
        p += 4;
        if (p + sz > end) break;
        switch (cmd) {
        case BR_TRANSACTION: case BR_TRANSACTION_SEC_CTX: {
            struct btd tr;
            memcpy(&tr, p, sizeof tr);
            handle_txn(&tr);
            break;
        }
        case BR_REPLY: {
            struct btd tr;
            memcpy(&tr, p, sizeof tr);
            if (s && !s->state) { s->tr = tr; s->state = 1; }
            else { u64 b = tr.buffer; w_cmd(BC_FREE_BUFFER, &b, 8); }
            break;
        }
        case BR_DEAD_REPLY: case BR_FAILED_REPLY:
            if (s && !s->state) s->state = 2;
            break;
        case BR_INCREFS: case BR_ACQUIRE: {
            u8 b[16];
            memcpy(b, p, 16);
            w_cmd(cmd == BR_INCREFS ? BC_INCREFS_DONE : BC_ACQUIRE_DONE, b, 16);
            break;
        }
        default: break;
        }
        p += sz;
    }
}

static int register_service(void) {
    struct pb p;
    struct sync s;
    int ok = 0;
    pb_init(&p, 512, 8);
    pb_cstr(&p, "android.hidl.manager@1.0::IServiceManager");
    pb_string(&p, "default");
    pb_node(&p, &g_node);
    send_txn(BC_TRANSACTION, 0, SM_ADD, 0, &p);
    if (wait_reply(&s) == 0) {
        if (!(s.tr.flags & TF_STATUS_CODE) && s.tr.data_size >= 8) {
            const i32 *v = (const i32 *)(uptr)s.tr.buffer;
            ok = v[0] == 0 && v[1] != 0;
        }
        u64 buf = s.tr.buffer;
        w_cmd(BC_FREE_BUFFER, &buf, 8);
    }
    rw(NULL, 0, NULL);
    g_ap = 0;
    return ok;
}

int main(int argc, char **argv, char **envp) {
    i32 version[2] = { 0, 0 };
    u32 zero = 0;
    (void)argc; (void)argv; (void)envp;
    g_fd = open("/dev/hwbinder", O_RDWR | O_CLOEXEC | 04000);
    if (g_fd < 0) { LOG(L_ERR, "cannot open /dev/hwbinder"); return 1; }
    if (ioctl(g_fd, (int)BINDER_VERSION, version) < 0 || version[0] != 8) LOG(L_WARN, "binder protocol version %d (expected 8)", version[0]);
    if (mmap(NULL, 1024 * 1024 - 8192, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, g_fd, 0) == (void *)-1) { LOG(L_ERR, "cannot map the transaction buffer"); return 1; }
    ioctl(g_fd, (int)BINDER_SET_MAX_THREADS, &zero);
    w_cmd(BC_ENTER_LOOPER, NULL, 0);
    rw(NULL, 0, NULL);
    int tries = 0;
    while (!register_service()) {
        if (++tries >= 240) { LOG(L_ERR, "%s/default was not accepted by hwservicemanager", D_THERMAL); return 1; }
        usleep(500000);
    }
    LOG(L_INFO, "registered %s/default", D_THERMAL);
    for (;;) {
        u8 rb[2048] __attribute__((aligned(8)));
        struct pfd f;
        rw(NULL, 0, NULL);
        g_ap = 0;
        f.fd = g_fd; f.events = 1; f.revents = 0;
        if (poll(&f, 1, -1) <= 0 || !(f.revents & 1)) { usleep(50000); continue; }
        size_t n = 0;
        if (rw(rb, sizeof rb, &n) < 0) continue;
        process_br(rb, n, NULL);
        rw(NULL, 0, NULL);
        g_ap = 0;
    }
}

typedef void init_func_t(int, char *[], char *[]);
typedef void fini_func_t(void);
__attribute__((section(".preinit_array"), used)) init_func_t *__PREINIT_ARRAY__[2] = { (init_func_t *)-1, 0 };
__attribute__((section(".init_array.0"), used)) init_func_t *__INIT_ARRAY__[2] = { (init_func_t *)-1, 0 };
__attribute__((section(".fini_array.0"), used)) fini_func_t *__FINI_ARRAY__[2] = { (fini_func_t *)-1, 0 };
__attribute__((used)) void *__dso_handle = 0;
__attribute__((used)) static void _start_main(void *raw_args) {
    struct { init_func_t **preinit_array; init_func_t **init_array; fini_func_t **fini_array; } array;
    array.preinit_array = __PREINIT_ARRAY__;
    array.init_array = __INIT_ARRAY__;
    array.fini_array = __FINI_ARRAY__;
    __libc_init(raw_args, 0, main, &array);
}
#if defined(__aarch64__)
__asm__(".text; .global _start; .type _start,%function; _start:"
        "bti j; mov x29,#0; mov x30,#0; mov x0,sp; b _start_main; .size _start, .-_start");
#elif defined(__arm__)
/* 2026-12-20: the 32-bit build (build-service-zig32.sh) for firmware with no 64-bit side; the binder structs stay the 64-bit-protocol ones */
__asm__(".text; .arm; .global _start; .type _start,%function; _start:"
        "mov fp,#0; mov lr,#0; mov r0,sp; b _start_main; .size _start, .-_start");
#else
#error unsupported architecture
#endif
