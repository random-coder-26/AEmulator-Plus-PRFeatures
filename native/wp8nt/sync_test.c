/* Deterministic scheduler tests with a small guest memory arena. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
typedef uint32_t U;
typedef struct { U type,refs,owner,max; int count; char name[96]; } SyObject;
enum { SY_OBJECTS=32,MAX_THREADS=2,TEB=0,RUNNING,FINISHED,WAIT_SYNC,NCHILDREN=16 };
enum { APP_PID_BASE=252,SVCHOST_PID=68,SVCHOST_END=196 };
static int known_service_pid(U pid) { return pid==68; }
#include "app_handles.h"
static struct { U app_exit[APP_MAX],service_exit[16]; U sy_lock; SyObject sy[SY_OBJECTS]; } sess,*session=&sess;
static U ram[256],current,nth=1,wininit=1,generic=1,generic_pid=52,nwait;
#define PTR(x) ((unsigned char *)ram+(x))
#define WORD(x) ram[(x)/4]
#define check(x,m) assert(x)
static int readable(U p,U len) { return p && p<sizeof ram && len<=sizeof ram-p; }
#define writable readable
static const char *test_name;
static int guest_name(U p,char *s) {
    if (!test_name || !p) return 0;
    strcpy(s,test_name);
    return 1;
}
static uint64_t now;
static uint64_t mono_ns(void) { return now; }
static uint64_t system_time(void) { return 100; }
typedef struct { U key; } Packet;
static struct { U target,port,child_obj; Packet packet; } waits[2];
static U posted;
static void post_to(U port,Packet p) { assert(port==2 && p.key==99); posted++; }
static struct { U state,open; struct { U r[16]; } cpu; } threads[2];
typedef struct { U process,resumed,host,exit_object; } Child;
static Child children[NCHILDREN];
typedef struct { U type,dispatcher,signaled; } Timer;
static Timer timers[1]; static U ntimers=1;
static void poll_children(void) {}
#include "process_refs.h"
static void boot_signal(U pid,const char *name) {}
static SyObject *al_wait_object(U h) { return NULL; }
#include "sync.h"

int main(void) {
    sy_boot_objects();
    {
        char name[96];
        generic_pid=APP_PID_BASE;
        WORD(808)=1;
        test_name="AppContainerNamedObjects\\S-1-15-2-42\\ScreenCap.Evt.000000fc.00000001";
        assert(sy_name(800,name) && !strcmp(name,"SCREENCAP.EVT.000000FC.00000001"));
        generic_pid++;
        assert(sy_name(800,name) && strcmp(name,"SCREENCAP.EVT.000000FC.00000001"));
        generic_pid=52;
        WORD(808)=0;
        test_name=NULL;
    }
    {
    U flags_obj;
    assert(!sy_object("",SY_NOTIFY,1,0,&flags_obj));
    U h=sy_handle(flags_obj),q[16]={h,4,200,2,[13]=160};
    WORD(160)=204; WORD(200)=0x101;
    assert(sync_call("NtSetInformationObject",q) && !q[0]);
    q[0]=h; WORD(200)=0;
    assert(sync_call("NtQueryObject",q) && !q[0] && WORD(200)==0x101 && WORD(204)==2);
    q[0]=h;
    assert(sync_call("NtClose",q) && q[0]==0xc0000235 && sy_get(h));
    q[0]=h; WORD(200)=0;
    assert(sync_call("NtSetInformationObject",q) && !q[0]);
    q[0]=h;
    assert(sync_call("NtClose",q) && !q[0] && !sy_get(h));
    WORD(160)=0;
    }
    U app_id=app_exit_object(252);
    assert(wait_object(APP_HANDLE_BASE)==session->sy+app_id-1 && !wait_object(APP_HANDLE_BASE+4));
    U exit_id=service_exit_object(68);
    assert(wait_object(0x7f44)==session->sy+exit_id-1);
    U a[16]={0};
    a[13]=64; a[1]=80;
    int64_t interval=-50;
    memcpy(PTR(80),&interval,8);
    assert(sync_call("NtDelayExecution",a));
    now=4999; sync_poll(); assert(threads[0].state==WAIT_SYNC);
    now++; sync_poll(); assert(threads[0].state==RUNNING && !threads[0].cpu.r[0]);
    assert(sy_deadline(INT64_MIN)==UINT64_MAX && sy_deadline(110)==6000);
    U obj;
    assert(!sy_object("",SY_SYNC,1,0,&obj));
    U e=sy_handle(obj);
    sy_signal(e);
    a[0]=e; a[1]=0; a[2]=92; a[3]=8; WORD(64)=100;
    assert(sync_call("NtQueryEvent",a) && !a[0]);
    assert(WORD(92)==1 && WORD(96)==1 && WORD(100)==8);
    children[1]=(Child){1,1,42,0};
    U h=new_ref(1,0,0);
    assert(wait_object(0x810)==wait_object(h));
    children[1].process=0;
    assert(!wait_object(0x810) && referenced(1));
    a[0]=h; a[2]=0;
    assert(sync_call("NtWaitForSingleObject",a) && threads[0].state==WAIT_SYNC);
    nwait=1; waits[0]=(typeof(waits[0])){h,2,child_wait_index(h),{99}};
    *process_ref(h)=(ProcessRef){0};
    assert(!wait_object(h));
    sync_poll(); assert(!posted && threads[0].state==WAIT_SYNC);
    session->sy[children[1].exit_object-1].count=1;
    sync_poll(); sync_poll();
    assert(posted==1 && threads[0].state==RUNNING && threads[0].cpu.r[0]==0);
    /* Installer instances must be able to acquire a fresh named mutex
       once the previous worker closes the last handle. */
    U mutex,again;
    assert(!sy_object("WORKER_MUTEX",SY_MUTANT,1,1,&mutex));
    U first=sy_handle(mutex);
    assert(sy_object("WORKER_MUTEX",SY_MUTANT,1,1,&again)==0x40000000 && mutex==again);
    U second=sy_handle(again);
    a[0]=first; assert(sync_call("NtClose",a) && !a[0]);
    assert(sy_get(second)->refs==1);
    a[0]=second; assert(sync_call("NtClose",a) && !a[0]);
    assert(!sy_object("WORKER_MUTEX",SY_MUTANT,1,1,&again));
    session->app_exit[APP_MAX-1]=children[1].exit_object;
    assert(wait_object(APP_THREAD_BASE-8)==session->sy+children[1].exit_object-1);
    nth=2; threads[1].open=1; threads[1].state=RUNNING;
    a[0]=0x3004; a[1]=0; a[2]=0;
    assert(sync_call("NtWaitForSingleObject",a) && threads[0].state==WAIT_SYNC);
    sync_poll(); assert(threads[0].state==WAIT_SYNC);
    threads[1].state=FINISHED;
    sync_poll(); assert(threads[0].state==RUNNING && !threads[0].cpu.r[0]);
    threads[1].open=0;
    assert(!wait_object(0x3004));
    a[0]=~1u; a[1]=1; a[2]=0;
    assert(sync_call("NtWaitForSingleObject",a) && threads[0].state==WAIT_SYNC);
    sync_poll(); assert(threads[0].state==WAIT_SYNC);
    U full;
    while (!sy_object("",SY_NOTIFY,1,0,&full)) {}
    assert(!session->sy_lock && sy_object("",SY_NOTIFY,1,0,&full)==0xc000009a);
    session->sy[full].refs=0;
    assert(!sy_object("",SY_NOTIFY,1,0,&full));
}
