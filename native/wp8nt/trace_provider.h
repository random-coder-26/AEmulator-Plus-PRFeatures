/* Process-local guest ETW registration. No host logging sessions are attached.
 * ARM NT 6.2 returns a handle at +24 and enable records at +40. */
static int trace_provider_call(const char *n,U *a) {
    enum { BASE=0xe800, COUNT=256 };
    static struct { U used; B guid[16]; } providers[COUNT];
    U i=(a[0]-BASE)/4;
    if (!strcmp(n,"NtClose") && i<COUNT && !(a[0]&3)) {
        a[0]=providers[i].used?0:0xc0000008;
        providers[i].used=0;
        return 1;
    }
    if (strcmp(n,"NtTraceControl") || a[0]!=15) return 0;
    U sp=a[13],in=a[1],out=a[3];
    if (!readable(sp,8) || !readable(in,160)) { a[0]=0xc0000005; return 1; }
    U ret=WORD(sp+4);
    if (a[2]!=160 || WORD(sp)<160) { a[0]=0xc0000004; return 1; }
    if (!writable(out,160) || (ret && !writable(ret,4))) { a[0]=0xc0000005; return 1; }
    for (i=0;i<COUNT && providers[i].used;i++);
    if (i==COUNT) { a[0]=0xc000009a; return 1; }
    memcpy(providers[i].guid,PTR(in),16);
    providers[i].used=1;
    memmove(PTR(out),PTR(in),40);
    WORD(out+24)=BASE+4*i;
    memset(PTR(out+40),0,120);
    if (ret) WORD(ret)=160;
    a[0]=0;
    return 1;
}
