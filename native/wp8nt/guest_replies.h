/* Guest LSA reply buffers only. No process handles or addresses are
 * passed to Android. Each guest sees only its own four reply slots. */
#define REPLY_BASE 0x28000000u
static struct GuestReplyPool *my_replies;
static int reply_range(struct GuestReplyPool *pool,U p,U len) {
    U slot=(p-REPLY_BASE)>>16;
    if (!pool || slot>=4 || !len) return 0;
    U cap=__atomic_load_n(&pool->sizes[slot],__ATOMIC_ACQUIRE);
    return cap<=65536 && len<=cap && (p&65535)<=cap-len;
}
static int reply_access(U addr,U len) { return reply_range(my_replies,addr,len); }
static struct GuestReplyPool *reply_pool_for(U pid) {
#ifdef SERVICE_CAPACITY
    if (pid==52) return &session->replies[SERVICE_CAPACITY];
#endif
    if (known_service_pid(pid)) return &session->replies[(pid-SVCHOST_PID)/8];
    return NULL;
}
static void map_replies(void) {
    if (!generic || !(my_replies=reply_pool_for(generic_pid))) return;
    off_t offset=(B*)my_replies->data-(B*)session;
    check(mmap(PTR(REPLY_BASE),sizeof my_replies->data,PROT_READ|PROT_WRITE,MAP_SHARED,
               session_fd,offset)==PTR(REPLY_BASE),"guest replies");
}
static int reply_call(const char *n,U *a) {
    U pid=a[0]-0x7f00,sp=a[13];
    struct GuestReplyPool *rpool=generic_pid==60?reply_pool_for(pid):NULL;
    int remote=rpool!=NULL;
    struct GuestReplyPool *pool=remote?rpool:my_replies;
    if (!pool) return 0;
    if (remote && !strcmp(n,"NtAllocateVirtualMemory") && !a[2] && readable(sp,8) &&
        writable(a[1],4) && writable(a[3],4) && !WORD(a[1])) {
        U len=WORD(a[3]),flags=WORD(sp);
        fprintf(stderr,"LSA guest reply P%u size=%x flags=%x prot=%x\n",pid,len,flags,WORD(sp+4));
        if ((flags!=0x1000 && flags!=0x3000) || WORD(sp+4)!=4) return 0;
        if (!len || len>65536) { a[0]=0xc0000017; return 1; }
        len=(len+4095)&~4095u;
        for (U i=0;i<4;i++) {
            U empty=0;
            if (!__atomic_compare_exchange_n(pool->sizes+i,&empty,~0u,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) continue;
            memset(pool->data[i],0,len);
            __atomic_store_n(pool->sizes+i,len,__ATOMIC_RELEASE);
            WORD(a[1])=REPLY_BASE+i*65536; WORD(a[3])=len; a[0]=0; return 1;
        }
        a[0]=0xc0000017; return 1;
    }
    if (remote && !strcmp(n,"NtWriteVirtualMemory") && reply_range(pool,a[1],a[3]) && readable(sp,4)) {
        U ret=WORD(sp);
        if (!readable(a[2],a[3]) || (ret && !writable(ret,4))) { a[0]=0xc0000005; return 1; }
        memcpy((B*)pool->data+(a[1]-REPLY_BASE),PTR(a[2]),a[3]);
        if (ret) WORD(ret)=a[3];
        fprintf(stderr,"LSA delivered %u guest bytes to P%u\n",a[3],pid);
        a[0]=0; return 1;
    }
    if ((remote || a[0]==~0u) && !strcmp(n,"NtFreeVirtualMemory") && a[3]==0x8000 &&
        writable(a[1],4) && writable(a[2],4) && !(WORD(a[1])&65535) && reply_range(pool,WORD(a[1]),1)) {
        U i=(WORD(a[1])-REPLY_BASE)>>16;
        WORD(a[2])=__atomic_exchange_n(pool->sizes+i,0,__ATOMIC_ACQ_REL);
        a[0]=0; return 1;
    }
    return 0;
}
