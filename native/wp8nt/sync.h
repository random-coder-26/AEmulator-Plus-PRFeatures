/* Dispatcher objects for the client processes (WinInit and its children): events, semaphores and
 * mutants in shared memory, so that a name means the same object in every process. Handles are per
 * process. A blocked thread is re-checked by the scheduler, which also sees signals from other
 * processes. The design follows WinDroid's kernel: state is shared and each process runs the kernel
 * code itself. Not supported: APCs, abandoned mutants and waits on non-SCM processes. */
#include "handle_flags.h"
static unsigned char sy_flags[1024][2];
#define SY_BASE 0x5000u
#define SY_HANDLES 1024
enum { SY_NOTIFY, SY_SYNC, SY_MUTANT, SY_SEMA };
static U sy_handles[SY_HANDLES]; /* object index + 1 */
static struct { U n,obj[64],all; uint64_t deadline; int timed; } sy_wait[MAX_THREADS];

static void sy_lock(void) { while (__atomic_exchange_n(&session->sy_lock,1,__ATOMIC_ACQUIRE)) usleep(50); }
static void sy_unlock(void) { __atomic_store_n(&session->sy_lock,0,__ATOMIC_RELEASE); }
static SyObject *sy_get(U h) {
    U i=(h-SY_BASE)/4;
    if ((h&3) || h<SY_BASE || i>=SY_HANDLES || !sy_handles[i]) return NULL;
    return &session->sy[sy_handles[i]-1];
}
static U sy_handle(U obj) {
    U i=0;
    while (i<SY_HANDLES && sy_handles[i]) i++;
    check(i<SY_HANDLES,"sync handle table");
    memset(sy_flags[i],0,2);
    sy_handles[i]=obj+1;
    return SY_BASE+4*i;
}
/* Upper-cased name; the three spellings of the BaseNamedObjects namespace become one. */
static int sy_name(U oa,char *out) {
    char raw[512];
    out[0]=0;
    if (!oa) return 1;
    if (!readable(oa,24)) return 0;
    if (!WORD(oa+8)) return 1;
    if (!guest_name(WORD(oa+8),raw)) return 1;
    char *p=raw;
    if (!strncasecmp(p,"\\BaseNamedObjects\\",18)) p+=18;
    if (!strncasecmp(p,"Global\\",7)) p+=7;
    /* The compositor publishes relative event and mutex names in its
       app container. CompClient opens the same objects by qualified name. */
    if (generic_pid>=APP_PID_BASE && !strncasecmp(p,"AppContainerNamedObjects\\S-1-15-2-",34)) {
        char *leaf=strrchr(p,'\\');
        if (leaf && (!strncasecmp(leaf+1,"Compositor{",11) ||
                     (generic_pid==APP_PID_BASE && !strncasecmp(leaf+1,"ScreenCap.Evt.",14))))
            p=leaf+1;
    }
    if (strlen(p)>=sizeof session->sy[0].name) return 0;
    for (U j=0;;j++) { out[j]=(p[j]>='a' && p[j]<='z')?p[j]-32:p[j]; if (!p[j]) break; }
    return 1;
}
/* Find a named object or make one. Returns a status; *obj is set on success. */
static U sy_object(const char *name,U type,int create,U openif,U *obj) {
    U free_slot=~0u,status=0;
    sy_lock();
    for (U j=0;j<SY_OBJECTS;j++) {
        SyObject *o=&session->sy[j];
        if (!o->refs) {
            if (free_slot==~0u) free_slot=j;
            if (!name[0]) break;
            continue;
        }
        if (name[0] && !strcmp(o->name,name)) {
            if (create && !openif) status=0xc0000035;
            else if ((o->type<=SY_SYNC)!=(type<=SY_SYNC) || (type>SY_SYNC && o->type!=type)) status=0xc0000024;
            else { o->refs++; *obj=j; status=create?0x40000000:0; }
            sy_unlock();
            return status;
        }
    }
    if (!create) status=0xc0000034;
    else {
        if (free_slot==~0u) { sy_unlock(); return 0xc000009a; }
        SyObject *o=&session->sy[free_slot];
        memset(o,0,sizeof *o);
        o->type=type; o->refs=1;
        strcpy(o->name,name);
        *obj=free_slot;
    }
    sy_unlock();
    return status;
}
static U sy_owner(U thread) { return WORD(TEB+32)<<8|(thread+1); }
/* Called with the lock held. */
static int sy_ready(SyObject *o,U thread) {
    return o->type==SY_MUTANT ? !o->owner || o->owner==sy_owner(thread) : o->count>0;
}
static void sy_take(SyObject *o,U thread) {
    if (o->type==SY_SYNC) o->count=0;
    else if (o->type==SY_SEMA) o->count--;
    else if (o->type==SY_MUTANT) { o->owner=sy_owner(thread); o->count++; }
}
static int sy_try(U thread,U *status) {
    U n=sy_wait[thread].n;
    int done=0;
    sy_lock();
    if (sy_wait[thread].all) {
        U j=0;
        while (j<n && sy_ready(&session->sy[sy_wait[thread].obj[j]],thread)) j++;
        if (j==n) {
            for (j=0;j<n;j++) sy_take(&session->sy[sy_wait[thread].obj[j]],thread);
            *status=0; done=1;
        }
    } else for (U j=0;j<n;j++) {
        SyObject *o=&session->sy[sy_wait[thread].obj[j]];
        if (!sy_ready(o,thread)) continue;
        sy_take(o,thread);
        *status=j; done=1;
        break;
    }
    sy_unlock();
    return done;
}
/* Process waits use a manual-reset dispatcher object for the lifetime
 * of this SCM slot. Duplicates share it, even after closing the original. */
static U service_exit_object(U pid) {
    U obj;
    check(pid>=SVCHOST_PID && pid<SVCHOST_END && !sy_object("",SY_NOTIFY,1,0,&obj),"service process event");
    session->service_exit[(pid-SVCHOST_PID)/8]=obj+1;
    return obj+1;
}
static void timer_state(Timer *t,int signal) {
    if (t->dispatcher) session->sy[t->dispatcher-1].count=signal;
}
static U thread_exit_event[MAX_THREADS];
static U app_exit_object(U pid) {
    U obj;
    check(!sy_object("",SY_NOTIFY,1,0,&obj),"app process event");
    return session->app_exit[(pid-APP_PID_BASE)/8]=obj+1;
}
static SyObject *al_wait_object(U h);
static SyObject *wait_object(U h) {
    if (h>=0x9000 && h<0xa000 && !(h&3)) return al_wait_object(h);
    U tid=(h-0x3000u)/4;
    if (h==~1u || (!(h&3) && tid<nth && threads[tid].open)) {
        if (h==~1u) tid=current;
        if (!thread_exit_event[tid]) {
            U obj;
            if (sy_object("",SY_NOTIFY,1,0,&obj)) return NULL;
            thread_exit_event[tid]=obj+1;
        }
        SyObject *event=session->sy+thread_exit_event[tid]-1;
        if (threads[tid].state==FINISHED) event->count=1;
        return event;
    }
    if (!(h&3) && (h-0x100u)/4<ntimers) {
        Timer *t=timers+(h-0x100u)/4;
        if (!t->dispatcher) {
            U obj;
            if (sy_object("",t->type?SY_SYNC:SY_NOTIFY,1,0,&obj)) return NULL;
            t->dispatcher=obj+1; timer_state(t,t->signaled);
        }
        return session->sy+t->dispatcher-1;
    }
    if (generic && h>=APP_HANDLE_BASE && h<APP_THREAD_BASE && !((h-APP_HANDLE_BASE)&7)) {
        U index=session->app_exit[(h-APP_HANDLE_BASE)/8];
        if (index) return session->sy+index-1;
    }
    if (generic && known_service_pid(h-0x7f00)) {
        U index=session->service_exit[(h-0x7f00-SVCHOST_PID)/8];
        if (index) return session->sy+index-1;
    }
    SyObject *o=sy_get(h);
    if (o || !generic || generic_pid!=52) return o;
    ProcessRef *r=process_ref(h);
    U slot=r?r->slot_plus_one-1:(h-0x800u)/16;
    if (slot>=NCHILDREN || (!r && ((h&15) || !children[slot].process))) return NULL;
    Child *c=children+slot;
    if (!c->exit_object) {
        U obj;
        if (sy_object("",SY_NOTIFY,1,0,&obj)) return NULL;
        c->exit_object=obj+1;
        if (c->resumed && !c->host) session->sy[obj].count=1;
    }
    return &session->sy[c->exit_object-1];
}
static U child_wait_index(U h) {
    if (!generic || generic_pid!=52 || h<0x800 || sy_get(h)) return 0;
    SyObject *o=wait_object(h);
    return o?(U)(o-session->sy)+1:0;
}
/* Wake satisfied or timed out waiters and deliver completion packets for signaled objects. */
static void sync_poll(void) {
    poll_children();
    for (U j=0;j<nth;j++) if (thread_exit_event[j] && threads[j].state==FINISHED)
        session->sy[thread_exit_event[j]-1].count=1;
    for (U j=0;j<nth;j++) {
        if (threads[j].state!=WAIT_SYNC) continue;
        U status;
        if (!sy_try(j,&status)) {
            if (!sy_wait[j].timed || mono_ns()<sy_wait[j].deadline) continue;
            status=sy_wait[j].n?0x102:0; // delays succeed on expiry
        }
        threads[j].state=RUNNING;
        threads[j].cpu.r[0]=status;
    }
    for (U j=0;j<nwait;j++) {
        if (!waits[j].target || waits[j].target==~0u) continue;
        SyObject *o=waits[j].child_obj?&session->sy[waits[j].child_obj-1]:wait_object(waits[j].target);
        if (!o) continue;
        sy_lock();
        int ready=sy_ready(o,current);
        if (ready) sy_take(o,current);
        sy_unlock();
        if (ready) { Packet p=waits[j].packet; waits[j].target=0; post_to(waits[j].port,p); }
    }
}
static void sy_signal(U h) { // used by pipe completion
    SyObject *o=sy_get(h);
    if (o) { sy_lock(); o->count=1; sy_unlock(); }
}
static uint64_t sy_deadline(int64_t due) {
    uint64_t now=mono_ns(),wall=system_time();
    uint64_t ticks=due<0?0-(uint64_t)due:((uint64_t)due>wall?(uint64_t)due-wall:0);
    return ticks>(UINT64_MAX-now)/100?UINT64_MAX:now+ticks*100;
}
static void sy_start_wait(U n,const U *objs,U all,U timeout,U *a) {
    U t=current,status;
    sy_wait[t].n=n; sy_wait[t].all=all; sy_wait[t].timed=0;
    memcpy(sy_wait[t].obj,objs,n*sizeof *objs);
    if (sy_try(t,&status)) { a[0]=status; return; }
    if (timeout) {
        check(readable(timeout,8),"wait timeout");
        int64_t due;
        memcpy(&due,PTR(timeout),8);
        if (!due && getenv("WP8_WAITS")) fprintf(stderr,"P%u poll timeout %08x\n",WORD(TEB+32),timeout);
        if (!due) { a[0]=0x102; return; }
        if (getenv("WP8_WAITS")) fprintf(stderr,"P%u wait %s due %lld\n",WORD(TEB+32),session->sy[objs[0]].name,(long long)due);
        sy_wait[t].timed=1; sy_wait[t].deadline=sy_deadline(due);
    }
    if (!timeout && !t && getenv("WP8_STATUS"))
        fprintf(stderr,"P%u main wait objects=%u first=%s\n",WORD(TEB+32),n,session->sy[objs[0]].name);
    threads[t].state=WAIT_SYNC;
    a[0]=0;
}
static int sync_call(const char *n,U *a) {
    if (!wininit) return 0;
    U sp=a[13],type;
    char name[sizeof session->sy[0].name];
    SyObject *o;
    if (!strcmp(n,"NtDuplicateObject") && (a[0]==~0u || a[0]==0x7f00+WORD(TEB+32)) &&
        a[2]==~0u && (o=sy_get(a[1]))) {
        if (!writable(a[3],4) || !readable(sp,12)) { a[0]=0xc0000005; return 1; }
        U flags=WORD(sp+8);
        if (flags&~7u) { a[0]=0xc000000d; return 1; }
        U h=sy_handle(o-session->sy);
        if (flags&1) sy_handles[(a[1]-SY_BASE)/4]=0;
        else { sy_lock(); o->refs++; sy_unlock(); }
        WORD(a[3])=h; a[0]=0; return 1;
    }
    int create=!strncmp(n,"NtCreate",8),open=!strncmp(n,"NtOpen",6);
    if ((create || open) && (!strcmp(n+(create?8:6),"Event") || !strcmp(n+(create?8:6),"Semaphore") || !strcmp(n+(create?8:6),"Mutant"))) {
        const char *kind=n+(create?8:6);
        type=*kind=='M'?SY_MUTANT:*kind=='S'?SY_SEMA:create && a[3]==1?SY_SYNC:SY_NOTIFY;
        if (!writable(a[0],4) || !sy_name(a[2],name)) { a[0]=0xc000000d; return 1; }
        U openif=a[2] && (WORD(a[2]+12)&0x80),obj;
        U status=sy_object(name,type,create,openif,&obj);
        if (status&0x80000000) { a[0]=status; return 1; }
        if (create && !status) {
            sy_lock();
            o=&session->sy[obj];
            if (type==SY_SEMA) { check(readable(sp,4),"semaphore maximum"); o->count=a[3]; o->max=WORD(sp); }
            else if (type==SY_MUTANT) { if (a[3]&0xff) { o->owner=sy_owner(current); o->count=1; } }
            else { check(readable(sp,4),"event state"); o->count=WORD(sp)&0xff?1:0; }
            sy_unlock();
        }
        WORD(a[0])=sy_handle(obj);
        a[0]=status;
        return 1;
    }
    if (!strcmp(n,"NtDelayExecution") && (a[0]&255)<=1) {
        if (!readable(a[1],8)) { a[0]=0xc0000005; return 1; }
        int64_t due;
        memcpy(&due,PTR(a[1]),8);
        if (a[0]&1) fprintf(stderr,"P%u T%u alertable delay %lld\n",WORD(TEB+32),current,(long long)due);
        sy_wait[current]=(typeof(sy_wait[0])){.timed=1,.deadline=sy_deadline(due)};
        threads[current].state=WAIT_SYNC;
        a[0]=0; return 1;
    }
    if (!a[0] && (!strcmp(n,"NtWaitForSingleObject") || !strcmp(n,"NtSetEvent") ||
                  !strcmp(n,"NtResetEvent") || !strcmp(n,"NtClearEvent"))) {
        a[0]=0xc0000008; return 1;
    }
    if (!strcmp(n,"NtWaitForSingleObject") && (o=wait_object(a[0]))) {
        U obj=o-session->sy;
        sy_start_wait(1,&obj,0,a[2],a);
        return 1;
    }
    if (!strcmp(n,"NtWaitForMultipleObjects") && a[0] && a[0]<=64 && readable(a[1],4*a[0]) && wait_object(WORD(a[1]))) {
        U objs[64];
        for (U j=0;j<a[0];j++) {
            if (!(o=wait_object(WORD(a[1]+4*j)))) { a[0]=0xc0000008; return 1; }
            objs[j]=o-session->sy;
        }
        check(readable(sp,4),"wait arguments");
        sy_start_wait(a[0],objs,a[2]==0,WORD(sp),a);
        return 1;
    }
    if (!(o=sy_get(a[0]))) return 0;
    unsigned char *hf=sy_flags[(a[0]-SY_BASE)/4];
    if (handle_flags_call(n,a,hf)) return 1;
    if (hf[1] && !strcmp(n,"NtClose")) { a[0]=0xc0000235; return 1; }
    U status=0;
    if (!strcmp(n,"NtQueryObject") && a[1]==2 && readable(sp,4)) {
        // ARM32 OBJECT_TYPE_INFORMATION followed by the UTF-16 type name.
        const char *kind=o->type==SY_MUTANT?"Mutant":o->type==SY_SEMA?"Semaphore":"Event";
        U len=2*strlen(kind),fixed=96,need=fixed+((len+5)&~3u),ret=WORD(sp);
        if (ret && !writable(ret,4)) { a[0]=0xc0000005; return 1; }
        if (ret) WORD(ret)=need;
        if (a[3]<need) { a[0]=0xc0000004; return 1; }
        if (!writable(a[2],need)) { a[0]=0xc0000005; return 1; }
        memset(PTR(a[2]),0,need);
        WORD(a[2])=len|((len+2)<<16); WORD(a[2]+4)=a[2]+fixed;
        for (U j=0;kind[j];j++) PTR(a[2]+fixed)[2*j]=kind[j];
    } else if (!strcmp(n,"NtQueryEvent")) {
        if (o->type>SY_SYNC) status=0xc0000024;
        else if (a[1]) status=0xc0000003;
        else if (a[3]!=8) status=0xc0000004;
        else if (!writable(a[2],8) || !readable(sp,4) || (WORD(sp) && !writable(WORD(sp),4))) status=0xc0000005;
        else {
            U ret=WORD(sp);
            sy_lock();
            WORD(a[2])=o->type; WORD(a[2]+4)=o->count;
            sy_unlock();
            if (ret) WORD(ret)=8;
        }
    } else if (!strcmp(n,"NtClose")) {
        sy_lock();
        if (o->refs>1 || !o->name[0] || o->type==SY_MUTANT) o->refs--; // named objects live until the boot ends once unreferenced is 1
        sy_unlock();
        sy_handles[(a[0]-SY_BASE)/4]=0;
    } else if (!strcmp(n,"NtSetEvent") || !strcmp(n,"NtResetEvent") || !strcmp(n,"NtClearEvent")) {
        if (o->type>SY_SYNC) status=0xc0000024;
        else {
            U previous;
            sy_lock(); previous=o->count; o->count=n[2]=='S'; sy_unlock();
            if (n[2]=='S' && o->name[0]) boot_signal(WORD(TEB+32),o->name);
            if (n[2]=='S' && o->name[0] && getenv("WP8_STATUS"))
                fprintf(stderr,"P%u T%u signaled %s\n",WORD(TEB+32),current,o->name);
            if (n[2]!='C' && a[1] && writable(a[1],4)) WORD(a[1])=previous;
        }
    } else if (!strcmp(n,"NtReleaseSemaphore") && o->type==SY_SEMA) {
        sy_lock();
        U previous=o->count;
        if (!a[1] || a[1]>o->max-previous) status=0xc0000047;
        else o->count+=a[1];
        sy_unlock();
        if (!status && a[2] && writable(a[2],4)) WORD(a[2])=previous;
    } else if (!strcmp(n,"NtReleaseMutant") && o->type==SY_MUTANT) {
        sy_lock();
        if (o->owner!=sy_owner(current)) status=0xc0000046;
        else if (!--o->count) o->owner=0;
        sy_unlock();
    } else return 0;
    a[0]=status;
    return 1;
}
/* Events the kernel itself creates before any process asks for them. */
static void sy_boot_objects(void) {
    U obj;
    sy_object("\\SECURITY\\LSA_AUTHENTICATION_INITIALIZED",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\LOWMEMORYCONDITION",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\HIGHMEMORYCONDITION",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\LOWCOMMITCONDITION",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\HIGHCOMMITCONDITION",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\MAXIMUMCOMMITCONDITION",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\LOWNONPAGEDPOOLCONDITION",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\HIGHNONPAGEDPOOLCONDITION",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\LOWPAGEDPOOLCONDITION",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\HIGHPAGEDPOOLCONDITION",SY_NOTIFY,1,0,&obj);
    sy_object("\\KERNELOBJECTS\\MEMORYERRORS",SY_NOTIFY,1,0,&obj);
}
