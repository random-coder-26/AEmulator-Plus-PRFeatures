#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../qemu_a32jit/jit/a32jit.h"
typedef uint32_t U;
enum { MAX_THREADS=3,STACK=1024,TOP=4096,TEB=0,RUNNING,FINISHED,WAIT_SYNC };
static U current,nth=2,mem[4096];
static struct { U stack,stack_size,state,open; A32State cpu; } threads[MAX_THREADS];
#define PTR(x) ((unsigned char*)mem+(x))
#define WORD(x) mem[(x)/4]
static int readable(U p,U n) {return p && p<sizeof mem && n<=sizeof mem-p;}
#define writable readable
static int fetch(U pc) { return pc!=0x4000; }
static U lookup(const char *s) { assert(!strcmp(s,"KiUserApcDispatcher")); return 0x8001; }
#include "guest_apc.h"
int main(void) {
    U call[16]={0x3004,0x4001,7,8,[13]=100};
    WORD(100)=9;
    assert(apc_call("NtQueueApcThread",call) && call[0]==0xc0000008);
    threads[1].stack=4096; threads[1].stack_size=4096;
    threads[1].open=1;
    call[0]=0x3004;
    assert(apc_call("NtQueueApcThread",call) && !call[0]);
    A32State *cpu=&threads[1].cpu;
    cpu->r[13]=8128; cpu->r[15]=0x6000; cpu->d[31]=111;
    a32_set_fpscr(cpu,0x80000001);
    threads[1].state=WAIT_SYNC;
    apc_poll();
    assert(threads[1].state==WAIT_SYNC);
    current=1;
    U delay[]={1,160};
    assert(!apc_call("NtDelayExecution",delay));
    apc_poll();
    U sp=cpu->r[13],ctx=sp+16;
    assert(threads[1].state==RUNNING && cpu->r[15]==0x8000 && !(sp&7));
    assert(WORD(sp)==0x4001 && WORD(sp+4)==7 && WORD(sp+8)==8 && WORD(sp+12)==9);
    assert(WORD(ctx+4)==0xc0 && WORD(ctx+56)==8128 && WORD(ctx+64)==0x6000);
    cpu->d[31]=0; a32_set_fpscr(cpu,0);
    apc_restore(ctx,cpu);
    assert(!apcs[1].count && !apcs[1].frame && cpu->d[31]==111);
    assert(a32_get_fpscr(cpu)==0x80000001);
    U wait[]={~1u,1,0},alert[]={0x3004};
    assert(!apc_call("NtWaitForSingleObject",wait));
    threads[1].state=WAIT_SYNC;
    assert(apc_call("NtAlertThread",alert) && !alert[0]);
    apc_poll();
    assert(threads[1].state==RUNNING && cpu->r[0]==0x101);
    alert[0]=~1u;
    assert(apc_call("NtAlertThread",alert) && !alert[0]);
    assert(apc_call("NtWaitForSingleObject",wait) && wait[0]==0x101);
    assert(!apcs[1].alert);
}
