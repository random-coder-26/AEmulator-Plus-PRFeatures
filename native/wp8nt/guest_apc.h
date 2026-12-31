/* Per-thread guest callbacks. Only local guest handles are accepted.
 * The firmware dispatcher executes the callback and calls NtContinue. */
typedef struct { U fn,context,arg1,arg2; } UserApc;
typedef struct { UserApc entries[16]; U first,count,alertable,frame,alert; } ApcQueue;
static ApcQueue apcs[MAX_THREADS];
static int apc_call(const char *n,U *a) {
    if (!strcmp(n,"NtAlertThread")) {
        U t=a[0]==~1u?current:(a[0]-0x3000u)/4;
        if (t>=nth || (a[0]!=~1u && ((a[0]&3) || !threads[t].open))) { a[0]=0xc0000008; return 1; }
        apcs[t].alert=1; a[0]=0; return 1;
    }
    if (!strcmp(n,"NtTestAlert") && apcs[current].alert) {
        apcs[current].alert=0; a[0]=0x101; return 1;
    }
    if ((!strcmp(n,"NtDelayExecution") && (a[0]&255)==1 && readable(a[1],8)) ||
        (!strcmp(n,"NtWaitForSingleObject") && a[0]==~1u && (a[1]&255)==1)) {
        if (apcs[current].alert) { apcs[current].alert=0; a[0]=0x101; return 1; }
        apcs[current].alertable=1;
    }
    if (strcmp(n,"NtQueueApcThread")) return 0;
    U t=a[0]==~1u?current:(a[0]-0x3000u)/4;
    if (t>=nth || (a[0]!=~1u && ((a[0]&3) || !threads[t].open))) { a[0]=0xc0000008; return 1; }
    if (threads[t].state==FINISHED) { a[0]=0xc000004b; return 1; }
    if (!readable(a[13],4) || !(a[1]&1) || fetch(a[1]&~1u)) { a[0]=0xc000000d; return 1; }
    ApcQueue *q=apcs+t;
    if (q->count==16) { a[0]=0xc000009a; return 1; }
    q->entries[(q->first+q->count)%16]=(UserApc){a[1],a[2],a[3],WORD(a[13])};
    q->count++;
    a[0]=0; return 1;
}
static void apc_poll(void) {
    for (U t=0;t<nth;t++) {
        ApcQueue *q=apcs+t;
        if (!q->alertable) continue;
        if (threads[t].state!=WAIT_SYNC) { q->alertable=0; continue; }
        if (q->alert) {
            threads[t].cpu.r[0]=0x101; threads[t].state=RUNNING;
            q->alert=q->alertable=0; continue;
        }
        if (!q->count || q->frame) continue;
        A32State *cpu=&threads[t].cpu;
        U *r=cpu->r,sp=(r[13]-0x1c0)&~7u,ctx=sp+16;
        U low=t?threads[t].stack:STACK;
        U high=t?low+threads[t].stack_size:TOP;
        q->alertable=0;
        threads[t].state=RUNNING;
        if (sp<low || sp>high-0x1c0 || !writable(sp,0x1c0)) { r[0]=0xc00000fd; continue; }
        memset(PTR(sp),0,0x1c0);
        memcpy(PTR(sp),&q->entries[q->first],16);
        q->first=(q->first+1)%16; q->count--; q->frame=ctx;
        WORD(ctx)=0x200007;
        memcpy(PTR(ctx+4),r,64);
        WORD(ctx+4)=0xc0; // STATUS_USER_APC on resuming NtDelayExecution
        WORD(ctx+68)=cpu->nzcv|0x30|((cpu->itstate&3)<<25)|((cpu->itstate&0xfc)<<8);
        WORD(ctx+72)=a32_get_fpscr(cpu);
        memcpy(PTR(ctx+80),cpu->d,sizeof cpu->d);
        r[13]=sp; r[15]=lookup("KiUserApcDispatcher")&~1u;
        cpu->thumb=1; cpu->itstate=0;
        fprintf(stderr,"P%u T%u guest APC dispatched\n",WORD(TEB+32),t);
    }
}
static void apc_restore(U ctx,A32State *cpu) {
    if (!ctx || apcs[current].frame!=ctx || !readable(ctx,0x1b0)) return;
    a32_set_fpscr(cpu,WORD(ctx+72));
    memcpy(cpu->d,PTR(ctx+80),sizeof cpu->d);
    apcs[current].frame=0;
    fprintf(stderr,"P%u T%u guest APC resumed status=%08x\n",WORD(TEB+32),current,WORD(ctx+4));
}
