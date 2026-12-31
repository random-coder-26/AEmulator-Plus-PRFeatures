/* LSA reply arenas are private to their assigned guest process. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
typedef uint32_t U;
typedef unsigned char B;
typedef struct {
    struct GuestReplyPool { U sizes[4]; _Alignas(4096) B data[4][65536]; } replies[2];
} Session;
static Session storage,*session=&storage;
static int generic=1,session_fd=-1;
static U generic_pid=60,ram[128];
#define SVCHOST_PID 68
#define WORD(p) ram[(p)/4]
#define PTR(p) ((B*)ram+(p))
#define check(v,msg) assert(v)
static int known_service_pid(U p) { return p==68 || p==76; }
static int readable(U p,U len) { return p && p<sizeof ram && len<=sizeof ram-p; }
#define writable readable
#include "guest_replies.h"

int main(void) {
    U a[16]={0},target=0x7f44;
    a[13]=16; WORD(16)=0x1000; WORD(20)=4;
    for (U i=0;i<=4;i++) {
        a[0]=target; a[1]=24; a[3]=28; WORD(24)=0; WORD(28)=13;
        assert(reply_call("NtAllocateVirtualMemory",a));
        if (i<4) assert(!a[0] && WORD(24)==REPLY_BASE+i*65536 && WORD(28)==4096);
        else assert(a[0]==0xc0000017);
    }
    my_replies=session->replies;
    assert(reply_access(REPLY_BASE+4092,4) && !reply_access(REPLY_BASE+4093,4));
    assert(!reply_access(REPLY_BASE-1,1) && !reply_access(REPLY_BASE+4*65536,1));
    WORD(16)=36; WORD(32)=0x12345678;
    a[0]=target+8; a[1]=REPLY_BASE; a[2]=32; a[3]=4;
    assert(!reply_call("NtWriteVirtualMemory",a));
    a[0]=target;
    assert(reply_call("NtWriteVirtualMemory",a) && !a[0] && WORD(36)==4);
    assert(!memcmp(my_replies->data[0],PTR(32),4));
    generic_pid=68;
    a[0]=~0u; a[1]=24; a[2]=28; a[3]=0x8000; WORD(24)=REPLY_BASE;
    assert(reply_call("NtFreeVirtualMemory",a) && !a[0] && WORD(28)==4096);
    assert(!reply_access(REPLY_BASE,1) && reply_access(REPLY_BASE+65536,1));
    return 0;
}
