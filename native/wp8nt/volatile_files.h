/* Private to a guest process, discarded at exit. No host path translation.
 * A single open per file is supported, with synchronous sequential I/O. */
static int volatile_file_call(const char *n,U *a) {
    static const char *paths[]={
        "\\??\\C:\\Data\\OMADMDynCredsProv.done",
        "\\??\\C:\\Windows\\debug\\PASSWD.LOG",
        "\\??\\C:\\Data\\SystemData\\NonETWLogs\\FveEnableSvc.log",
        "\\??\\C:\\Windows\\ServiceProfiles\\LocalService\\AppData\\Local\\PowerNotif\\batteryRecords.dat",
        "\\??\\C:\\Data\\Users\\Svc2782\\AppData\\Local\\PowerNotif\\batteryRecords.dat"
    };
    enum { FILE_COUNT=sizeof paths/sizeof paths[0] };
    static struct { U exists,access,pos,size; B data[65536]; } files[FILE_COUNT];
    enum { BASE=0x15400 };
    U sp=a[13],io=0,count=0,status=0;
    if (!strcmp(n,"NtCreateFile") && readable(a[2],24) && !WORD(a[2]+4)) {
        char path[512];
        if (!guest_name(WORD(a[2]+8),path)) return 0;
        U i=0;
        while (i<FILE_COUNT && strcasecmp(path,paths[i])) i++;
        if (i==FILE_COUNT || !readable(sp,28) || WORD(sp+16)!=0x20060 || WORD(sp+24)) return 0;
        U disp=WORD(sp+12);
        io=a[3];
        if (!writable(io,8) || !writable(a[0],4)) { a[0]=0xc0000005; return 1; }
        typeof(files[0]) *f=&files[i];
        if (disp!=1 && disp!=2 && disp!=3 && disp!=5) return 0;
        if (disp==1 && !f->exists) status=0xc0000034;
        else if (disp==2 && f->exists) status=0xc0000035;
        else if (f->access) status=0xc0000043;
        else if (!(a[1]&0xc0000003) || (disp==5 && !(a[1]&0x40000002))) status=0xc0000022;
        else {
            count=!f->exists?2:disp==5?3:1;
            if (disp==5) { memset(f->data,0,f->size); f->size=0; }
            f->exists=1; f->access=a[1]; f->pos=0;
            WORD(a[0])=BASE+4*i;
        }
        fprintf(stderr,"volatile file %u disposition %u status %08x\n",i,disp,status);
    } else {
        if ((a[0]&3) || (a[0]-BASE)/4>=FILE_COUNT) return 0;
        typeof(files[0]) *f=&files[(a[0]-BASE)/4];
        if (!f->access) return 0;
        if (!strcmp(n,"NtClose")) { f->access=0; a[0]=0; return 1; }
        if (!strcmp(n,"NtFlushBuffersFile")) io=a[1];
        else if (!strcmp(n,"NtSetInformationFile") && readable(sp,4) && WORD(sp)==14) {
            io=a[1];
            if (!writable(io,8) || !readable(a[2],8)) { a[0]=0xc0000005; return 1; }
            if (a[3]!=8 || WORD(a[2]+4) || WORD(a[2])>sizeof f->data) status=0xc000000d;
            else f->pos=WORD(a[2]);
        }
        else if (!strcmp(n,"NtQueryInformationFile") && readable(sp,4) &&
                 (WORD(sp)==5 || WORD(sp)==14)) {
            io=a[1];
            U len=WORD(sp)==5?24:8;
            if (!writable(io,8) || !writable(a[2],len)) { a[0]=0xc0000005; return 1; }
            if (a[3]<len) status=0xc0000004;
            else {
                memset(PTR(a[2]),0,len);
                if (len==24) {
                    WORD(a[2])=(f->size+4095)&~4095u;
                    WORD(a[2]+8)=f->size;
                    WORD(a[2]+16)=1;
                } else WORD(a[2])=f->pos;
                count=len;
            }
        }
        else if ((!strcmp(n,"NtReadFile") || !strcmp(n,"NtWriteFile")) &&
                 !a[1] && !a[2] && readable(sp,20)) {
            U out=WORD(sp+4),len=WORD(sp+8),off=WORD(sp+12);
            int writing=!strcmp(n,"NtWriteFile");
            io=WORD(sp);
            if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
            if (off && (!readable(off,8) || WORD(off)!=0xfffffffe || WORD(off+4)!=~0u)) return 0;
            if (!(f->access&(writing?0x40000002:0x80000001))) status=0xc0000022;
            else if (writing && len>sizeof(f->data)-f->pos) status=0xc000007f;
            else if (len && !writing && f->pos>=f->size) status=0xc0000011;
            else if (len) {
                count=writing || len<=f->size-f->pos ? len : f->size-f->pos;
                if (!(writing?readable(out,count):writable(out,count))) {
                    count=0; status=0xc0000005;
                } else {
                    if (writing) memcpy(f->data+f->pos,PTR(out),count);
                    else memcpy(PTR(out),f->data+f->pos,count);
                    f->pos+=count;
                    if (f->pos>f->size) f->size=f->pos;
                }
            }
        } else return 0;
    }
    if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
    WORD(io)=status; WORD(io+4)=count; a[0]=status; return 1;
}
