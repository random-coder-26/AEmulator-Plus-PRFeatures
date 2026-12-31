/* A subscriber retains its last observed change stamp. The shared guest
 * state lives in the session. Guest thread and output pointers stay local. */
typedef struct { struct GuestState *state; U seen,mask; } StateWatch;
static StateWatch watches[256];
static U watch_count,watch_thread,watch_buffer,watch_capacity;
static int watch_next(U out,U cap,U *status) {
    int pending=0;
    reg_lock();
    for (U i=0;i<256;i++) {
        StateWatch *w=&watches[i];
        struct GuestState *s=w->state;
        if (!s || !(w->mask&1) || w->seen==s->stamp) continue;
        pending=1;
        if (!out) break;
        if (s->len>sizeof s->data || cap<64+s->len) { *status=0xc0000023; break; }
        if (!writable(out,64+s->len)) { *status=0xc0000005; break; }
        memset(PTR(out),0,64);
        WORD(out)=1;
        memcpy(PTR(out+8),&s->name,8);
        WORD(out+16)=s->stamp;
        WORD(out+36)=s->len; WORD(out+40)=1; WORD(out+60)=56;
        if (s->len) memcpy(PTR(out+64),s->data,s->len);
        fprintf(stderr,"P%u WNF %s delivered stamp=%u size=%u id=%016llx\n",WORD(TEB+32),((s->name^0x41c64e6da3bc0074ULL)&0x7ff)==0x31?"temporary":"system",s->stamp,s->len,(unsigned long long)s->name);
        w->seen=s->stamp;
        *status=0;
        break;
    }
    reg_unlock();
    return pending;
}
static void state_poll(void) {
    if (!watch_count) return;
    U status=0;
    if (!watch_thread) {
        if (nth<MAX_THREADS && watch_next(0,0,&status))
            watch_thread=spawn_thread(lookup("RtlpWnfNotificationThread"),0x1400,0x40000,0x8000,0);
        return;
    }
    Thread *t=threads+watch_thread;
    if (t->state==FINISHED) { watch_thread=watch_buffer=0; return; }
    if (t->state==WAIT_WNF && watch_buffer && watch_next(watch_buffer,watch_capacity,&status)) {
        watch_buffer=0;
        t->cpu.r[0]=status;
        t->state=RUNNING;
    }
}
static int state_watch_call(const char *n,U *a) {
    if (watch_thread && current==watch_thread && !strcmp(n,"NtWaitForWnfNotifications")) {
        U status=0;
        if (a[1]<64 || !writable(a[0],64)) status=0xc000000d;
        else if (!watch_next(a[0],a[1],&status)) {
            watch_buffer=a[0]; watch_capacity=a[1];
            threads[current].state=WAIT_WNF;
        }
        a[0]=status; return 1;
    }
    int subscribe=!strcmp(n,"NtSubscribeWnfStateChange");
    if ((!subscribe && strcmp(n,"NtUnsubscribeWnfStateChange")) || !readable(a[0],8)) return 0;
    uint64_t id=u64(PTR(a[0]));
    U kind=(id^0x41c64e6da3bc0074ULL)&0x7ff;
    int system_name=kind==1 || kind==0x401;
    if (kind!=0x31 && !system_name) return 0;
    if (id==0x07851e3fa3bc0875ULL) return 0;
    // Task Scheduler's registered callbacks can overlap RPC teardown.
    // Keep this path opt-in until shutdown is stable under that workload.
    if (system_name && !getenv("WP8_SYSTEM_WNF") && !session->launch_ui) return 0;
    U limit=0;
    if (system_name && subscribe) {
        U status=system_watch_access(id,&limit);
        if (status) {
            if (session->launch_ui && status==0xc0000034) return 0;
            fprintf(stderr,"P%u WNF system access status=%08x\n",WORD(TEB+32),status);
            a[0]=status; return 1;
        }
    }
    reg_lock();
    struct GuestState *state=NULL;
    for (U i=0;i<sizeof session->states/sizeof session->states[0];i++)
        if (session->states[i].name==id) { state=session->states+i; break; }
    if (!state && system_name && subscribe) {
        for (U i=0;i<sizeof session->states/sizeof session->states[0];i++)
            if (!session->states[i].name) {
                state=session->states+i; state->limit=limit; state->name=id; break;
            }
    }
    U slot=256;
    if (state) for (U i=0;i<256;i++) {
        if (watches[i].state==state) { slot=i; break; }
        if (!watches[i].state && slot==256) slot=i;
    }
    U status=0;
    if (!state) status=0xc0000034;
    else if (slot==256) status=0xc000009a;
    else if (subscribe) {
        if (!watches[slot].state) watch_count++;
        watches[slot]=(StateWatch){state,a[1],a[2]};
    } else if (watches[slot].state) {
        watches[slot]=(StateWatch){0}; watch_count--;
    } else status=0xc0000034;
    reg_unlock();
    fprintf(stderr,"P%u WNF %s %s mask=%x active=%u status=%08x id=%016llx\n",WORD(TEB+32),system_name?"system":"temporary",
            subscribe?"subscribe":"unsubscribe",subscribe?a[2]:0,watch_count,status,(unsigned long long)id);
    a[0]=status; return 1;
}
