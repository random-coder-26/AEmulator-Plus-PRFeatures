#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef uint32_t U;
typedef uint8_t B;
#define MAX_THREADS 4
#define TEB 0
enum { RUNNING, WAIT_WNF, FINISHED };
static struct { U launch_ui; struct GuestState { uint64_t name; U stamp,len,limit; B data[4096]; } states[4]; } mock,*session=&mock;
typedef struct { U state; struct { U r[16]; } cpu; } Thread;
static Thread threads[MAX_THREADS];
static U current,nth=1,mem[2048],locked;
#define PTR(x) ((B*)mem+(x))
#define WORD(x) mem[(x)/4]
static int readable(U p,U len) { return p && p<sizeof mem && len<=sizeof mem-p; }
#define writable readable
static uint64_t u64(B *b) { uint64_t x; memcpy(&x,b,8); return x; }
static void reg_lock(void) { assert(!locked); locked=1; }
static void reg_unlock(void) { assert(locked); locked=0; }
static U lookup(const char *s) { assert(!strcmp(s,"RtlpWnfNotificationThread")); return 1; }
static U spawn_thread(U fn,U size,U reserve,U commit,int worker) { assert(fn==1 && size==5120); return nth++; }
static U system_watch_access(uint64_t id,U *limit) { *limit=4; return 0; }
#include <stdlib.h>
#include "state_watch.h"
int main(void) {
    struct GuestState *s=mock.states;
    s->name=0x41c64e6da3be9845ULL;
    memcpy(PTR(80),&s->name,8);
    U args[]={80,0,5,17},status=0;
    assert(state_watch_call("NtSubscribeWnfStateChange",args) && !args[0]);
    state_poll(); assert(!watch_thread);
    s->stamp=1; s->len=3; memcpy(s->data,"abc",3);
    state_poll(); assert(watch_thread==1);
    assert(watch_next(256,66,&status) && status==0xc0000023);
    current=1;
    U wait[]={256,5120};
    assert(state_watch_call("NtWaitForWnfNotifications",wait) && !wait[0]);
    assert(WORD(272)==1 && WORD(292)==3 && !memcmp(PTR(320),"abc",3));
    wait[0]=256;
    assert(state_watch_call("NtWaitForWnfNotifications",wait) && threads[1].state==WAIT_WNF);
    state_poll(); assert(threads[1].state==WAIT_WNF);
    s->stamp=2; s->len=0;
    state_poll(); assert(threads[1].state==RUNNING && WORD(272)==2 && !WORD(292));
    args[0]=80;
    assert(state_watch_call("NtUnsubscribeWnfStateChange",args) && !args[0] && !watch_count);
    assert(!locked);
    uint64_t name=0x41c61d22a3bc9075ULL;
    memcpy(PTR(80),&name,8);
    args[0]=80;
    unsetenv("WP8_SYSTEM_WNF");
    assert(!state_watch_call("NtSubscribeWnfStateChange",args));
    setenv("WP8_SYSTEM_WNF","1",1);
    assert(state_watch_call("NtSubscribeWnfStateChange",args) && !args[0]);
    assert(mock.states[1].name==name && mock.states[1].limit==4 && watch_count==1);
    args[0]=80;
    assert(state_watch_call("NtUnsubscribeWnfStateChange",args) && !args[0] && !watch_count);
}
