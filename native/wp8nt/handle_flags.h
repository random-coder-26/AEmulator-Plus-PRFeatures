/* ObjectHandleFlagInformation is per handle, never shared across processes. */
static int handle_flags_call(const char *n,U *a,unsigned char flags[2]) {
    if (a[1]==4 && (!strcmp(n,"NtQueryObject") || !strcmp(n,"NtSetInformationObject"))) {
        if (a[3]!=2) { a[0]=0xc0000004; return 1; }
        if (!strcmp(n,"NtQueryObject")) {
            U sp=a[13];
            if (!writable(a[2],2) || !readable(sp,4) || (WORD(sp) && !writable(WORD(sp),4))) {
                a[0]=0xc0000005; return 1;
            }
            memcpy(PTR(a[2]),flags,2);
            if (WORD(sp)) WORD(WORD(sp))=2;
        } else {
            if (!readable(a[2],2)) { a[0]=0xc0000005; return 1; }
            for (U j=0;j<2;j++) flags[j]=!!PTR(a[2])[j];
        }
        a[0]=0; return 1;
    }
    return 0;
}
