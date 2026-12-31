/* Bounded ALPC views. A transfer snapshots the sender's bytes into the
 * port datagram. No host pointer or file descriptor is supplied by a guest. */
#define AV_MAX 16
#define AV_LIMIT 65536u
#define AV_BASE 0x29000000u
#define AV_ID 0x15800u
typedef struct { U port,cap,len,received; } PortView;
static PortView av[AV_MAX];
static int av_access(U addr,U len) {
    U i=(addr-AV_BASE)/AV_LIMIT;
    return i<AV_MAX && len && len<=av[i].len && (addr%AV_LIMIT)<=av[i].len-len;
}
static void av_drop(U i) {
    if (av[i].cap) munmap(PTR(AV_BASE+i*AV_LIMIT),av[i].cap);
    av[i]=(PortView){0};
}
static void av_close(U port) {
    for (U i=0;i<AV_MAX;i++) if (av[i].port==port) av_drop(i);
}
static U av_alloc(U port,U len) {
    if (!port || !len || len>AV_LIMIT) return AV_MAX;
    U cap=(len+4095)&~4095u;
    for (U i=0;i<AV_MAX;i++) if (!av[i].cap) {
        B *p=PTR(AV_BASE+i*AV_LIMIT);
        void *q=mmap(p,cap,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if (q==MAP_FAILED) return AV_MAX;
        if (q!=p) { munmap(q,cap); continue; }
        av[i]=(PortView){.port=port,.cap=cap};
        return i;
    }
    return AV_MAX;
}
static U av_op(const char *n,U *a) {
    U p=a[0],arg=a[2],sp=a[13];
    if (!strcmp(n,"NtAlpcCreatePortSection")) {
        if ((a[1]&~0x40000u) || arg || !a[3] || a[3]>AV_LIMIT) return 0xc000000d;
        if (!readable(sp,8) || !writable(WORD(sp),4) || !writable(WORD(sp+4),4)) return 0xc0000005;
        U i=av_alloc(p,a[3]);
        if (i==AV_MAX) return 0xc000009a;
        WORD(WORD(sp))=AV_ID+i*4;
        WORD(WORD(sp+4))=av[i].cap;
        return 0;
    }
    if (a[1]) return 0xc000000d;
    if (!strcmp(n,"NtAlpcCreateSectionView")) {
        if (!writable(arg,16)) return 0xc0000005;
        U h=WORD(arg+4),i=(h-AV_ID)/4,len=WORD(arg+12);
        if ((h&3) || i>=AV_MAX || av[i].port!=p || av[i].received) return 0xc0000008;
        if (av[i].len || len>av[i].cap) return 0xc000000d;
        av[i].len=len?len:av[i].cap;
        WORD(arg+8)=AV_BASE+i*AV_LIMIT; WORD(arg+12)=av[i].len;
        return 0;
    }
    if (!strcmp(n,"NtAlpcDeleteSectionView")) {
        U i=(arg-AV_BASE)/AV_LIMIT;
        if (i>=AV_MAX || arg%AV_LIMIT || !av[i].len || av[i].port!=p) return 0xc000000d;
        if (av[i].received) av_drop(i); else av[i].len=0;
        return 0;
    }
    U i=(arg-AV_ID)/4;
    if ((arg&3) || i>=AV_MAX || av[i].port!=p || av[i].received) return 0xc0000008;
    av_drop(i);
    return 0;
}
static U av_offset(U alloc) { return 8+((alloc&0x80000000u)?12:0); }
static U av_receive(U port,U attrs,const B *data,U len) {
    if (!attrs || !writable(attrs,8) || !readable(attrs,8) || !(WORD(attrs)&0x40000000u)) return 0xc0000023;
    U at=attrs+av_offset(WORD(attrs));
    if (!writable(at,16)) return 0xc0000005;
    U i=av_alloc(port,len);
    if (i>=AV_MAX) return 0xc000009a;
    U base=AV_BASE+i*AV_LIMIT;
    av[i].received=1; av[i].len=len;
    memcpy(PTR(base),data,len);
    WORD(at)=WORD(at+4)=0; WORD(at+8)=base; WORD(at+12)=len;
    return 0;
}
