/* RM820 class devices. Touch input consists of append-only ASCII records
 * with a phase, two four-digit pixel coordinates and a newline. */
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <time.h>
#define CLASS_BASE 0x98cu
static struct ClassInput {
    const char *path;
    U open,iosb,event,buffer,capacity;
} class_input[]={
    {"\\Device\\TouchClass0"},
    {"\\Device\\PointerClass0"},
    {"\\Device\\WPKeyboardClass"}
};
static void class_cancel(struct ClassInput *dev) {
    if (!dev->iosb) return;
    if (writable(dev->iosb,8)) {
        WORD(dev->iosb+4)=0;
        WORD(dev->iosb)=0xc0000120;
    }
    sy_signal(dev->event);
    dev->event=dev->iosb=0;
}
static int class_input_call(const char *n,U *a) {
    if (generic_pid!=MOBILEUI_PID || !session->launch_ui) return 0;
    U count=sizeof class_input/sizeof class_input[0];
    if (!strcmp(n,"NtCreateFile") && readable(a[2],24)) {
        char path[512];
        if (!guest_name(WORD(a[2]+8),path)) return 0;
        for (U j=0;j<count;j++) {
            struct ClassInput *dev=&class_input[j];
            if (strcasecmp(path,dev->path)) continue;
            if (!writable(a[0],4) || !writable(a[3],8)) a[0]=0xc0000005;
            else if (dev->open) a[0]=0xc0000043;
            else {
                dev->open=1;
                WORD(a[0])=CLASS_BASE+4*j;
                WORD(a[3])=0; WORD(a[3]+4)=1;
                fprintf(stderr,"input opened %s handle=%x\n",path,WORD(a[0]));
                a[0]=0;
            }
            return 1;
        }
        return 0;
    }
    U idx=(a[0]-CLASS_BASE)/4;
    if (idx>=count || (a[0]&3) || !class_input[idx].open) return 0;
    struct ClassInput *dev=&class_input[idx];
    if (!strcmp(n,"NtReadFile")) {
        U sp=a[13];
        if (!readable(sp,12) || !writable(WORD(sp),8) ||
            !writable(WORD(sp+4),WORD(sp+8))) { a[0]=0xc0000005; return 1; }
        SyObject *evt=sy_get(a[1]&~1u);
        if (!evt || (evt->type!=SY_NOTIFY && evt->type!=SY_SYNC) ||
            a[2] || dev->iosb || !WORD(sp+8)) { a[0]=0xc000000d; return 1; }
        sy_lock(); evt->count=0; sy_unlock();
        dev->event=a[1]&~1u;
        dev->iosb=WORD(sp); dev->buffer=WORD(sp+4); dev->capacity=WORD(sp+8);
        WORD(dev->iosb+4)=0;
        WORD(dev->iosb)=a[0]=0x103;
        fprintf(stderr,"input pending %s bytes=%u event=%x\n",dev->path,WORD(sp+8),dev->event);
    } else if (!strcmp(n,"NtCancelIoFileEx") || !strcmp(n,"NtCancelIoFile")) {
        U ex=!strcmp(n,"NtCancelIoFileEx"),io=ex?a[2]:a[1];
        if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
        if (ex && (!dev->iosb || (a[1] && a[1]!=dev->iosb))) a[0]=0xc0000225;
        else { class_cancel(dev); a[0]=0; }
        WORD(io)=a[0]; WORD(io+4)=0;
    } else if (!strcmp(n,"NtClose")) {
        class_cancel(dev); dev->open=0; a[0]=0;
    } else return 0;
    return 1;
}

static U touch_serial,touch_down;
static int touch_deliver(char phase,U x,U y,uint64_t now) {
    struct ClassInput *dev=&class_input[0];
    if (!dev->iosb || dev->capacity<32 || !writable(dev->buffer,32) ||
        !writable(dev->iosb,8) || x>=768 || y>=1280) return 0;
    U flags=phase=='D'?1:phase=='M'?2:phase=='U'?4:0;
    if (!flags || (flags==1)==!!touch_down) return 0;
    touch_down=flags!=4;
    U packet[8]={32,++touch_serial,(U)(now/1000000),(U)(now/1000000),1,
                 1|(flags<<16),x|(y<<16),8|(8<<16)};
    memcpy(PTR(dev->buffer),packet,sizeof packet);
    WORD(dev->iosb+4)=sizeof packet;
    WORD(dev->iosb)=0;
    U event=dev->event;
    dev->event=dev->iosb=0;
    sy_signal(event);
    fprintf(stderr,"TouchClass delivered %u %c %u %u\n",touch_serial,phase,x,y);
    return 1;
}
static void touch_poll(void) {
    if (!class_input[0].iosb) return;
    static int fd=-1;
    static off_t offset;
    static uint64_t next;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC,&ts);
    uint64_t now=(uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
    if (now<next) return;
    next=now+8000000;
    if (fd<0) {
        const char *path=getenv("WP8_TOUCH");
        if (!path) { next=UINT64_MAX; return; }
        fd=open(path,O_RDONLY|O_CLOEXEC|O_NONBLOCK);
        if (fd<0) return;
    }
    char record[10];
    if (pread(fd,record,10,offset)!=10) return;
    offset+=10;
    U x=0,y=0;
    for (U j=1;j<=8;j++) {
        if (record[j]<'0' || record[j]>'9') return;
        if (j<=4) x=x*10+record[j]-'0';
        else y=y*10+record[j]-'0';
    }
    if (record[9]=='\n') touch_deliver(record[0],x,y,now);
}
