/* Calls the client processes (WinInit and its children) need that have nothing to do with the boot
 * handshake: the CNG device and thread exit. Names and behavior follow WinDroid's kernel notes. */
#define CNG_HANDLE 0x0f00u
#define TOKEN_DUP 0x6000u
#include "ksec.h"
#include "process_tls.h"
static U page_priority[MAX_THREADS];
// Client token handles retain their own access mask and impersonation identity.
#define CLIENT_TOKEN 0xc000u
static struct { U access,client,type; } client_tokens[256];
static U client_token(U access,U client,U type) {
    for (U i=0;i<256;i++) if (!client_tokens[i].type) {
        client_tokens[i]=(typeof(client_tokens[0])){access,client,type};
        return CLIENT_TOKEN+4*i;
    }
    return 0;
}
#include "service_tokens.h"
#include "identify_access.h"
#include "state_data.h"
// Only support the transient anonymous context used to probe the guest
// RPC runtime. New resource opens under this identity fail closed.
static B anonymous_thread[MAX_THREADS];
static int anonymous_call(const char *n,U *a) {
    if (!strcmp(n,"NtImpersonateAnonymousToken") && a[0]==~1u) {
        if (impersonating[current] || identifying[current]) { a[0]=0xc00000bb; return 1; }
        anonymous_thread[current]=1;
        a[0]=0; return 1;
    }
    if (!anonymous_thread[current]) return 0;
    if (!strcmp(n,"NtSetInformationThread") && a[0]==~1u && a[1]==5 &&
        a[3]==4 && readable(a[2],4) && !WORD(a[2])) {
        anonymous_thread[current]=0;
        fprintf(stderr,"P%u anonymous context reverted\n",generic_pid);
        a[0]=0; return 1;
    }
    if ((!strcmp(n,"NtOpenThreadToken") || !strcmp(n,"NtOpenThreadTokenEx")) && a[0]==~1u) {
        // Impersonating the anonymous logon SID is distinct from an
        // ALPC SecurityAnonymous impersonation level. Only allow a query by self.
        if (!a[2] || (a[1]&~0x20008u) || !(a[1]&8)) { a[0]=0xc0000022; return 1; }
        U dest=a[3];
        if (!strcmp(n,"NtOpenThreadTokenEx")) {
            if (!readable(a[13],4)) { a[0]=0xc0000005; return 1; }
            dest=WORD(a[13]);
        }
        if (!writable(dest,4)) { a[0]=0xc0000005; return 1; }
        U h=client_token(a[1],0,4);
        if (h) WORD(dest)=h;
        a[0]=h?0:0xc000009a; return 1;
    }
    if (!strcmp(n,"NtQueryInformationToken") && (a[0]-CLIENT_TOKEN)/4<256 &&
        client_tokens[(a[0]-CLIENT_TOKEN)/4].type==4) return 0;
    if (!strcmp(n,"NtClose") || !strcmp(n,"NtQueryPerformanceCounter") ||
        !strcmp(n,"NtQuerySystemTime") || !strcmp(n,"NtContinue") ||
        !strcmp(n,"NtTerminateProcess") || !strcmp(n,"NtTerminateThread") ||
        !strcmp(n,"NtAllocateVirtualMemory") || !strcmp(n,"NtFreeVirtualMemory")) return 0;
    fprintf(stderr,"P%u anonymous unsupported %s\n",generic_pid,n);
    a[0]=0xc0000022; return 1;
}
static int basic_call(const char *n,U *a) {
    if (process_rundown && !strcmp(n,"NtCreateThreadEx")) { a[0]=0xc000010a; return 1; }
    if (!strcmp(n,"NtDeviceIoControlFile") && a[0]==~0u) { a[0]=0xc0000008; return 1; }
    if (!strcmp(n,"NtSetInformationThread") && a[1]==22) {
        U i=a[0]==~1u?current:(a[0]-0x3000)/4;
        if (i>=nth || (a[0]!=~1u && ((a[0]&3) || !threads[i].open))) { a[0]=0xc0000008; return 1; }
        if (a[3]!=4) { a[0]=0xc0000004; return 1; }
        if (!readable(a[2],4)) { a[0]=0xc0000005; return 1; }
        if (WORD(a[2])>2) { a[0]=0xc0000061; return 1; }
        threads[i].io_priority=WORD(a[2]); a[0]=0; return 1;
    }
    if (!strcmp(n,"NtQuerySecurityAttributesToken") && a[2] && a[2]<=16 && (a[0]-CLIENT_TOKEN)<1024) {
        U slot=(a[0]-CLIENT_TOKEN)/4;
        if (slot>=256 || (a[0]&3) || !client_tokens[slot].type) return 0;
        if (!(client_tokens[slot].access&8)) { a[0]=0xc0000022; return 1; }
        char name[512];
        if (!readable(a[1],8*a[2]) || !readable(a[13],8)) { a[0]=0xc0000005; return 1; }
        for (U j=0;j<a[2];j++) if (!guest_name(a[1]+8*j,name)) { a[0]=0xc0000005; return 1; }
        U size=WORD(a[13]),ret=WORD(a[13]+4);
        // No dynamic security attributes are attached to these local tokens.
        if (ret && !writable(ret,4)) { a[0]=0xc0000005; return 1; }
        if (ret) WORD(ret)=12;
        if (size<12) { a[0]=0xc0000023; return 1; }
        if (!writable(a[3],12)) { a[0]=0xc0000005; return 1; }
        WORD(a[3])=1; WORD(a[3]+4)=WORD(a[3]+8)=0;
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtOpenThreadTokenEx") && a[0]==~1u && !a[3]) {
        if (!readable(a[13],4) || !writable(WORD(a[13]),4)) { a[0]=0xc0000005; return 1; }
        if (!identifying[current] && !impersonating[current]) { a[0]=0xc000007c; return 1; }
        if (identifying[current] && (!a[2] || (a[1]&~0x20008u) || !(a[1]&8))) {
            a[0]=!a[2]?0xc00000a5:0xc0000022; return 1;
        }
        U access=a[1]==0x02000000?0x1ff:a[1];
        U h=identifying[current]?client_token(access,identifying[current],3):client_token(access,impersonating[current],2);
        if (h) WORD(WORD(a[13]))=h;
        a[0]=h?0:0xc000009a; return 1;
    }
    // A private directory lives only in the creating process. The WP8
    // boundary descriptor includes its total size at byte 8.
    static struct { U size,deleted; B boundary[1024]; } dirs[8];
    enum { PRIVATE_DIR=0x18900 };
    static U dir_handles[32];
    int make_dir=!strcmp(n,"NtCreatePrivateNamespace");
    if (make_dir || !strcmp(n,"NtOpenPrivateNamespace")) {
        if (!writable(a[0],4) || !readable(a[3],12) || (a[2] && !readable(a[2],24))) {
            a[0]=0xc0000005; return 1;
        }
        U bytes=WORD(a[3]+8),slot=8,h=0;
        while (h<32 && dir_handles[h]) h++;
        if (h==32) { a[0]=0xc000009a; return 1; }
        if (WORD(a[3])!=1 || bytes<12 || bytes>1024 || !readable(a[3],bytes)) {
            a[0]=0xc000000d; return 1;
        }
        for (U j=0;j<8;j++) {
            if (!dirs[j].deleted && dirs[j].size==bytes && !memcmp(dirs[j].boundary,PTR(a[3]),bytes)) {
                if (make_dir) { a[0]=0xc0000035; return 1; }
                dir_handles[h]=1+j; WORD(a[0])=PRIVATE_DIR+4*h; a[0]=0; return 1;
            }
            if (!dirs[j].size) slot=j;
        }
        if (!make_dir) { a[0]=0xc000003a; return 1; }
        if (slot==8) { a[0]=0xc000009a; return 1; }
        dirs[slot].deleted=0; dirs[slot].size=bytes; memcpy(dirs[slot].boundary,PTR(a[3]),bytes);
        dir_handles[h]=1+slot; WORD(a[0])=PRIVATE_DIR+4*h;
        fprintf(stderr,"P%u private directory %x created\n",generic_pid,WORD(a[0]));
        a[0]=0; return 1;
    }
    if ((a[0]-PRIVATE_DIR)/4<32 && !(a[0]&3) &&
        (!strcmp(n,"NtClose") || !strcmp(n,"NtDeletePrivateNamespace"))) {
        U h=(a[0]-PRIVATE_DIR)/4,slot=dir_handles[h];
        if (!slot) { a[0]=0xc0000008; return 1; }
        if (strcmp(n,"NtClose")) dirs[slot-1].deleted=1;
        else {
            dir_handles[h]=0;
            U j=0; while (j<32 && dir_handles[j]!=slot) j++;
            if (j==32) dirs[slot-1].size=0;
        }
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtSetInformationThread") && (a[1]==3 || a[1]==2 || a[1]==25) && a[3]==4 && a[0]>=0x3000 &&
        !(a[0]&3) && (a[0]-0x3000)/4<nth && threads[(a[0]-0x3000)/4].open) {
        if (!readable(a[2],4)) { a[0]=0xc0000005; return 1; }
        if (a[1]==25 && WORD(a[2])>31) { a[0]=0xc000000d; return 1; }
        threads[(a[0]-0x3000)/4].priority=WORD(a[2]); a[0]=0; return 1;
    }
    if (!strcmp(n,"NtSetSystemInformation") && a[0]==82 && a[2]==12 && readable(a[1],12)) {
        U pid=WORD(a[1]),tid=WORD(a[1]+4),priority=WORD(a[1]+8);
        fprintf(stderr,"P%u priority request %x %x %x\\n",generic_pid,pid,tid,priority);
        if (pid!=WORD(TEB+32)) { a[0]=0xc0000022; return 1; }
        if (priority>31) { a[0]=0xc000000d; return 1; }
        for (U j=0;j<nth;j++) if (threads[j].state!=FINISHED && threads[j].teb &&
            WORD(threads[j].teb+36)==tid) {
            threads[j].priority=priority; a[0]=0; return 1;
        }
        a[0]=0xc000000b; return 1;
    }
    static U tick=156250,requested;
    if (!strcmp(n,"NtSetTimerResolution")) {
        if (!writable(a[2],4)) { a[0]=0xc0000005; return 1; }
        U status=0;
        if (a[1]&255) {
            tick=a[0]<10000?10000:a[0]>156250?156250:a[0]; requested=1;
        } else if (!requested) status=0xc0000245;
        else { tick=156250; requested=0; }
        WORD(a[2])=tick; a[0]=status; return 1;
    }
    if (!strcmp(n,"NtQueryTimerResolution")) {
        if (!writable(a[0],4) || !writable(a[1],4) || !writable(a[2],4)) { a[0]=0xc0000005; return 1; }
        // 100 ns units, default tick matches SystemBasicInformation.
        WORD(a[0])=156250; WORD(a[1])=10000; WORD(a[2])=tick;
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtQuerySystemInformation") && a[0]==58) {
        // SystemRecommendedSharedDataAlignment, in bytes.
        if (a[3] && !writable(a[3],4)) { a[0]=0xc0000005; return 1; }
        if (a[3]) WORD(a[3])=4;
        if (a[2]<4) a[0]=0xc0000004;
        else if (!writable(a[1],4)) a[0]=0xc0000005;
        else { WORD(a[1])=64; a[0]=0; }
        return 1;
    }
    if (!strcmp(n,"NtQuerySystemInformation") && (a[0]==44 || a[0]==102)) {
        U bytes=a[0]==44?172:432;
        // Guest UTC, no daylight transitions. RTL_TIME_ZONE_INFORMATION.
        if (a[3] && !writable(a[3],4)) { a[0]=0xc0000005; return 1; }
        if (a[3]) WORD(a[3])=bytes;
        if (a[2]<bytes) { a[0]=0xc0000004; return 1; }
        if (!writable(a[1],bytes)) { a[0]=0xc0000005; return 1; }
        memset(PTR(a[1]),0,bytes);
        const unsigned short utc[]={'U','T','C',0};
        memcpy(PTR(a[1]+4),utc,sizeof utc);
        memcpy(PTR(a[1]+88),utc,sizeof utc);
        if (bytes==432) memcpy(PTR(a[1]+172),utc,sizeof utc);
        a[0]=0; return 1;
    }
    if (a[0]==~0u && a[1]==52 && a[3]==8 && !strcmp(n,"NtQueryInformationProcess") &&
        readable(a[2],8) && WORD(a[2])==6) {
        // ProcessExtensionPointDisablePolicy. This runner does not load
        // AppInit DLLs, global hooks or third-party Winsock LSPs.
        if (!writable(a[2],8) || !readable(a[13],4) ||
            (WORD(a[13]) && !writable(WORD(a[13]),4))) { a[0]=0xc0000005; return 1; }
        WORD(a[2]+4)=1;
        if (WORD(a[13])) WORD(WORD(a[13]))=8;
        a[0]=0; return 1;
    }
    if (a[0]==~0u && (a[1]==4 || a[1]==49) && !strcmp(n,"NtQueryInformationProcess")) {
        U size=a[1]==4?32:4;
        if (!readable(a[13],4)) { a[0]=0xc0000005; return 1; }
        U ret=WORD(a[13]);
        if (a[3]!=size) { a[0]=0xc0000004; return 1; }
        if (!writable(a[2],size) || (ret && !writable(ret,4))) { a[0]=0xc0000005; return 1; }
        if (a[1]==4) {
            struct rusage usage;
            if (getrusage(RUSAGE_SELF,&usage)) { a[0]=0xc0000001; return 1; }
            uint64_t times[]={launch_ticks,0,
                usage.ru_stime.tv_sec*10000000ull+usage.ru_stime.tv_usec*10ull,
                usage.ru_utime.tv_sec*10000000ull+usage.ru_utime.tv_usec*10ull};
            memcpy(PTR(a[2]),times,32);
        } else WORD(a[2])=console_host;
        if (ret) WORD(ret)=size;
        a[0]=0; return 1;
    }
    if (a[0]==~0u && a[1]==49 && !strcmp(n,"NtSetInformationProcess")) {
        if (a[3]!=4 || !readable(a[2],4)) { a[0]=0xc000000d; return 1; }
        console_host=WORD(a[2]);
        fprintf(stderr,"P%u guest console host %x\n",WORD(TEB+32),console_host);
        a[0]=0; return 1;
    }
    if (generic && generic_pid>=APP_PID_BASE && a[0]==~0u && a[1]==0x23 && !strcmp(n,"NtSetInformationProcess")) {
        a[0]=process_tls(a[2],a[3]); return 1;
    }
    if (!strcmp(n,"NtSetInformationThread") && a[0]==~1u && a[1]==24) {
        if (a[3]!=4) a[0]=0xc0000004;
        else if (!readable(a[2],4)) a[0]=0xc0000005;
        else if (WORD(a[2])<1 || WORD(a[2])>5) a[0]=0xc000000d;
        else { page_priority[current]=WORD(a[2]); a[0]=0; }
        return 1;
    }
    if (!strcmp(n,"NtSetInformationThread") && a[0]==~1u && a[1]==10) {
        // ThreadZeroTlsCell: TlsFree clears the slot in every live guest TEB.
        if (a[3]!=4 || !readable(a[2],4) || WORD(a[2])>=1088) { a[0]=0xc000000d; return 1; }
        U slot=WORD(a[2]),cells[MAX_THREADS],used=0;
        for (U i=0;i<nth;i++) {
            if (threads[i].state==FINISHED) continue;
            U teb=threads[i].teb;
            if (!readable(teb,0xf98)) { a[0]=0xc0000005; return 1; }
            U base=slot<64?teb+0xe10:WORD(teb+0xf94);
            if (!base) continue;
            U off=4*(slot<64?slot:slot-64);
            if (base+off<base || !writable(base+off,4)) { a[0]=0xc0000005; return 1; }
            cells[used++]=base+off;
        }
        while (used) WORD(cells[--used])=0;
        a[0]=0; return 1;
    }
    if (!(a[0]&3) && (a[0]-0x3000u)/4<nth) {
        Thread *t=threads+(a[0]-0x3000u)/4;
        if (t->open && handle_flags_call(n,a,t->handle_flags)) return 1;
        if (t->open && t->handle_flags[1] && !strcmp(n,"NtClose")) { a[0]=0xc0000235; return 1; }
    }
    if (!strcmp(n,"NtOpenThread") && (a[1]==0x1fffff || a[1]==0x100010 || a[1]==0x100000) && readable(a[3],8) &&
        readable(a[2],24) && !WORD(a[2]+8) && writable(a[0],4)) {
        U pid=WORD(a[3]),tid=WORD(a[3]+4);
        if (pid && pid!=WORD(TEB+32)) return 0;
        fprintf(stderr,"P%u local thread open tid=%u access=%x\n",WORD(TEB+32),tid,a[1]);
        for (U i=0;i<nth;i++) if (threads[i].state!=FINISHED && WORD(threads[i].teb+36)==tid) {
            threads[i].open++;
            WORD(a[0])=0x3000+4*i;
            a[0]=0; return 1;
        }
        a[0]=0xc000000b; return 1;
    }
    if (!wininit) return 0;
    if (!strcmp(n,"NtInitializeRegistry") && generic && generic_pid==52 && a[0]==3) {
        // The registry overlay was mounted before SMSS. Record SCM completion.
        __atomic_store_n(&session->scm_registry_ready,1,__ATOMIC_RELEASE);
        boot_observe(BOOT_REG);
        fprintf(stderr,"SCM reported registry initialization complete\n");
        a[0]=0; return 1;
    }
    if (strstr(n,"Wnf") && state_call(n,a)) return 1;
    if (generic && !strcmp(n,"NtRaiseException") && !a[2] && readable(a[0],16)) {
        U status=WORD(a[0]);
        fprintf(stderr,"P%u unhandled guest exception %08x at %08x\n",generic_pid,status,WORD(a[0]+12));
        if (readable(a[0],80)) {
            U er=a[0];
            for (U j=0;j<WORD(er+16) && j<15;j++)
                fprintf(stderr,"exception parameter %u=%08x\n",j,WORD(er+20+4*j));
        }
        if (status==0xe0554958 && readable(a[0],52) && WORD(a[0]+16)==8) {
            for (U j=1;j<8;j+=2) {
                U addr=WORD(a[0]+20+j*4);
                char msg[256]; U n=0;
                for (;n<255 && readable(addr+2*n,2);n++) {
                    U ch=u16(PTR(addr+2*n));
                    if (!ch) break;
                    msg[n]=ch>=32 && ch<127?ch:'?';
                }
                msg[n]=0;
                fprintf(stderr,"P%u UIX error detail %u %s\n",generic_pid,j,msg);
            }
        }
        write(STDOUT_FILENO,&status,4); _exit(0);
    }
    if (generic && service_token_call(n,a)) return 1;
    if (a[0]==0x7f00+WORD(TEB+32) && (!strcmp(n,"NtAllocateVirtualMemory") ||
        !strcmp(n,"NtFreeVirtualMemory") || !strcmp(n,"NtQueryVirtualMemory"))) a[0]=~0u;
    if (!strcmp(n,"NtQuerySecurityObject") && key_handle(a[0]) && readable(a[13],4)) {
        Key k=*key_handle(a[0]);
        U ret=WORD(a[13]),mask=a[1]&0x1fu;
        if (!writable(ret,4)) { a[0]=0xc0000005; return 1; }
        if (k.h && (uintptr_t)k.nk-(uintptr_t)k.h->data<k.h->size) {
            U off=u32(k.nk+44);
            B *sk=cell(k.h,off,20);
            U bytes=u32(sk+16);
            if (!memcmp(sk,"sk",2) && bytes>=20 && bytes<=65536) {
                cell(k.h,off,20+bytes);
                WORD(ret)=bytes;
                if (a[3]<bytes) { a[0]=0xc0000023; return 1; }
                if (!writable(a[2],bytes)) { a[0]=0xc0000005; return 1; }
                memcpy(PTR(a[2]),sk+20,bytes);
                if (mask==7) { WORD(a[2]+12)=0; WORD(a[2])&=~0x00100000u; }
                a[0]=0; return 1;
            }
        }
        static const U sd[]={0x80040001,20,32,0,48,
                0x101,0x05000000,18,0x201,0x05000000,32,544,
                0x001c0002,1,0x00140000,0xf003f,0x101,0x05000000,18};
        WORD(ret)=sizeof sd;
        if (a[3]<sizeof sd) { a[0]=0xc0000023; return 1; }
        if (!writable(a[2],sizeof sd)) { a[0]=0xc0000005; return 1; }
        memcpy(PTR(a[2]),sd,sizeof sd);
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtSetSecurityObject") && key_handle(a[0])) { a[0]=0; return 1; }
    if (!strcmp(n,"NtQueryDebugFilterState")) { a[0]=0; return 1; }
    U app_pid=a[0]>=APP_HANDLE_BASE && a[0]<APP_THREAD_BASE?APP_PID_BASE+(a[0]-APP_HANDLE_BASE):0;
    if (app_pid && !known_app_pid(app_pid)) app_pid=0;
    if (app_pid && a[1]==18 && a[3]==2) {
        U *priority=&session->apps[(app_pid-APP_PID_BASE)/8].priority;
        if (!strcmp(n,"NtSetInformationProcess") && readable(a[2],2)) {
            __atomic_store_n(priority,u16(PTR(a[2])),__ATOMIC_RELEASE);
            a[0]=0; return 1;
        }
        if (!strcmp(n,"NtQueryInformationProcess") && writable(a[2],2)) {
            U value=__atomic_load_n(priority,__ATOMIC_ACQUIRE);
            memcpy(PTR(a[2]),&value,2); a[0]=0; return 1;
        }
    }
    if (app_pid || known_service_pid(a[0]-0x7f00)) {
        static B process_flags[APP_MAX+256][2];
        B *flags=process_flags[app_pid?(app_pid-APP_PID_BASE)/8:APP_MAX+(a[0]-0x7f00)/4];
        if (handle_flags_call(n,a,flags)) return 1;
        if (!strcmp(n,"NtClose")) {
            if (flags[1]) { a[0]=0xc0000235; return 1; }
            flags[0]=0;
        }
    }
    if (!strcmp(n,"NtQueryInformationProcess") && (a[0]==~0u || app_pid || known_service_pid(a[0]-0x7f00) || a[0]==0x7f34 || a[0]==0x7f3c || a[0]==0x7f2c)
        && (!a[1] || a[1]==7 || a[1]==24) && readable(a[13],4)) {
        U pid=a[0]==~0u?WORD(TEB+32):app_pid?app_pid:a[0]-0x7f00;
        U info[]={0x103,PEB,1,8,pid,known_app_pid(pid)?session->apps[(pid-APP_PID_BASE)/8].parent:pid>=68?52:pid==44?20:44};
        if (app_pid) info[0]=__atomic_load_n(&session->apps[(app_pid-APP_PID_BASE)/8].exit_status,__ATOMIC_ACQUIRE);
        U len=a[1]?4:sizeof info,ret=WORD(a[13]);
        if (ret && !writable(ret,4)) { a[0]=0xc0000005; return 1; }
        if (ret) WORD(ret)=len;
        if (len!=a[3]) { a[0]=0xc0000004; return 1; }
        if (!writable(a[2],len)) { a[0]=0xc0000005; return 1; }
        if (a[1]) WORD(a[2])=0;
        else memcpy(PTR(a[2]),info,len);
        a[0]=0; return 1;
    }
    if (identifying[current] && !strcmp(n,"NtOpenThreadToken") && a[0]==~1u) {
        // UI session compatibility: the guest endpoint mapper may inspect
        // its current SCM sender through a query-only identity snapshot.
        // Type 3 cannot be duplicated, adjusted or used for impersonation.
        U access=(session->launch_ui && a[2] && a[1]==0x02000000u)?0x20008u:a[1];
        int snapshot=!a[2] && epm_sender[current]==identifying[current] && access==0x20008;
        if ((!a[2] && !snapshot) || (access&~0x20008u) || !(access&8)) {
            fprintf(stderr,"P%u identification token restricted access=%x self=%u\n",WORD(TEB+32),a[1],a[2]);
            a[0]=!a[2]?0xc00000a5:0xc0000022; return 1;
        }
        if (!writable(a[3],4)) { a[0]=0xc0000005; return 1; }
        if (snapshot) fprintf(stderr,"EPM inspecting guest service P%u\n",identifying[current]);
        U h=client_token(access,identifying[current],3);
        if (h) WORD(a[3])=h;
        a[0]=h?0:0xc000009a; return 1;
    }
    if (!strcmp(n,"NtQueryInformationThread") && a[1]<=1 && readable(a[13],4) &&
        (a[0]==~1u || (a[0]>=0x3000 && !(a[0]&3) && (a[0]-0x3000)/4<nth))) {
        U index=a[0]==~1u?current:(a[0]-0x3000)/4;
        if (a[0]!=~1u && !threads[index].open) { a[0]=0xc0000008; return 1; }
        U teb=index?threads[index].teb:TEB;
        if (!teb) { a[0]=0xc0000008; return 1; }
        U info[8]={0x103,teb,WORD(teb+32),WORD(teb+36),1,8,8,0};
        U len=a[1]?32:28,ret=WORD(a[13]);
        if (a[1]) memset(info,0,sizeof info); // guest accounting is unavailable
        if (ret && !writable(ret,4)) { a[0]=0xc0000005; return 1; }
        if (ret) WORD(ret)=len;
        if (a[3]!=len) { a[0]=0xc0000004; return 1; }
        if (!writable(a[2],len)) { a[0]=0xc0000005; return 1; }
        memcpy(PTR(a[2]),info,len); a[0]=0; return 1;
    }
    if (generic && !strcmp(n,"NtPrivilegedServiceAuditAlarm")) {
        // Same guest-only policy as the existing object audit calls.
        a[0]=0; return 1;
    }
    int typed_access=!strcmp(n,"NtAccessCheckByType");
    U token=typed_access?a[2]:a[1],idslot=(token-CLIENT_TOKEN)/4;
    int anonymous=idslot<256 && client_tokens[idslot].type==4;
    int self_anon=0;
    if (typed_access) {
        if (idslot>=256 || (token&3) || !client_tokens[idslot].type) { a[0]=0xc0000008; return 1; }
        if (!(client_tokens[idslot].access&(8|0x2000000))) { a[0]=0xc0000022; return 1; }
        if (!readable(a[13],28)) { a[0]=0xc0000005; return 1; }
        if (WORD(a[13]+4)) return 0;
        if (a[1]) {
            if (!readable(a[1],8)) { a[0]=0xc0000005; return 1; }
            U len=8+4*PTR(a[1])[1];
            if (len>68 || *PTR(a[1])!=1 || !readable(a[1],len)) { a[0]=0xc0000078; return 1; }
            if (anonymous) {
                const U sid[]={0x101,0x05000000,7};
                self_anon=len==12 && !memcmp(PTR(a[1]),sid,12);
            }
        }
    }
    if (typed_access || (!strcmp(n,"NtAccessCheck") && idslot<256 && client_tokens[idslot].type>=3)) {
        U sd=a[0],sp=a[13]+(typed_access?12:0);
        U map=typed_access?WORD(a[13]+8):a[3],desired=typed_access?a[3]:a[2];
        if ((token&3) || !readable(sd,20) || !readable(sp,16) || !readable(map,16) ||
            !writable(WORD(sp+4),4) || !writable(WORD(sp+8),4) || !writable(WORD(sp+12),4)) {
            a[0]=0xc0000005; return 1;
        }
        U cap=WORD(WORD(sp+4)); WORD(WORD(sp+4))=8;
        if (cap<8) { a[0]=0xc0000023; return 1; }
        if (!writable(WORD(sp),8)) { a[0]=0xc0000005; return 1; }
        U ctl=u16(PTR(sd+2)),acl=WORD(sd+16),mapping[4],rights=0;
        memcpy(mapping,PTR(map),16);
        if (*PTR(sd)==1 && (ctl&4) && acl) {
            if (ctl&0x8000) acl=acl<=~sd?sd+acl:0;
            if (acl && readable(acl,8)) {
                U bytes=u16(PTR(acl+2));
                if (bytes>=8 && readable(acl,bytes)) {
                    U pid=client_tokens[idslot].client;
                    const struct ServiceToken *t=(known_service_pid(pid) && session->primary[(pid-SVCHOST_PID)/8].type)?session->primary+(pid-SVCHOST_PID)/8:(known_app_pid(pid) && session->apps[(pid-APP_PID_BASE)/8].primary.type)?&session->apps[(pid-APP_PID_BASE)/8].primary:NULL;
                    int self_match=self_anon;
                    if (typed_access && a[1] && !anonymous) {
                        U slen=8+4*PTR(a[1])[1];
                        const U sys[]={0x101,0x05000000,18};
                        self_match=t?(t->sid_len==slen && !memcmp(t->sid,PTR(a[1]),slen)):(slen==12 && !memcmp(PTR(a[1]),sys,12));
                    }
                    rights=evaluate_rights(PTR(acl),bytes,mapping,t,0,anonymous,self_match);
                    if (t && t->nrestricted) rights&=ident_rights(PTR(acl),bytes,mapping,t,1);
                }
            }
        }
        U want=ident_map(desired&~0x02000000u,mapping);
        U granted=(want&~rights)?0:(desired&0x02000000u)?rights:want;
        memset(PTR(WORD(sp)),0,8);
        WORD(WORD(sp+8))=granted;
        WORD(WORD(sp+12))=granted?0:0xc0000022;
        fprintf(stderr,"P%u %s DACL %s\n",WORD(TEB+32),anonymous?"anonymous":typed_access?"typed":"identification",granted?"allowed":"denied");
        a[0]=0; return 1;
    }
    if (a[0]>=CLIENT_TOKEN && a[0]<CLIENT_TOKEN+1024 && !(a[0]&3) &&
        (!strcmp(n,"NtClose") || !strcmp(n,"NtPrivilegeCheck") || !strcmp(n,"NtQueryInformationToken") ||
         !strcmp(n,"NtDuplicateToken") || !strcmp(n,"NtAdjustPrivilegesToken") || !strcmp(n,"NtSetInformationToken"))) {
        U i=(a[0]-CLIENT_TOKEN)/4;
        if (!client_tokens[i].type) { a[0]=0xc0000008; return 1; }
        if (!strcmp(n,"NtClose")) { client_tokens[i].type=0; a[0]=0; return 1; }
        if (!strcmp(n,"NtQueryInformationToken") && a[1]==25 && client_tokens[i].type==3) {
            /* TOKEN_MANDATORY_LABEL and inline S-1-16 SID on ARM32. */
            if (!(client_tokens[i].access&8)) { a[0]=0xc0000022; return 1; }
            if (!readable(a[13],4) || !writable(WORD(a[13]),4)) { a[0]=0xc0000005; return 1; }
            U pid=client_tokens[i].client;
            int low=known_app_pid(pid) && session->apps[(pid-APP_PID_BASE)/8].primary.package_len;
            U label[]={a[2]+8,0x60,0x101,0x10000000,low?0x1000u:0x4000u};
            WORD(WORD(a[13]))=sizeof label;
            if (a[3]<sizeof label) { a[0]=0xc0000023; return 1; }
            if (!writable(a[2],sizeof label)) { a[0]=0xc0000005; return 1; }
            memcpy(PTR(a[2]),label,sizeof label);
            fprintf(stderr,"P%u client P%u token integrity %x\n",WORD(TEB+32),pid,label[4]);
            a[0]=0; return 1;
        }
        if (client_tokens[i].type==4) {
            if (strcmp(n,"NtQueryInformationToken")) { a[0]=0xc0000022; return 1; }
            if (!readable(a[13],4) || !writable(WORD(a[13]),4)) { a[0]=0xc0000005; return 1; }
            U len=a[1]==1?20:a[1]==8||a[1]==9||a[1]==29||a[1]==31?4:0;
            if (!len) { a[0]=0xc0000003; return 1; }
            WORD(WORD(a[13]))=len;
            if (a[3]<len) { a[0]=0xc0000023; return 1; }
            if (!writable(a[2],len)) { a[0]=0xc0000005; return 1; }
            if (a[1]==1) {
                U user[]={a[2]+8,0,0x101,0x05000000,7};
                memcpy(PTR(a[2]),user,20);
            } else WORD(a[2])=(a[1]==8||a[1]==9)?2:0;
            a[0]=0; return 1;
        }
        if (client_tokens[i].type==3) {
            if (strcmp(n,"NtQueryInformationToken")) { a[0]=0xc0000022; return 1; }
            if (!readable(a[13],4) || !writable(WORD(a[13]),4)) { a[0]=0xc0000005; return 1; }
            U pid=client_tokens[i].client;
            const struct ServiceToken *t=known_service_pid(pid)?session->primary+(pid-SVCHOST_PID)/8:(known_app_pid(pid) && session->apps[(pid-APP_PID_BASE)/8].primary.type)?&session->apps[(pid-APP_PID_BASE)/8].primary:NULL;
            U len=a[1]==1?(t?8+t->sid_len:20):a[1]==10?56:a[1]==31 && t?4+t->package_len:a[1]==12||a[1]==18||a[1]==20||a[1]==21||a[1]==26||a[1]==8||a[1]==9||a[1]==29||a[1]==31?4:0;
            if (!len) { a[0]=0xc0000003; return 1; }
            WORD(WORD(a[13]))=len;
            if (a[3]<len) { a[0]=0xc0000023; return 1; }
            if (!writable(a[2],len)) { a[0]=0xc0000005; return 1; }
            if (a[1]==1) {
                U user[]={a[2]+8,0,0x101,0x05000000,18};
                if (t) {
                    WORD(a[2])=a[2]+8; WORD(a[2]+4)=0; memcpy(PTR(a[2]+8),t->sid,t->sid_len);
                } else memcpy(PTR(a[2]),user,20);
            } else if (a[1]==10) {
                U st[14]={0x20000+pid,0,t?t->auth[0]:0x3e7,t?t->auth[1]:0,~0u,0x7fffffff,2,1,0,0,t?t->ngroups:0,t?t->npriv:0,1,0};
                memcpy(PTR(a[2]),st,56);
            } else if (a[1]==12 || a[1]==21 || a[1]==26) {
                /* Guest session zero, restricted state, UIAccess disabled. */
                WORD(a[2])=a[1]==21 && t && t->filter;
            } else if (a[1]==18 || a[1]==20) {
                /* No split token. Package processes are not elevated. */
                WORD(a[2])=a[1]==18?1:(!t || (!t->package_len && t->auth[0]==0x3e7));
            } else if (a[1]==31 && t && t->package_len) {
                WORD(a[2])=a[2]+4;
                memcpy(PTR(a[2]+4),t->package,t->package_len);
            } else WORD(a[2])=a[1]==8?2:a[1]==9?1:a[1]==29 && t && t->package_len;
            a[0]=0; return 1;
        }
        token_access=client_tokens[i].access; token_client=client_tokens[i].client;
        if (!strcmp(n,"NtQueryInformationToken") && a[1]==1 && (token_access&8) && readable(a[13],4) &&
            known_service_pid(token_client) && session->primary[(token_client-SVCHOST_PID)/8].type) {
            const struct ServiceToken *t=session->primary+(token_client-SVCHOST_PID)/8;
            U ret=WORD(a[13]),len=8+t->sid_len;
            if (!writable(ret,4)) { a[0]=0xc0000005; return 1; }
            WORD(ret)=len;
            if (a[3]<len) { a[0]=0xc0000023; return 1; }
            if (!writable(a[2],len)) { a[0]=0xc0000005; return 1; }
            WORD(a[2])=a[2]+8; WORD(a[2]+4)=0; memcpy(PTR(a[2]+8),t->sid,t->sid_len);
            a[0]=0; return 1;
        }
        if (!strcmp(n,"NtQueryInformationToken") && (a[1]==8 || a[1]==11 || a[1]==12 || a[1]==18 || a[1]==20) && (token_access&8) && readable(a[13],4)) {
            U ret=WORD(a[13]);
            if (!writable(ret,4)) { a[0]=0xc0000005; return 1; }
            U need=4; // TokenRestrictedSids is an empty TOKEN_GROUPS
            WORD(ret)=need;
            if (a[3]<need) { a[0]=0xc0000023; return 1; }
            if (!writable(a[2],4)) { a[0]=0xc0000005; return 1; }
            WORD(a[2])=a[1]==8?client_tokens[i].type:(a[1]==18 || a[1]==20)?1:0; a[0]=0; return 1;
        }
        a[0]=0x40;
    }
    // Duplicated tokens are the same LocalSystem token under another handle.
    if (a[0]>=TOKEN_DUP && a[0]<TOKEN_DUP+0x100 && strstr(n,"Token")) {
        if (!strcmp(n,"NtSetInformationToken")) { a[0]=0; return 1; }
        a[0]=0x40; token_access=0x1ff;
        return 0;
    }
    if (a[0]>=TOKEN_DUP && a[0]<TOKEN_DUP+0x100 && !strcmp(n,"NtClose")) { a[0]=0; return 1; }
    if ((!strcmp(n,"NtOpenFile") || !strcmp(n,"NtCreateFile")) && readable(a[2],24)) {
        char path[512];
        if (!guest_name(WORD(a[2]+8),path) || (strcasecmp(path,"\\Device\\CNG") && strcasecmp(path,"\\Device\\KsecDD"))) return 0; // both: kernel crypto driver
        check(writable(a[0],4) && writable(a[3],8),"CNG open");
        WORD(a[0])=CNG_HANDLE; WORD(a[3])=0; WORD(a[3]+4)=1;
    } else if (!strcmp(n,"NtClose") && a[0]==CNG_HANDLE) {
    } else if (!strcmp(n,"NtDeviceIoControlFile") && a[0]==CNG_HANDLE && readable(a[13],24)) {
        /* r0..r3: handle, event, apc, apc context; stack: iosb, code, in, inlen, out, outlen */
        U iosb=WORD(a[13]),code=WORD(a[13]+4),out=WORD(a[13]+16),len=WORD(a[13]+20),done=0,status=0;
        fprintf(stderr,"CNG ioctl %08x in %x out %x\n",code,WORD(a[13]+12),len);
        if ((code==0x390004 || code==0x390008) && len && len<=0x10000 && writable(out,len)) { /* IOCTL_KSEC_RNG */
            check(getrandom(PTR(out),len,0)==(ssize_t)len,"random");
            done=len;
        } else if (code==0x390402 && len==8 && writable(out,8) && WORD(a[13]+12)>=8 &&
                   readable(WORD(a[13]+8),WORD(a[13]+12)) &&
                   ((WORD(a[13]+12)==0x38 && !WORD(WORD(a[13]+8)+8)) ||
                    (WORD(WORD(a[13]+8))==KSEC_MAGIC && WORD(WORD(a[13]+8)+4)==0x10500u))) {
            WORD(out)=0; WORD(out+4)=0; done=8; // configuration change registration: accepted, never signaled
        } else if (code==0x390402 && len && len<=0x10000 && writable(out,len) && WORD(a[13]+12)>=0x20 && WORD(a[13]+12)<=0x1000 &&
                   readable(WORD(a[13]+8),WORD(a[13]+12)) && WORD(WORD(a[13]+8))==KSEC_MAGIC && WORD(WORD(a[13]+8)+4)==KSEC_RESOLVE) {
            status=ksec_resolve(PTR(WORD(a[13]+8)),WORD(a[13]+12),PTR(out),len,&done);
        } else if (code>=0x39000e && code<=0x390022) {
            U in=WORD(a[13]+8),inlen=WORD(a[13]+12);
            if (len<inlen) status=0xc0000023;
            else if (inlen && (!readable(in,inlen) || !writable(out,inlen))) status=0xc0000005;
            else {
                if (inlen && in!=out) memmove(PTR(out),PTR(in),inlen);
                done=inlen;
            }
        } else if (code==0x398000 && len==4 && writable(out,4)) {
            WORD(out)=0; done=4; // a single flag, reported as off
        } else { fprintf(stderr,"CNG ioctl %08x unhandled fn=%x\n",code,WORD(a[13]+12)>=8&&readable(WORD(a[13]+8),8)?WORD(WORD(a[13]+8)+4):0); status=0xc0000002; }
        check(writable(iosb,8),"CNG status block");
        WORD(iosb)=status; WORD(iosb+4)=done;
        a[0]=status; return 1;
    } else if (generic && (!strcmp(n,"NtLockVirtualMemory") || !strcmp(n,"NtUnlockVirtualMemory")) && a[0]==~0u) {
        // Guest memory is never paged out on purpose here: locking has nothing to do.
    } else if (!strcmp(n,"NtSetInformationFile") && a[0]==CNG_HANDLE && readable(a[13],4) && WORD(a[13])==41 && writable(a[1],8)) {
        WORD(a[1])=0; WORD(a[1]+4)=0; // completion notification modes: no requests here ever pend
    } else if (!strcmp(n,"NtQueryInformationThread") && a[0]==~1u && a[1]==12 && a[3]==4 && writable(a[2],4)) {
        U others=0;
        for (U j=0;j<nth;j++) if (j!=current && threads[j].state!=FINISHED) others++;
        WORD(a[2])=!others;
    } else if (!strcmp(n,"NtQueryInformationThread") && a[0]==~1u && a[1]==24 && a[3]==4 && writable(a[2],4)) {
        WORD(a[2])=page_priority[current]?page_priority[current]:5; /* ThreadPagePriority: MEMORY_PRIORITY_NORMAL */
        if (readable(a[13],4) && WORD(a[13]) && writable(WORD(a[13]),4)) WORD(WORD(a[13]))=4;
    } else if (!strcmp(n,"NtCreateThreadEx") && a[3]==~0u && readable(a[13],28)) {
        /* stack: start, argument, flags, zero bits, commit, reserve, attribute list */
        U sp=a[13],start=WORD(sp),list=WORD(sp+24);
        if (fetch(start&~1u) || nth>=MAX_THREADS || !writable(a[0],4)) return 0;
        U j=spawn_thread(start,WORD(sp+4),WORD(sp+20),WORD(sp+16),0);
        threads[j].state=WORD(sp+8)&1?SUSPENDED:RUNNING;
        threads[j].open=1;
        if (list && readable(list,4) && WORD(list)>=4 && WORD(list)<=4+16*8 && readable(list,WORD(list)))
            for (U e=list+4;e+16<=list+WORD(list);e+=16) {
                U attr=WORD(e),len=WORD(e+4),out=WORD(e+8);
                if (attr==0x10003 && len==8 && writable(out,8)) { WORD(out)=WORD(TEB+32); WORD(out+4)=WORD(threads[j].teb+36); }
                else if (attr==0x10004 && len==4 && writable(out,4)) WORD(out)=threads[j].teb;
                else fprintf(stderr,"thread attribute %x len %x ignored\n",attr,len);
            }
        WORD(a[0])=0x3000+4*j;
    } else if (generic && !strcmp(n,"NtAccessCheck") && readable(a[13],16) && writable(WORD(a[13]+8),4) && writable(WORD(a[13]+12),4)) {
        // Every client is LocalSystem: all requested access is granted (descriptors are not enforced).
        U sp=a[13],want=a[2],granted=(want&0x02000000)?0x1f01ffu:want;
        if (WORD(sp+4) && writable(WORD(sp+4),4)) WORD(WORD(sp+4))=WORD(WORD(sp+4))>=8?8:WORD(WORD(sp+4));
        if (WORD(sp) && WORD(sp+4) && writable(WORD(sp+4),4) && writable(WORD(sp),8)) memset(PTR(WORD(sp)),0,8);
        WORD(WORD(sp+8))=granted; WORD(WORD(sp+12))=0;
    } else if (generic && ((!strcmp(n,"NtAccessCheckByTypeAndAuditAlarm") && readable(a[13],48)) ||
                           (!strcmp(n,"NtAccessCheckAndAuditAlarm") && readable(a[13],28)))) {
        /* stack: descriptor, self SID, desired, audit type, flags, type list, length, mapping,
         * creation, *granted, *status, *generate on close. Same policy as NtAccessCheck; nothing is audited. */
        int typed=!strcmp(n,"NtAccessCheckByTypeAndAuditAlarm");
        U sp=a[13],want=WORD(sp+(typed?8:4)),map=WORD(sp+(typed?28:8));
        U outputs=sp+(typed?36:16);
        U granted=WORD(outputs),result=WORD(outputs+4),close=WORD(outputs+8);
        if (!writable(granted,4) || !writable(result,4) || !writable(close,1)) return 0;
        if (want&0x02000000) want=(want&~0x02000000u)|(map && readable(map,16)?WORD(map+12):0x1f01ffu); // GenericAll
        WORD(granted)=want; WORD(result)=0; *PTR(close)=0;
    } else if (generic && !strcmp(n,"NtCloseObjectAuditAlarm")) {
    } else if (generic && !strcmp(n,"NtAdjustPrivilegesToken") && (!a[13] || readable(a[13],8))) {
        // LocalSystem already holds its privileges. No previous state is reported as changed.
        U previous=a[13]?WORD(a[13]):0,length=a[13]?WORD(a[13]+4):0;
        if (previous && a[3]>=4 && writable(previous,4)) WORD(previous)=0;
        if (length && writable(length,4)) WORD(length)=4;
    } else if (!strcmp(n,"NtPrivilegeCheck") && a[0]==0x40 && readable(a[1],8) && WORD(a[1])<=64 &&
               writable(a[1],8+12*WORD(a[1])) && writable(a[2],1)) {
        for (U k=0;k<WORD(a[1]);k++) WORD(a[1]+16+12*k)|=0x80000000u; // used for access: LocalSystem holds them all
        *PTR(a[2])=1;
    } else if (!strcmp(n,"NtTerminateThread") && (a[0]==~1u || !a[0])) {
        if (threads[current].home) fac[threads[current].home-1].workers--;
        threads[current].state=FINISHED;
        if (generic && !current && !a[1]) {
            if (generic_pid==60) boot_observe(BOOT_LSA_END);
            if (generic_pid==52) boot_observe(BOOT_SCM_END);
        }
        fprintf(stderr,"P%u T%u exited %08x\n",WORD(TEB+32),current,a[1]);
    } else if (generic && !strcmp(n,"NtTerminateProcess") && !a[0]) {
        // RtlExitUserProcess still needs its calling thread for loader teardown.
        process_rundown=1;
        for (U j=0;j<nth;j++) if (j!=current) threads[j].state=FINISHED; // handle 0: every other thread
    } else if (generic && !strcmp(n,"NtSetInformationProcess") && a[0]==~0u && a[1]==54) {
        // lsass treats a failure of class 54 as fatal; nothing here depends on the setting.
    } else if (!strcmp(n,"NtDuplicateToken") && readable(a[13],8) && writable(WORD(a[13]+4),4)) {
        static U dups;
        WORD(WORD(a[13]+4))=TOKEN_DUP+4*(dups++%64);
    } else if (!strcmp(n,"NtSetSecurityObject") || !strcmp(n,"NtSetInformationToken")) {
        // Descriptors are not enforced: every client process is LocalSystem.
    } else if (!strcmp(n,"NtSetInformationThread") && a[0]==~1u && a[1]==5 && a[3]==4) {
        // Impersonating one's own LocalSystem token changes no rights, but the thread then has a token.
        check(readable(a[2],4),"impersonation token");
        U token=WORD(a[2]),slot=(token-CLIENT_TOKEN)/4;
        /* Restore the query-only identity captured by RPCSS. Never convert
           an identification handle into an impersonation token. */
        if (slot<256 && !(token&3) && client_tokens[slot].type==3 &&
            client_tokens[slot].client && (client_tokens[slot].access&8)) {
            identifying[current]=client_tokens[slot].client;
            epm_sender[current]=impersonating[current]=0;
            fprintf(stderr,"P%u restored query identity P%u\n",WORD(TEB+32),identifying[current]);
            a[0]=0; return 1;
        }
        if (slot<256 && client_tokens[slot].type>=3) { a[0]=0xc00000a5; return 1; }
        epm_sender[current]=identifying[current]=0;
        impersonating[current]=token?((slot<256 && client_tokens[slot].type==2 && client_tokens[slot].client)?client_tokens[slot].client:WORD(TEB+32)):0;
    } else if (generic && !strcmp(n,"NtConnectPort") && writable(a[0],4)) {
        // lsass connects to the kernel's Security Reference Monitor. There is no monitor behind it.
        char path[512];
        if (!guest_name(a[1],path)) return 0;
        if (strcasecmp(path,"\\SeRmCommandPort")) {
            if (a[3]) return 0;
            fprintf(stderr,"P%u unavailable LPC port %s\n",generic_pid,path);
            a[0]=0xc0000034; return 1;
        }
        WORD(a[0])=0x7000;
    } else if (generic && !strcmp(n,"NtOpenSymbolicLinkObject") && writable(a[0],4) && readable(a[2],24)) {
        // Only the system drive exists. LSA probes \DosDevices\A: to Z:.
        char path[512];
        if (!guest_name(WORD(a[2]+8),path) || strcasecmp(path,"\\DosDevices\\C:")) a[0]=0xc0000034;
        else { WORD(a[0])=0x7100; a[0]=0; }
        return 1;
    } else if (generic && !strcmp(n,"NtQuerySymbolicLinkObject") && a[0]==0x7100 && readable(a[1],8)) {
        const char *t="\\Device\\HarddiskVolume1";
        U len=2*strlen(t),p=WORD(a[1]+4),max=u16(PTR(a[1]+2));
        if (a[2]) { check(writable(a[2],4),"link length"); WORD(a[2])=len; }
        if (max<len) { a[0]=0xc0000023; return 1; }
        check(writable(p,len) && writable(a[1],2),"link target");
        for (U j=0;j<len;j++) PTR(p)[j]=j&1?0:t[j/2];
        *(uint16_t *)PTR(a[1])=len;
    } else if (generic && !strcmp(n,"NtClose") && a[0]==0x7100) {
    } else if (!strcmp(n,"NtQueryInformationProcess") && (a[1]==27 || a[1]==43) && (a[0]==~0u || app_pid || known_service_pid(a[0]-0x7f00) || (a[0]>=0x7f04 && a[0]<=0x7f3c))) {
        // ProcessImageFileName of a guest process, for LSA audit records.
        U pid=a[0]==~0u?WORD(TEB+32):app_pid?app_pid:a[0]-0x7f00;
        const char *image=pid==4?"":pid==44?"wininit.exe":pid==52?"services.exe":pid==60?"lsass.exe":pid==MOBILEUI_PID?"MobileUI.exe":pid>=68?"svchost.exe":NULL;
        if (!image) return 0;
        char t[544];
        if (a[1]==43 && known_app_pid(pid)) snprintf(t,sizeof t,"C:\\%s",session->apps[(pid-APP_PID_BASE)/8].image);
        else if (a[1]==43) snprintf(t,sizeof t,"%s%s",*image?"C:\\Windows\\System32\\":"",image);
        else if (known_app_pid(pid)) snprintf(t,sizeof t,"\\Device\\HarddiskVolume1\\%s",session->apps[(pid-APP_PID_BASE)/8].image);
        else snprintf(t,sizeof t,"%s%s",*image?"\\Device\\HarddiskVolume1\\Windows\\System32\\":"",image); // System has no image
        U len=2*strlen(t),need=8+len+2;
        if (a[13] && readable(a[13],4) && WORD(a[13])) { check(writable(WORD(a[13]),4),"name length"); WORD(WORD(a[13]))=need; }
        if (a[3]<need) { a[0]=0xc0000004; return 1; }
        check(writable(a[2],need),"image name");
        WORD(a[2])=len|((len+2)<<16); WORD(a[2]+4)=a[2]+8;
        memset(PTR(a[2]+8),0,len+2);
        for (U j=0;t[j];j++) PTR(a[2]+8)[2*j]=t[j];
    } else if (generic && !strcmp(n,"NtRequestWaitReplyPort") && a[0]==0x7000 && readable(a[1],24) && writable(a[2],28)) {
        // A command to the monitor (audit settings). Reply STATUS_SUCCESS: nothing is audited.
        U head[6];
        memcpy(head,PTR(a[1]),24);
        head[0]=4|(28u<<16); head[1]=(head[1]&~0xffffu)|2; // LPC_REPLY
        memcpy(PTR(a[2]),head,24); WORD(a[2]+24)=0;
    } else if (generic && generic_pid==60 && !strcmp(n,"NtListenPort") && writable(a[1],24)) {
        // The kernel is the only client of SeLsaCommandPort: report its connection (pid 4).
        U msg[6]={24u<<16,10,4,8,1,0};
        memcpy(PTR(a[1]),msg,sizeof msg);
    } else if (generic && generic_pid==60 && !strcmp(n,"NtAcceptConnectPort") && writable(a[0],4)) {
        WORD(a[0])=0x7004;
    } else if (generic && !strcmp(n,"NtCompleteConnectPort") && a[0]==0x7004) {
    } else if (generic && !strcmp(n,"NtReplyWaitReceivePort") && (a[0]&~15u)==0x7000) {
        threads[current].state=WAIT_ALPC; threads[current].wait=a[0]; // the kernel sends no commands: block
    } else return 0;
    a[0]=0;
    return 1;
}

