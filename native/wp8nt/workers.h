#include "guest_clock.h"
static uint64_t system_time(void);
/* SVC-boundary scheduling. One host thread owns the JIT and all handle
 * state. Blocked threads keep the PC after SVC until a packet wakes them. */
enum { PORT=0x44, FACTORY=0x48, MAX_THREADS=48, MAX_PACKETS=64, MAX_PORTS=12 };
enum { RUNNING, WAIT_PORT, SUSPENDED, WAIT_ALERT, WAIT_ALPC, FINISHED, WAIT_WNF, WAIT_UI, WAIT_SYNC=0x100000 };
typedef struct {
    A32State cpu;
    unsigned char handle_flags[2];
    U priority,io_priority, open, wait, attrs, teb, context, stack, stack_size, state, output, capacity, count;
    U queue,single,home; /* port waited on; NtRemoveIoCompletion form; factory + 1 */
    uint64_t deadline; /* port wait timeout, 0 = none */
} Thread;
static Thread threads[MAX_THREADS];
static U current, nth=1;
#define CALLBACK 0x22000000u
#define RESULT (ENV+0x3000)
typedef struct { U type,dispatcher; int armed, signaled; uint64_t deadline, period; } Timer; /* ns, CLOCK_MONOTONIC */
static Timer timers[64];
static U ntimers,nwait;
static void timer_state(Timer *t,int signal);
typedef struct { U key,apc,status,info; } Packet;
static U child_wait_index(U h);
static struct { U target,port,child_obj; Packet packet; } waits[128];
/* Completion ports and worker factories. Port 0 keeps the handle 0x44 (factory 0: 0x48), which the
 * ALPC and pipe glue use; further ones get handles of their own. */
typedef struct { Packet queue[MAX_PACKETS]; U head,used; } Ioc;
typedef struct { U start,parameter,max,min,reserve,commit,bindings,port,workers; uint64_t idle; } Factory;
static Ioc ioc[MAX_PORTS];
static Factory fac[MAX_PORTS];
static U nioc=1,nfac;
static U port_handle(U i) { return i?0x8000+4*i:PORT; }
static U fac_handle(U i) { return i?0x8100+4*i:FACTORY; }
static int port_index(U h) {
    for (U i=0;i<nioc;i++) if (port_handle(i)==h && (i || completion)) return i;
    return -1;
}
static int fac_index(U h) {
    for (U i=0;i<nfac;i++) if (fac_handle(i)==h) return i;
    return -1;
}

static U spawn_thread(U start,U arg,U reserve,U commit,int worker) {
    check(nth<MAX_THREADS,"thread limit");
    U id=nth++;
    Thread *t=&threads[id];
    t->stack=STACK+id*0x200000;
    (void)commit; /* the whole reservation is committed */
    t->stack_size=(reserve+0xffff)&~0xffffu;
    if (!t->stack_size || t->stack_size>0x100000) t->stack_size=0x100000;
    U top=t->stack+t->stack_size;
    t->teb=ENV-id*65536;
    t->context=t->teb+0x4000;
    map(t->stack,t->stack_size);
    map(t->teb,65536);
    U teb=t->teb,ctx=t->context;
    WORD(teb+4)=top; WORD(teb+8)=t->stack; WORD(teb+24)=teb;
    WORD(teb+32)=WORD(TEB+32); // Keep worker IDs disjoint from all primary threads, including LSASS (64).
    WORD(teb+36)=0x1000+WORD(TEB+32)*256+4*id; WORD(teb+48)=PEB;
    WORD(ctx)=0x200007;
    WORD(ctx+4)=start; WORD(ctx+8)=arg;
    WORD(ctx+56)=top-0x100;
    WORD(ctx+64)=lookup("RtlUserThreadStart")&~1u;
    WORD(ctx+68)=0x30;
    A32State *s=&t->cpu;
    s->tpidrurw=teb;
    s->r[0]=ctx; s->r[1]=(U)(uintptr_t)nt.base;
    s->r[13]=top-0x500; s->r[14]=RETURN|1;
    s->r[15]=lookup("LdrInitializeThunk")&~1u; s->thumb=1;
    fprintf(stderr,"%s %u TEB=%08x entry=%08x param=%08x\n",worker?"worker":"thread",id,teb,start,arg);
    return id;
}
static int process_rundown;
static void spawn_worker(U f) {
    if (process_rundown) return;
    if (fac[f].workers>=fac[f].max || nth>=MAX_THREADS) return;
    // A worker can itself block on the loader lock before it reaches
    // NtWorkerFactoryWorkerReady. Do not exhaust all guest thread slots.
    if (fac[f].workers>=8 && fac[f].workers>=fac[f].min) return;
    U id=spawn_thread(fac[f].start,fac[f].parameter,fac[f].reserve,fac[f].commit,1);
    threads[id].home=f+1;
    fac[f].workers++;
}

static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000000ull+t.tv_nsec; }
static void post(Packet p);
static void post_to(U port,Packet p);
/* Expired timers signal their object and, when a wait completion packet targets the timer,
 * queue that packet on the thread pool port once (the pool re-associates for the next round). */
static int timers_fire(void) {
    int fired=0; uint64_t now=mono_ns();
    for (U i=0;i<ntimers;i++) {
        Timer *t=&timers[i];
        if (!t->armed || t->deadline>now) continue;
        U handle=0x100+4*i; fired=1;
        if (t->period) t->deadline+=t->period*((now-t->deadline)/t->period+1); else t->armed=0;
        t->signaled=1;
        for (U j=0;j<nwait;j++) if (waits[j].target==handle) {
            Packet p=waits[j].packet; waits[j].target=0; post_to(waits[j].port,p);
            if (t->type) t->signaled=0;
            break;
        }
        timer_state(t,t->signaled);
    }
    for (U i=0;i<nth;i++) if (threads[i].state==WAIT_PORT && threads[i].deadline && threads[i].deadline<=now) {
        threads[i].state=RUNNING; threads[i].cpu.r[0]=0x102; fired=1;
        if (!threads[i].single) WORD(threads[i].count)=0;
    }
    return fired;
}
static int timers_pending(uint64_t *next) {
    int any=0;
    for (U i=0;i<ntimers;i++) if (timers[i].armed && (!any || timers[i].deadline<*next)) { *next=timers[i].deadline; any=1; }
    for (U i=0;i<nth;i++) if (threads[i].state==WAIT_PORT && threads[i].deadline && (!any || threads[i].deadline<*next)) { *next=threads[i].deadline; any=1; }
    return any;
}
static int api_channel=-1;
static void pipes_complete(void);
static void await_wininit(void);
static void touch_poll(void);
static void sync_poll(void);
static void alpc_poll(void);
static void alpc_idle(void);
// A worker can block after a packet is queued. Recheck the queue when
// scheduling, even if no additional packets arrive to trigger post_to.
static void ensure_workers(void) {
    if (WORD(TEB+32)<44) return;
    for (U f=0;f<nfac;f++) {
        if (!ioc[fac[f].port].used || fac[f].workers>=fac[f].max) continue;
        U i=1;
        while (i<nth && (threads[i].home!=f+1 || threads[i].state!=RUNNING)) i++;
        if (i==nth) spawn_worker(f);
    }
}
static void state_poll(void);
static void apc_poll(void);
static void schedule(void) {
    apc_poll();
    timers_fire();
    touch_poll();
    sync_poll();
    alpc_poll();
    if (!process_rundown) state_poll();
    ensure_workers();
    for (U step=1;step<=nth;step++) {
        U id=(current+step)%nth;
        if (threads[id].state==RUNNING) { current=id; return; }
    }
    if (WORD(TEB+32)==28 && threads[0].state==FINISHED) {
        U ready[2]={0,0};
        for (U j=1;j<nth;j++) if (threads[j].state==WAIT_ALPC) {
            if (threads[j].wait==0x300) ready[0]=threads[j].wait;
            if (threads[j].wait==0x304) ready[1]=threads[j].wait;
        }
        if (ready[0] && ready[1]) {
            if (api_channel>=0) { await_wininit(); return; }
            static int started;
            if (!started) {
                fprintf(stderr,"CSRSS initial thread exited, API and SB listeners waiting\n");
                check(send(1,ready,sizeof ready,MSG_NOSIGNAL)==sizeof ready,"server ready");
                started=1;
            }
            U packet[80];
            int got=recv(1,packet,sizeof packet,0);
            if (got<=0) _exit(0);
            check(got>=24 && got==(packet[0]>>16),"subsystem packet");
            for (U j=1;j<nth;j++) {
                Thread *t=threads+j;
                if (t->state!=WAIT_ALPC || t->wait!=0x304) continue;
                check(got<=t->capacity && writable(t->output,got),"SB message");
                memcpy(PTR(t->output),packet,got);
                if (t->count) WORD(t->count)=0;
                t->state=RUNNING; current=j;
                fprintf(stderr,"delivered SB message type %x to T%u\n",packet[1],j);
                return;
            }
        }
    }
    // A pending pipe listen may have gained a client since the last request.
    pipes_complete();
    for (U step=1;step<=nth;step++) {
        U id=(current+step)%nth;
        if (threads[id].state==RUNNING) { current=id; return; }
    }
    // A client process can be woken by another process: poll the shared objects and timers.
    if (WORD(TEB+32)>=44) for (int idle=0;;idle++) {
        if (idle==100) fprintf(stderr,"P%u idle\n",WORD(TEB+32));
        alpc_idle();
        timers_fire();
        pipes_complete();
        touch_poll();
        sync_poll();
        if (!process_rundown) state_poll();
        alpc_poll();
        ensure_workers();
        for (U step=1;step<=nth;step++) {
            U id=(current+step)%nth;
            if (threads[id].state==RUNNING) { current=id; return; }
        }
    }
    uint64_t next;
    while (timers_pending(&next)) {
        uint64_t now=mono_ns();
        if (next>now) { struct timespec d={(next-now)/1000000000ull,(next-now)%1000000000ull}; nanosleep(&d,NULL); }
        timers_fire();
        for (U step=1;step<=nth;step++) {
            U id=(current+step)%nth;
            if (threads[id].state==RUNNING) { current=id; return; }
        }
    }
    check(0,"all guest threads blocked");
}

static void deliver(Thread *t) {
    Ioc *q=&ioc[t->queue];
    U n=0;
    while (n<(t->single?1:t->capacity) && q->used) {
        Packet *p=&q->queue[q->head];
        if (t->single) { WORD(t->output)=p->key; WORD(t->capacity)=p->apc; WORD(t->count)=p->status; WORD(t->count+4)=p->info; }
        else memcpy(PTR(t->output+16*n),p,16);
        q->head=(q->head+1)%MAX_PACKETS;
        q->used--; n++;
    }
    if (!t->single) WORD(t->count)=n;
    t->cpu.r[0]=0;
    t->state=RUNNING;
}
static void post_to(U port,Packet p) {
    Ioc *q=&ioc[port];
    if (q->used==MAX_PACKETS) { fprintf(stderr,"port %u queue full, packet dropped\n",port); return; }
    q->queue[(q->head+q->used)%MAX_PACKETS]=p;
    q->used++;
    for (U i=0;i<nth;i++) if (threads[i].state==WAIT_PORT && threads[i].queue==port) {
        deliver(&threads[i]);
        return;
    }
    /* Nobody is waiting: grow a factory on this port unless one of its workers can still get there. */
    for (U f=0;f<nfac;f++) {
        if (fac[f].port!=port) continue;
        U busy=0;
        for (U i=1;i<nth;i++) if (threads[i].home==f+1 && threads[i].state==RUNNING) busy++;
        if (!busy) spawn_worker(f);
        return;
    }
}
static void post(Packet p) { post_to(0,p); }
static void wait_port(U port,U output,U capacity,U count,U single,U timeout) {
    Thread *t=&threads[current];
    t->queue=port; t->output=output; t->capacity=capacity; t->count=count; t->single=single; t->deadline=0;
    if (ioc[port].used) { deliver(t); return; }
    if (timeout) {
        check(readable(timeout,8),"port timeout");
        int64_t due; memcpy(&due,PTR(timeout),8);
        if (!due) { if (!single) WORD(count)=0; t->cpu.r[0]=0x102; return; }
        uint64_t ns=due<0?(uint64_t)-due*100:0;
        t->deadline=mono_ns()+ns;
    }
    t->state=WAIT_PORT;
    t->cpu.r[0]=0;
}

static int pool_call(const char *n,U *a) {
    U sp=a[13];
    if (!strcmp(n,"NtCreateTimer") && !a[2]) {
        check(ntimers<64 && a[3]<=1 && writable(a[0],4),"timer arguments");
        timers[ntimers].type=a[3];
        WORD(a[0])=0x100+4*ntimers++;
    } else if (!strcmp(n,"NtSetTimerEx") && !(a[0]&3) && (a[0]-0x100)/4<ntimers) {
        // TimerSetCoalescableTimer: {DueTime, ApcRoutine, ApcContext, WakeContext, Period, Tolerable, PreviousState}
        check(a[1]==0 && a[3]==32 && readable(a[2],32),"timer information");
        Timer *t=&timers[(a[0]-0x100)/4];
        int64_t due; memcpy(&due,PTR(a[2]),8);
        U apc=WORD(a[2]+8),period=WORD(a[2]+20),prev=WORD(a[2]+28);
        check(!apc,"timer APC routines");
        if (prev) { check(writable(prev,1),"timer previous state"); *PTR(prev)=t->signaled; }
        timer_state(t,0);
        t->armed=1; t->signaled=0;
        t->deadline=timer_deadline(due,mono_ns(),system_time());
        t->period=(uint64_t)period*1000000ull;
    } else if (!strcmp(n,"NtCancelTimer") && !(a[0]&3) && (a[0]-0x100)/4<ntimers) {
        Timer *t=&timers[(a[0]-0x100)/4];
        if (a[1]) { check(writable(a[1],1),"timer state"); *PTR(a[1])=t->signaled; }
        t->armed=0;
    } else if (!strcmp(n,"NtCreateWaitCompletionPacket") && !a[2]) {
        if (!writable(a[0],4)) { a[0]=0xc0000005; return 1; }
        /* Idle packets remain reusable by their owner. Only a closed
           handle (~0u) is free for an independent association. */
        U j=0;
        while (j<nwait && waits[j].target!=~0u) j++;
        if (j>=sizeof waits/sizeof waits[0]) { a[0]=0xc000009a; return 1; }
        if (j==nwait) nwait++;
        waits[j]=(typeof(waits[0])){0};
        WORD(a[0])=0x200+4*j;
    } else if (!strcmp(n,"NtClose") && !(a[0]&3) && (a[0]-0x200)/4<nwait && !waits[(a[0]-0x200)/4].target) {
        U j=(a[0]-0x200)/4;
        waits[j].target=~0u;
        while (nwait && waits[nwait-1].target==~0u) nwait--;
    } else if (!strcmp(n,"NtCancelWaitCompletionPacket") && !(a[0]&3) && (a[0]-0x200)/4<nwait && !a[1]) {
        U j=(a[0]-0x200)/4;
        if (waits[j].target==~0u) { a[0]=0xc0000008; return 1; }
        if (!waits[j].target) { a[0]=0xc0000225; return 1; }
        waits[j].target=0;
    } else if (!strcmp(n,"NtCancelWaitCompletionPacket") && !(a[0]&3) && (a[0]-0x200)/4<nwait && a[1]) {
        U j=(a[0]-0x200)/4;
        if (waits[j].target==~0u) { a[0]=0xc0000008; return 1; }
        if (waits[j].target) waits[j].target=0; // still waiting: withdraw it
        else { // already signaled: take its packet back out of the port queue
            Ioc *q=&ioc[waits[j].port];
            Packet w=waits[j].packet;
            U k=0;
            while (k<q->used && memcmp(&q->queue[(q->head+k)%MAX_PACKETS],&w,sizeof w)) k++;
            if (k==q->used) { a[0]=0xc0000120; return 1; } // STATUS_CANCELLED: nothing to cancel
            for (;k+1<q->used;k++) q->queue[(q->head+k)%MAX_PACKETS]=q->queue[(q->head+k+1)%MAX_PACKETS];
            q->used--;
        }
    } else if (!strcmp(n,"NtAssociateWaitCompletionPacket") && port_index(a[1])>=0) {
        U i=(a[0]-0x200)/4;
        check(!(a[0]&3) && i<nwait && !waits[i].target && writable(sp,16),"associate packet");
        waits[i].target=a[2];
        waits[i].child_obj=child_wait_index(a[2]);
        waits[i].port=port_index(a[1]);
        waits[i].packet=(Packet){a[3],WORD(sp),WORD(sp+4),WORD(sp+8)};
        U signaled=WORD(sp+12);
        if (signaled) { check(writable(signaled,1),"wait state"); *PTR(signaled)=0; }
    } else if (!strcmp(n,"NtCreateWorkerFactory") && port_index(a[3])>=0) {
        check(nfac<MAX_PORTS && writable(a[0],4) && readable(sp,24),"worker factory arguments");
        check(WORD(sp)==~0u && !fetch(WORD(sp+4)&~1u),"worker start");
        Factory *f=&fac[nfac];
        f->start=WORD(sp+4); f->parameter=WORD(sp+8);
        f->max=WORD(sp+12)?WORD(sp+12):500;
        f->reserve=WORD(sp+16); f->commit=WORD(sp+20);
        f->port=port_index(a[3]);
        fprintf(stderr,"factory %u port %u start=%x max=%u stack=%x/%x\n",nfac,f->port,f->start,f->max,f->reserve,f->commit);
        WORD(a[0])=fac_handle(nfac++);
    } else if (!strcmp(n,"NtSetIoCompletion") && port_index(a[0])>=0) {
        check(readable(sp,4),"packet stack");
        post_to(port_index(a[0]),(Packet){a[1],a[2],a[3],WORD(sp)});
    } else if (!strcmp(n,"NtSetIoCompletionEx") && port_index(a[0])>=0) {
        check(readable(sp,8),"packet stack");
        post_to(port_index(a[0]),(Packet){a[2],a[3],WORD(sp),WORD(sp+4)});
    } else if (!strcmp(n,"NtRemoveIoCompletion") && port_index(a[0])>=0) {
        check(writable(a[1],4) && writable(a[2],4) && writable(a[3],8) && readable(sp,4),"remove completion");
        wait_port(port_index(a[0]),a[1],a[2],a[3],1,WORD(sp));
        return 1;
    } else if (!strcmp(n,"NtRemoveIoCompletionEx") && port_index(a[0])>=0) {
        check(a[2] && a[2]<=4096 && writable(a[1],16*a[2]) && writable(a[3],4) && readable(sp,8),"remove completions");
        wait_port(port_index(a[0]),a[1],a[2],a[3],0,WORD(sp));
        return 1;
    } else {
        int k=fac_index(a[0]);
        if (k<0) return 0;
        Factory *f=&fac[k];
        if (!strcmp(n,"NtSetInformationWorkerFactory")) {
            check((a[3]==4 || a[3]==8) && readable(a[2],a[3]),"factory setting");
            U value=WORD(a[2]);
            fprintf(stderr,"factory %d class=%u value=%x\n",k,a[1],value);
            if (a[1]==2 && a[3]==8) memcpy(&f->idle,PTR(a[2]),8);
            else if (a[1]==3) f->bindings+=value;
            else if (a[1]==4) {
                f->min=value;
                while (f->workers<value && f->workers<f->max && nth<MAX_THREADS) spawn_worker(k);
            } else if (a[1]==5 && value>=f->min) f->max=value;
            /* other classes are scheduling hints */
        } else if (!strcmp(n,"NtReleaseWorkerFactoryWorker")) {
            post_to(f->port,(Packet){0});
        } else if (!strcmp(n,"NtShutdownWorkerFactory")) {
            if (a[1] && writable(a[1],4)) WORD(a[1])=0;
            f->max=0;
        } else if (!strcmp(n,"NtWaitForWorkViaWorkerFactory")) {
            check(a[2] && a[2]<=4096 && writable(a[1],16*a[2]) && writable(a[3],4),"packet buffer");
            fprintf(stderr,"worker %u waiting for packets\n",current);
            wait_port(f->port,a[1],a[2],a[3],0,0);
            return 1;
        } else if (strcmp(n,"NtWorkerFactoryWorkerReady")) return 0;
    }
    a[0]=0;
    return 1;
}
