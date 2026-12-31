/* Experimental WP8 NT process bootstrap, RM820. Trusted firmware only.
 * The host is a dedicated AArch64 process. All guest pointers are 32-bit.
 * Never forward an NT syscall to the host Linux syscall table.
 */
#define _GNU_SOURCE
#include "a32jit.h"
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <signal.h>
#include <sys/socket.h>
#include <time.h>
#include <sys/random.h>

typedef uint32_t U;
typedef uint8_t B;
#define PTR(x) ((B *)(uintptr_t)(x))
#define WORD(x) (*(U *)PTR(x))
#define STACK 0x30000000u
#define TOP (STACK + 0x100000)
#define ENV 0x7ff00000u
#define PEB (ENV + 0x8000)
#define TEB (ENV + 0xc000)
#define SHARED 0x7ffe0000u
#define RETURN 0x10000u

static void check(int ok, const char *msg) {
    if (!ok) { fprintf(stderr,"WP8: %s\n",msg); exit(2); }
}
static B *map(U addr, U size) {
    check(addr >= 65536 && addr < 0x80000000u && size && size <= 0x80000000u-addr,"address range");
    void *p=mmap(PTR(addr),size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    check(p==PTR(addr),"guest address unavailable");
    return p;
}
static U u32(const B *p) { U v; memcpy(&v,p,4); return v; }
static U u16(const B *p) { return p[0]|p[1]<<8; }
typedef struct { B *base; U size,entry,exp,expSize,imp,impSize; } Image;
static Image nt,sm;
static U ntprot[8192],smprot[8192];
static B *at(Image i,U r,U len) {
    check(r<=i.size && len<=i.size-r,"invalid PE offset");
    return i.base+r;
}
static char *str(Image i,U r) {
    B *p=at(i,r,1);
    check(memchr(p,0,i.size-r)!=NULL,"unterminated PE name");
    return (char *)p;
}
#include "mainos.h"
static Image layout_image(B *b,U n,int guest) {
    check(n>=512,"short PE");
    U off=u32(b+60);
    check(u16(b)==0x5a4d && off<=n-248,"DOS header");
    B *p=b+off,*h=p+24;
    check(u32(p)==0x4550 && (!guest || u16(p+4)==0x1c4) && u16(p+20)==224 &&
          u16(h)==0x10b && u32(h+92)>=2,"expected ARMNT PE32");
    U count=u16(p+6),hdr=u32(h+60),base=u32(h+28),size=u32(h+56);
    check(count && off+248+40*count<=hdr && hdr<=n && hdr<=size &&
          size<=32*1024*1024 && !(base&65535),"PE layout");
    Image i={guest?map(base,size):calloc(1,size),size,u32(h+16),u32(h+96),u32(h+100),u32(h+104),u32(h+108)};
    check(i.base!=NULL && !(size&4095),"PE allocation");
    memcpy(i.base,b,hdr);
    for (U j=0;j<count;j++) {
        B *s=h+224+40*j;
        U va=u32(s+12),len=u32(s+16),file=u32(s+20);
        check(va>=hdr && file<=n && len<=n-file,"PE section");
        at(i,va,u32(s+8));
        memcpy(at(i,va,len),b+file,len);
    }
    return i;
}
static Image load(const char *name) {
    U n;
    B *b=read_system(name,&n);
    Image i=layout_image(b,n,1);
    U base=(U)(uintptr_t)i.base,size=i.size;
    free(b);
    fprintf(stderr,"%s mapped %08x + %x\n",name,base,size);
    return i;
}
static const char *svc[1024];
// Decode the build's Nt exports once. ARMNT services use mov/movw r12,
// svc #1, bx lr. Named lookups also return Thumb-tagged function pointers.
static U lookup(const char *want) {
    B *d=at(nt,nt.exp,40);
    U count=u32(d+24),nf=u32(d+20);
    check(count<=65536 && nf<=65536,"export count");
    B *names=at(nt,u32(d+32),4*count),*ord=at(nt,u32(d+36),2*count);
    B *func=at(nt,u32(d+28),4*nf);
    for (U j=0;j<count;j++) {
        char *name=str(nt,u32(names+4*j));
        if (want && strcmp(want,name)) continue;
        U idx=u16(ord+2*j);
        check(idx<nf,"export ordinal");
        U r=u32(func+4*idx);
        if (want) {
            check(r && !(r>=nt.exp && r-nt.exp<nt.expSize),"forwarded export");
            return (U)(uintptr_t)at(nt,r,1);
        }
        if (strncmp(name,"Nt",2) || !(r&1)) continue;
        B *code=at(nt,r-1,8);
        if (u32(code+4)!=0x4770df01) continue;
        U id=code[2];
        if (u16(code)==0xf44f && (code[3]&0x8f)==12) {
            U rotation=16+((code[3]>>4)<<1)+(id>>7);
            id=(128|(id&127))<<(32-rotation);
        } else if (u16(code)==0xf04f && code[3]==12) {}
        else if ((u16(code)&0xfff0)==0xf240 && (code[3]&0x8f)==12)
            id|=(code[3]&0x70)<<4;
        else continue;
        if (id<1024) {
            check(!svc[id],"duplicate syscall number");
            svc[id]=name;
        }
    }
    check(!want,want);
    return 0;
}
static void bind_imports(void) {
    B *d=at(sm,sm.imp,40);
    check(sm.impSize>=40 && !u32(d+20) && !strcasecmp(str(sm,u32(d+12)),"ntdll.dll"),"unexpected imports");
    U src=u32(d),dst=u32(d+16);
    check(src && dst && src<sm.size && dst<sm.size,"import table");
    U j=0;
    for (;;j+=4) {
        U r=u32(at(sm,src+j,4));
        if (!r) break;
        check(r<sm.size,"ordinal import");
        U addr=lookup(str(sm,r+2));
        memcpy(at(sm,dst+j,4),&addr,4);
    }
    fprintf(stderr,"bound %u imports\n",j/4);
}

static U privileges[64];
static U cookie,critical,thread_critical,priority,token_access,token_client,completion,token_refs;
static Jit *jit;
static int worker_test;
static U gfx_code; /* test-only guest drawing routine for --gfx-test */
static int view_access(U addr,U size,U mode);
static A32State *watched_cpu;
static void watch_pc(U pc) { // debug: WP8_WATCH=addr,addr,... reports when a block is first translated there
    static U watch_pid,lo,hi;
    static int initialized;
    if (!initialized) {
        const char *opt=getenv("WP8_BLOCKS");
        if (opt) sscanf(opt,"%u,%x,%x",&watch_pid,&lo,&hi);
        initialized=1;
    }
    if (pc>=lo && pc<hi && WORD(TEB+32)==watch_pid && watched_cpu) {
        U *r=watched_cpu->r;
        fprintf(stderr,"BLOCK %08x %08x %08x %08x %08x %08x %08x %08x %08x lr=%08x\n",
                pc,r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],r[14]);
    }
    static U list[16]; static int n=-1;
    if (n<0) { n=0; char *e=getenv("WP8_WATCH"); while (e && *e && n<16) { list[n++]=strtoul(e,&e,16); if (*e==',') e++; } }
    for (int i=0;i<n;i++) if (watched_cpu && (pc&~1u)==(list[i]&~1u)) {
        U *r=watched_cpu->r;
        fprintf(stderr,"WATCH P%u reached %08x r0..7 %08x %08x %08x %08x %08x %08x %08x %08x lr=%08x\n",
                WORD(TEB+32),pc,r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],r[14]);
    }
}
static int fetch(U pc) {
    watch_pc(pc);
    if (worker_test && pc==0x22000000u) return 0;
    if (pc==RETURN) return A32_EXIT_KTRAP;
    if (gfx_code && pc-gfx_code<16) return 0;
    U nr=pc-(U)(uintptr_t)nt.base,sr=pc-(U)(uintptr_t)sm.base;
    if ((nr<nt.size && ntprot[nr>>12]==0x20) ||
        (sr<sm.size && smprot[sr>>12]==0x20)) return 0;
    return view_access(pc,2,0x20)?0:A32_EXIT_PREFETCH;
}
static void fault(int sig,siginfo_t *info,void *ctx) {
    ucontext_t *uc=ctx;
    U pc=a32jit_host_to_guest(jit,(void *)uc->uc_mcontext.pc,NULL);
    fprintf(stderr,"fault %d at %p guest pc=%08x lr=%08x\n",sig,info->si_addr,pc,(U)uc->uc_mcontext.regs[14]);
    _exit(3);
}
// Reflect guest page permissions without making ARM32 bytes host-executable.
static void protect_image(Image i,U *prot) {
    B *pe=i.base+u32(i.base+60);
    check(!(i.size&4095),"alignment");
    for (U j=0;j<i.size/4096;j++) prot[j]=2;
    for (U j=0;j<u16(pe+6);j++) {
        B *s=pe+248+40*j;
        U va=u32(s+12),end=va+u32(s+8),flags=u32(s+36);
        for (U k=va;k<end;k+=4096)
            prot[k>>12]=(flags&0x80000000)?4:(flags&0x20000000)?0x20:2;
    }
    for (U j=0;j<i.size/4096;j++)
        if (prot[j]!=4) check(!mprotect(i.base+4096*j,4096,PROT_READ),"section protection");
}
static int image_data(Image i,U p,U size) {
    U r=p-(U)(uintptr_t)i.base;
    if (r>=i.size || size>i.size-r) return 0;
    B *pe=i.base+u32(i.base+60);
    for (U j=0;j<u16(pe+6);j++) {
        B *s=pe+248+40*j;
        U n=u32(s+8);
        if ((u32(s+36)&0x80000000) && n>=size && r-u32(s+12)<=n-size) return 1;
    }
    return 0;
}
#include "section_access.h"
#define VM_END 0x1f000000u
typedef struct { U base,size,mapped,sec_id,cow; } Region;
static Region regions[256];
#define VM_START 0x10000000u
static U csr_base,csr_size;
static B committed[(VM_END-VM_START)/4096];
static int vm_access(U p,U size,U mask) {
    if (p<VM_START || p>=VM_END || !size || size>VM_END-p) return 0;
    for (U i=(p-VM_START)>>12;i<=(p-VM_START+size-1)>>12;i++) if (!(committed[i]&mask)) return 0;
    return 1;
}
static U next_vm=0x11000000,nregions;
/* Reuse 64K-aligned holes left by MEM_RELEASE and unmap. Keep the
 * high-water mark for unrelated kernel allocations. */
static U vm_gap(U bytes) {
    U base=0x11000000;
    while (base<VM_END && bytes<=VM_END-base) {
        U next=base;
        for (U i=0;i<nregions;i++) {
            Region *v=regions+i;
            if (v->base>=base+bytes || v->base+v->size<=base) continue;
            U end=(v->base+v->size+65535)&~65535u;
            if (end>next) next=end;
        }
        if (next==base) return base;
        base=next;
    }
    return 0;
}
static int region(U addr,U size) {
    for (U j=0;j<nregions;j++)
        if (size<=regions[j].size && addr-regions[j].base<=regions[j].size-size) return 1;
    return 0;
}
static int writable(U p,U size);
static int readable(U p,U size);
#include "trace_provider.h"
#include "workers.h"
static int reply_access(U addr,U len);
#include "alpc_views.h"
static int writable(U p,U size) {
    if (av_access(p,size)) return 1;
    if (reply_access(p,size)) return 1;
    for (U i=1;i<nth;i++) if (size<=65536 && (p-threads[i].stack<=threads[i].stack_size-size || p-threads[i].teb<=65536-size)) return 1;
    return size<=65536 && (p-STACK<=TOP-STACK-size || p-ENV<=65536-size || image_data(nt,p,size) || image_data(sm,p,size) || view_access(p,size,4) || (p-csr_base>=csr_size && vm_access(p,size,4|8)) || (p>=0x21000000 && region(p,size)));
}
#include "registry.h"
#include "boot_events.h"
static uint64_t system_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME,&ts);
    return (ts.tv_sec+11644473600LL)*10000000+ts.tv_nsec/100;
}
static U casing_size,locale_base;
static void unicode(U field,U buffer,const char *s);
#include "objects.h"
#include "process.h"
#include "data_fs.h"
#include "sync.h"
#include "class_input.h"
#include "topology.h"
#include "guest_apc.h"
#include <sys/resource.h>
static uint64_t launch_ticks;
static U console_host;
#include "basic.h"
#include "alpc.h"
#include "cm_device.h"
#include "guest_replies.h"
#include "volatile_files.h"
#include "afd.h"
#include "uuid_service.h"
// The first four arguments are in r0..r3. Further arguments are on
// the guest stack. After SVC, the JIT has already advanced past the trap.
#include "kernel_guest.h"
#include "gfx.h"
static U invoke(U fn,U arg,U arg1) {
    current=0;
    threads[0]=(Thread){.context=ENV+0x4000,.teb=TEB,.stack=STACK};
    A32State *cpu=&threads[0].cpu;
    cpu->tpidrurw=TEB;
    cpu->r[0]=arg; cpu->r[1]=arg1;
    cpu->r[13]=TOP-0x100; cpu->r[14]=RETURN|1; cpu->r[15]=fn&~1u; cpu->thumb=fn&1;
    for (long step=0;step<(wininit?20000000:8192);step++) {
        if (worker_test && WORD(RESULT) && threads[0].state==FINISHED && threads[1].state==WAIT_PORT) {
            check(WORD(RESULT)==threads[1].teb,"callback TEB");
            fprintf(stderr,"worker callback OK\n");
            exit(0);
        }
        if (step) schedule();
        cpu=&threads[current].cpu;
        watched_cpu=cpu;
        refresh_clock(session->boot_mono_ns,mono_ns(),system_time());
        int why=a32jit_run(jit,cpu);
        if (why==A32_EXIT_KTRAP && (cpu->r[15]&~1u)==RETURN) {
            if (worker_test && fn==(lookup("LdrInitializeThunk"))) {
                fprintf(stderr,"test return thread=%u status=%x result=%x\n",current,cpu->r[0],WORD(RESULT));
                check(!current && !cpu->r[0],"TpSimpleTryPost");
                threads[0].state=FINISHED;
                continue;
            }
            return cpu->r[0];
        }
        // WP8 ARM uses a dedicated undefined instruction for the counter.
        if (why==A32_EXIT_UNDEF && cpu->exit_info==0xdefa && cpu->thumb &&
            (cpu->r[15]|1u)==lookup("ReadTimeStampCounter")) {
            uint64_t ticks=mono_ns()/100;
            cpu->r[0]=(U)ticks; cpu->r[1]=ticks>>32;
            cpu->r[15]+=2;
            continue;
        }
        U id=cpu->r[12];
        if (why==A32_EXIT_SVC && cpu->exit_info==1 && id>=GFX_FIRST_ID) {
            const char *g=gfx_name(id);
            if (g) {
                U arg=cpu->r[0];
                if (gfx_call(g,cpu->r)) {
                    fprintf(stderr,"P%u T%u %s[%x] %08x -> %08x\n",WORD(TEB+32),current,g,id,arg,cpu->r[0]);
                    continue;
                }
                fprintf(stderr,"P%u unimplemented win32k request: %s\n",WORD(TEB+32),g);
            }
        }
        if (why!=A32_EXIT_SVC || cpu->exit_info!=1 || id>=1024 || !svc[id]) {
            fprintf(stderr,"P%u stop reason=%d info=%x pc=%08x ip=%x lr=%08x\n",WORD(TEB+32),why,cpu->exit_info,cpu->r[15],id,cpu->r[14]); if (cpu->r[14]>0x10000) { fprintf(stderr,"code at lr-8:"); for (int k=-8;k<8;k+=2) fprintf(stderr," %04x",*(unsigned short*)PTR((cpu->r[14]&~1u)+k)); fprintf(stderr,"\n"); }
            exit(4);
        }
        const char *n=svc[id];
        if (!strcmp(n,"NtUnmapViewOfSectionEx") && !cpu->r[2]) n="NtUnmapViewOfSection";
        U *a=cpu->r;
        fprintf(stderr,"P%u T%u %s[%x] %08x %08x %08x %08x lr=%08x\n",WORD(TEB+32),current,n,id,a[0],a[1],a[2],a[3],a[14]);
        if (a[0]==0x86 && !strcmp(n,"NtSetSystemInformation") && a[2]==20 && readable(a[1],20)) {
            U info=a[1],len=WORD(info+8);
            fprintf(stderr,"P%u policy request version %u input %u output %u\n",WORD(TEB+32),WORD(info+16),len,WORD(info+12));
        }
        if (!strcmp(n,"NtQueryInformationProcess") && a[0]==~0u && a[1]==52 && readable(a[2],8))
            fprintf(stderr,"P%u mitigation query %u\n",WORD(TEB+32),WORD(a[2]));
        if (getenv("WP8_FRAMES") && (!strcmp(n,"NtTraceEvent") || (!strcmp(n,"NtTerminateProcess") && a[1]==0xc0000374))) {
            U fp=a[11];
            fprintf(stderr,"P%u frames",WORD(TEB+32));
            for (U k=0;k<32 && readable(fp,8);k++) {
                fprintf(stderr," %08x",WORD(fp+4));
                if (WORD(fp)<=fp) break;
                fp=WORD(fp);
            }
            fprintf(stderr,"\n");
        }
        if (getenv("WP8_STACK") && !strcmp(n,getenv("WP8_STACK"))) { // debug: code-looking words on the guest stack
            fprintf(stderr,"  stack:"); U sp=cpu->r[13];
            for (U k=0;k<160 && readable(sp+4*k,4);k++) { U v=WORD(sp+4*k); if ((v>=0x400000 && v<0x480000) || (v>=0x10000000 && v<0x100a0000) || (v>=0x4ef00000 && v<0x4f200000)) fprintf(stderr," %x@+%x",v,4*k); }
            fprintf(stderr,"\n");
        }
        if ((!strncmp(n,"NtOpen",6) || !strncmp(n,"NtCreate",8)) && readable(a[2],24) && WORD(a[2])==24) {

            char path[512];
            if (guest_name(WORD(a[2]+8),path)) fprintf(stderr,"  object %s\n",path);
        }
        if (!strncmp(n,"NtAlpcConnectPort",17)) {
            char path[512]; U p=n[17]=='E'?a[1]:0;
            if (p && readable(p,24) && guest_name(WORD(p+8),path)) fprintf(stderr,"  port %s\n",path);
            else if (!p && guest_name(a[1],path)) fprintf(stderr,"  port %s\n",path);
        }
        if (!strcmp(n,"NtLoadDriver")) {
            char driver[512];
            if (guest_name(a[0],driver)) fprintf(stderr,"driver request %s\n",driver);
        }
        if (generic && anonymous_call(n,a)) continue;
        pipes_complete();
        if (!strcmp(n,"NtPowerInformation") && a[0]==0x42 && !a[1] && !a[2] &&
            readable(a[13],4) && WORD(a[13])==1 && writable(a[3],1)) {
            *PTR(a[3])=0; /* no connected standby */
            a[0]=0; continue;
        }
        if (!strcmp(n,"NtSetSystemInformation") && kernel_forward(a)) continue;
        if (class_input_call(n,a) || uuid_call(n,a) || (generic && (afd_call(n,a) || data_fs_call(n,a) || volatile_file_call(n,a))) || power_notification(n,a) || reply_call(n,a) || cm_device_call(n,a) || trace_provider_call(n,a) || apc_call(n,a) || sync_call(n,a) || alpc_call(n,a) || basic_call(n,a) || pipe_call(n,a) || image_call(n,a) || process_call(n,a) || pool_call(n,a) || object_call(n,a)) {
            if (getenv("WP8_RET")) fprintf(stderr,"  => %08x\n",a[0]);
            continue;
        }
        if (!strcmp(n,"NtQuerySystemTime") && writable(a[0],8)) {
            uint64_t ticks=system_time();
            memcpy(PTR(a[0]),&ticks,8);
            a[0]=0;
        } else if (!strcmp(n,"NtQueryPerformanceCounter")) {
            uint64_t ticks=mono_ns()/100, freq=GUEST_QPC_HZ;
            check(writable(a[0],8) && (!a[1] || writable(a[1],8)),"counter buffer");
            memcpy(PTR(a[0]),&ticks,8);
            if (a[1]) memcpy(PTR(a[1]),&freq,8);
            a[0]=0;
        } else if (!strcmp(n,"NtQueryInformationProcess") && a[0]==~0u && a[1]==36) {
            check(a[3]==4 && writable(a[2],4),"ProcessCookie");
            WORD(a[2])=cookie;
            a[0]=0;
        } else if (!strcmp(n,"NtCreateKey")) {
            check(writable(a[13],12),"create key stack");
            a[0]=create_key(a[0],a[2],WORD(a[13]+8),a[1]);
        } else if (!strcmp(n,"NtDeleteKey") && key_handle(a[0])) {
            a[0]=delete_key(*key_handle(a[0]));
        } else if ((!strcmp(n,"NtFlushKey") || !strcmp(n,"NtSetInformationKey")) && key_handle(a[0])) {
            a[0]=0; // page-cache backed overlay; last-write time is not tracked
        } else if (!strcmp(n,"NtInitializeRegistry") && !a[0] && (boot_phase==1 || (boot_phase==0 && session->persistent && WORD(TEB+32)==4))) {
            check(hives[0].data && hives[1].data,"registry not mounted");
            boot_phase=2;
            a[0]=0;
        } else if (!strcmp(n,"NtOpenKey") || (!strcmp(n,"NtOpenKeyEx") && !a[3])) {
            a[0]=open_key(a[0],a[2],a[1]);
        } else if (!strcmp(n,"NtQuerySecurityObject") && a[1]==4 && key_handle(a[0])) {
            a[0]=query_key_dacl(key_handle(a[0]),a[2],a[3],a[13]);
        } else if ((!strcmp(n,"NtDeleteValueKey") || !strcmp(n,"NtSetValueKey")) && key_handle(a[0])) {
            a[0]=change_value(*key_handle(a[0]),a,n[2]=='D');
        } else if (!strcmp(n,"NtClose") && key_handle(a[0])) {
            key_handle(a[0])->nk=NULL; a[0]=0;
        } else if (!strcmp(n,"NtEnumerateKey") && !a[2] && key_handle(a[0])) {
            a[0]=enumerate_key(*key_handle(a[0]),a);
        } else if (!strcmp(n,"NtQueryMultipleValueKey") && key_handle(a[0])) {
            a[0]=query_many(*key_handle(a[0]),a);
        } else if ((!strcmp(n,"NtEnumerateValueKey") || !strcmp(n,"NtQueryValueKey")) && key_handle(a[0])) {
            a[0]=query_value(*key_handle(a[0]),a,n[2]=='E');
        } else if (!strcmp(n,"NtGetMUIRegistryInfo")) {
            a[0]=0xc0000002; // STATUS_NOT_IMPLEMENTED: no MUI registry state yet, callers fall back to the base language
        } else if (!strcmp(n,"NtQueryLicenseValue")) {
            char lic[256];
            fprintf(stderr,"license value %s\n",guest_name(a[0],lic)?lic:"?");
            a[0]=0xc0000034; // no licensing data: STATUS_OBJECT_NAME_NOT_FOUND
        } else if (!strcmp(n,"NtIsUILanguageComitted")) {
            a[0]=0; // the stock UI language is treated as committed
        } else if (!strcmp(n,"NtQueryInstallUILanguage") || !strcmp(n,"NtQueryDefaultUILanguage")) {
            check(writable(a[0],2),"UI language");
            *(unsigned short *)PTR(a[0])=0x409; // en-US, matching the locale.nls mapped at startup
            a[0]=0;
        } else if (!strcmp(n,"NtMapCMFModule")) {
            a[0]=0xc0000225; // STATUS_NOT_FOUND: no code-mapped-file cache is present
        } else if (!strcmp(n,"NtQueryKey") && key_handle(a[0])) {
            a[0]=query_key(*key_handle(a[0]),a);
        } else if (!strcmp(n,"NtQuerySystemInformation") && !a[0]) {
            U basic[11]={0,156250,4096,262144,0,262143,65536,65536,0x7ffeffff,1,1};
            check(a[2]>=sizeof basic && writable(a[1],sizeof basic),"SystemBasicInformation");
            memcpy(PTR(a[1]),basic,sizeof basic);
            if (a[3]) {
                check(writable(a[3],4),"return size");
                WORD(a[3])=sizeof basic;
            }
            a[0]=0;
        } else if (!strcmp(n,"NtAllocateVirtualMemory") && a[0]==~0u && !a[2]) {
            check(writable(a[1],4) && writable(a[3],4) && writable(a[13],8),"VM args");
            U addr=WORD(a[1]),len=WORD(a[3]),flags=WORD(a[13]),prot=WORD(a[13]+4);
            fprintf(stderr,"  VM %08x +%x flags=%x prot=%x\n",addr,len,flags,prot);
            /* The primary stack is fully committed. Keep a no-access guard below it. */
            if (flags==0x1000 && prot==0x104 && len==8192 && addr==STACK-8192) {
                static int guarded;
                if (!guarded) {
                    void *guard=mmap(PTR(addr),len,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
                    guarded=guard==PTR(addr);
                    if (!guarded && guard!=MAP_FAILED) munmap(guard,len);
                }
                a[0]=guarded?0:0xc0000018; continue;
            }
            check(len && len<=0x4000000 && (prot==4 || prot==1 || prot==2 || prot==0x20 || prot==0x40) && (flags&0x3000),"VM request");
            U base=addr&~4095u;
            len=(len+(addr-base)+4095)&~4095u;
            if (!addr) {
                base=next_vm;
                if (base>=VM_END || len>VM_END-base) base=vm_gap(len);
                if (!base || nregions>=256) { a[0]=0xc0000017; continue; }
                if (base+len>next_vm) next_vm=(base+len+65535)&~65535u;
                map(base,len);
                check(nregions<256,"region limit");
                regions[nregions++]=(Region){base,len};
            }
            check(region(base,len),"VM address");
            int hp=(flags&0x1000) ? ((prot==4 || prot==0x40) ? PROT_READ|PROT_WRITE : (prot==2 || prot==0x20) ? PROT_READ : PROT_NONE) : PROT_NONE;
            check(!mprotect(PTR(base),len,hp),"VM protection");
            if (base>=VM_START && base<VM_END) memset(committed+((base-VM_START)>>12),(flags&0x1000)?prot:0,len>>12);
            if (flags&0x1000) {
                U sid=0,off=0;
                for (U j=0;j<nregions;j++) if (regions[j].sec_id && len<=regions[j].size && base-regions[j].base<=regions[j].size-len) { sid=regions[j].sec_id; off=base-regions[j].base; break; }
                if (sid) for (U j=0;j<nregions;j++) if (regions[j].sec_id==sid && regions[j].base+off!=base && off+len<=regions[j].size) {
                    U sb=regions[j].base+off;
                    mprotect(PTR(sb),len,hp);
                    if (sb>=VM_START && sb<VM_END) memset(committed+((sb-VM_START)>>12),prot,len>>12);
                }
            }
            WORD(a[1])=base; WORD(a[3])=len;
            a[0]=0;
        } else if (!strcmp(n,"NtFreeVirtualMemory") && a[0]==~0u && a[3]==0x4000) {
            check(writable(a[1],4) && writable(a[2],4),"decommit args");
            U addr=WORD(a[1]),len=WORD(a[2]);
            /* A zero size at the allocation base decommits the entire
               reservation. Otherwise include every page touched by the range. */
            U base=addr&~4095u;
            if (!len) {
                for (U j=0;j<nregions;j++)
                    if (addr==regions[j].base && !regions[j].sec_id) { len=regions[j].size; break; }
            }
            if (addr<VM_START || addr>=VM_END || !len || len>VM_END-addr) a[0]=0xc000001a;
            else {
                len=((addr+len+4095u)&~4095u)-base;
                if (!region(base,len)) a[0]=0xc000001a;
                else if (madvise(PTR(base),len,MADV_DONTNEED) || mprotect(PTR(base),len,PROT_NONE)) a[0]=0xc0000001;
                else {
                    memset(committed+((base-VM_START)>>12),0,len>>12);
                    WORD(a[1])=base; WORD(a[2])=len;
                    a[0]=0;
                }
            }
            if (a[0]) fprintf(stderr,"P%u decommit %x/%x status=%x\n",generic_pid,addr,len,a[0]);
        } else if (!strcmp(n,"NtFreeVirtualMemory") && a[0]==~0u && a[3]==0x8000) {
            check(writable(a[1],4) && writable(a[2],4) ,"MEM_RELEASE args");
            U j=0;
            while (j<nregions && regions[j].base!=WORD(a[1])) j++;
            if (j==nregions) {
                fprintf(stderr,"  unknown release %x +%x\n",WORD(a[1]),WORD(a[2]));
                a[0]=0xc00000a0;
                continue;
            }
            Region r=regions[j];
            fprintf(stderr,"  release %x +%x of %x\n",r.base,WORD(a[2]),r.size);
            if (WORD(a[2])) {
                check(WORD(a[2])<=r.size && !(WORD(a[2])&4095),"release size");
                r.size=WORD(a[2]);
            }
            WORD(a[2])=r.size;
            munmap(PTR(r.base),r.size);
            if (r.base>=VM_START && r.base<VM_END) memset(committed+((r.base-VM_START)>>12),0,r.size>>12);
            regions[j].base+=r.size;
            regions[j].size-=r.size;
            if (!regions[j].size) regions[j]=regions[--nregions];
            a[0]=0;
        } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==55) {
            check(a[2]==264 && writable(a[1],264) && (!a[3] || writable(a[3],4)),"NUMA map");
            memset(PTR(a[1]),0,264);
            WORD(a[1]+8)=1;
            if (a[3]) WORD(a[3])=264;
            a[0]=0;
        } else if (!strcmp(n,"NtTestAlert")) {
            a[0]=0; // currently deliver at alertable delays
        } else if (!strcmp(n,"NtOpenDirectoryObject")) {
            a[0]=0xc0000034;
        } else if (!strcmp(n,"NtQueryVirtualMemory") && a[0]==~0u && !a[2] &&
                   a[1]>=VM_START && a[1]<VM_END && region(a[1],1)) {
            U page=a[1]&~4095u,j=0;
            while (j<nregions && page-regions[j].base>=regions[j].size) j++;
            check(j<nregions && readable(a[13],8),"memory basic arguments");
            Region r=regions[j];
            U end=page+4096,used=committed[(page-VM_START)>>12];
            while (end<r.base+r.size && committed[(end-VM_START)>>12]==used) end+=4096;
            U info[]={page,r.base,r.cow?2u:4u,end-page,used?0x1000:0x2000,used,r.mapped?0x40000:0x20000};
            U ret=WORD(a[13]+4);
            if (WORD(a[13])<sizeof info) { a[0]=0xc0000004; continue; }
            check(writable(a[3],sizeof info),"memory basic output");
            memcpy(PTR(a[3]),info,sizeof info);
            if (ret) { check(writable(ret,4),"memory basic length"); WORD(ret)=sizeof info; }
            a[0]=0;
        } else if (!strcmp(n,"NtQueryVirtualMemory") && a[0]==~0u && a[2]==3 && a[1]>=VM_START && a[1]<VM_END &&
                   region(a[1],1) && !view_at(a[1])) {
            // Data view (file or memory section). Same layout as the image answer below, with no image flag.
            U j=0;
            while (j<nregions && a[1]-regions[j].base>=regions[j].size) j++;
            check(j<nregions && writable(a[13],8),"data region query");
            U len=WORD(a[13]),ret=WORD(a[13]+4);
            check(len>=16 && len<=32 && writable(a[3],len),"data region output");
            U info[8]={regions[j].base,regions[j].mapped?2:4,0,regions[j].size,regions[j].size};
            memcpy(PTR(a[3]),info,len);
            if (ret) { check(writable(ret,4),"data region result"); WORD(ret)=len; }
            a[0]=0;
        } else if (!strcmp(n,"NtQueryVirtualMemory") && a[0]==~0u && a[2]==3) {
            View *v=view_at(a[1]);
            Image i=v?v->image:a[1]-(U)(uintptr_t)nt.base<nt.size?nt:sm;
            check(a[1]-(U)(uintptr_t)i.base<i.size && writable(a[13],8),"region query");
            U len=WORD(a[13]),ret=WORD(a[13]+4);
            fprintf(stderr,"region len=%x ret=%x\n",len,ret);
            check(len>=16 && len<=32 && writable(a[3],len),"region output");
            U info[8]={(U)(uintptr_t)i.base,0x80,0x1000000,i.size,0};
            memcpy(PTR(a[3]),info,len);
            if (ret) {check(writable(ret,4),"region result"); WORD(ret)=len;}
            a[0]=0;
        } else if (!strcmp(n,"NtOpenFile")) {
            char file[512];
            const char prefix[]="\\??\\C:\\Windows\\System32\\";
            if (readable(a[2],24) && guest_name(WORD(a[2]+8),file) &&
                ((WORD(a[2]+4)-0xd00)/4<system_handles ||
                 (!WORD(a[2]+4) && !strncasecmp(file,prefix,sizeof prefix-1)))) {
                if (!WORD(a[2]+4)) memmove(file,file+sizeof prefix-1,strlen(file+sizeof prefix-1)+1);
                U j=0;
                if (!strcasecmp(file,"wp8umd.dll")) j=WP8UMD_RECORD;
                else {
                    for (;j<records;j++) if (mft[j*1024] && attribute(mft+j*1024,0x30,system32,file)) break;
                    if (j==records) { a[0]=0xc0000034; continue; }
                }
                U slot=0;
                while (slot<nfiles && files[slot]) slot++;
                if (slot==nfiles) { check(nfiles<128,"System32 handle"); nfiles++; }
                check(writable(a[0],4) && writable(a[3],8),"System32 handle");
                strcpy(file_names[slot],file);
                files[slot]=j;
                WORD(a[0])=0xe00+4*slot;
                WORD(a[3])=0; WORD(a[3]+4)=1;
                a[0]=0; continue;
            }
            a[0]=0xc0000034;
        } else if (!strcmp(n,"NtProtectVirtualMemory") && a[0]==~0u) {
            check(writable(a[1],4) && writable(a[2],4) && writable(a[13],4),"protect args");
            U start=WORD(a[1]),len=WORD(a[2]),old=WORD(a[13]);
            if (start>=VM_START && start<VM_END && len && len<=VM_END-start && region(start,len) && !view_at(start)) {
                U base=start&~4095u,end=(start+len+4095)&~4095u;
                B *pages=committed+((base-VM_START)>>12);
                int cow=0;
                for (U j=0;j<nregions;j++) if (regions[j].cow && base-regions[j].base<regions[j].size) { cow=1; break; }
                if (!writable(old,4) || (a[3]!=1 && a[3]!=2 && !view_write_allowed(cow,a[3]))) { a[0]=0xc000000d; continue; }
                U count=(end-base)>>12;
                if (memchr(pages,0,count)) { a[0]=0xc000002d; continue; }
                U previous=pages[0];
                int mode=a[3]==1?PROT_NONE:a[3]==2?PROT_READ:PROT_READ|PROT_WRITE;
                if (mprotect(PTR(base),end-base,mode)) { a[0]=0xc0000045; continue; }
                memset(pages,a[3],count);
                WORD(old)=previous; WORD(a[1])=base; WORD(a[2])=end-base;
                a[0]=0; continue;
            }
            View *v=view_at(start);
            Image i=v?v->image:start-(U)(uintptr_t)nt.base<nt.size?nt:sm;
            U off=start-(U)(uintptr_t)i.base;
            check(len && off<i.size && len<=i.size-off && writable(old,4),"protect range");
            U end=(off+len+4095)&~4095u;
            U *prot=v?v->prot:i.base==nt.base?ntprot:smprot;
            WORD(old)=prot[off>>12];
            off&=~4095u;
            WORD(a[1])=(U)(uintptr_t)i.base+off; WORD(a[2])=end-off;
            check(a[3]==2 || a[3]==4 || a[3]==0x20 || a[3]==0x40,"protect mode");
            for (U j=off;j<end;j+=4096) prot[j>>12]=a[3];
            check(!mprotect(i.base+off,end-off,(a[3]==4 || a[3]==0x40)?PROT_READ|PROT_WRITE:PROT_READ),"protect image");
            a32jit_invalidate(jit,WORD(a[1]),WORD(a[1])+end-off);
            a[0]=0;
        } else if (!strcmp(n,"NtApphelpCacheControl")) {
            a[0]=0xc0000002; // no compatibility cache
        } else if (!strcmp(n,"NtContinue") && (wininit || a[0]==threads[current].context) && readable(a[0],72)) {
            U ctx=a[0],psr=WORD(ctx+68);
            apc_restore(ctx,cpu);
            memcpy(a,PTR(ctx+4),16*sizeof(U));
            cpu->thumb=1; // Windows ARM is Thumb-only; the kernel forces CPSR.T
            cpu->nzcv=psr&0xf0000000;
            cpu->itstate=((psr>>25)&3)|((psr>>8)&0xfc);
            a[15]&=~1u;
            if ((generic_pid==MOBILEUI_PID || known_app_pid(generic_pid)) && !current && a[0]==(U)(uintptr_t)sm.base+sm.entry &&
                a[15]==(lookup("RtlUserThreadStart")&~1u))
                fprintf(stderr,"P%u %s loader complete entry=%08x\n",generic_pid,generic_pid==MOBILEUI_PID?"MobileUI":generic_image,a[0]);
            if (worker_test && !current) {
                a[0]=CALLBACK|1; a[1]=RESULT; a[2]=0;
                a[14]=RETURN|1; a[15]=lookup("TpSimpleTryPost")&~1u;
            }
            if (a[0]==0x40010006 && (session->launch_ui || getenv("WP8_DEBUGSTR"))) {
                char msg[512]; U k=0;
                while (k<sizeof msg-1 && readable(a[4]+k,1) && *PTR(a[4]+k)) {
                    B c=*PTR(a[4]+k); msg[k++]=c>=32 && c<127?c:' ';
                }
                msg[k]=0;
                fprintf(stderr,"P%u guest debug %s\n",WORD(TEB+32),msg);
            }
            fprintf(stderr,"continue pc=%08x r0=%08x r1=%08x r4=%08x r7=%08x sp=%08x lr=%08x cpsr=%08x flags=%08x\n",a[15],a[0],a[1],a[4],a[7],a[13],a[14],psr,WORD(ctx));
        } else if (!strcmp(n,"NtGetNlsSectionPtr") && a[0]==11 && a[1]<100000) {
            // A code page table (NLS_SECTION_CODEPAGE), mapped once per process.
            static U page[8],addr[8],bytes[8],count;
            U i=0;
            while (i<count && page[i]!=a[1]) i++;
            if (i==count) {
                char file[32];
                snprintf(file,sizeof file,"c_%u.nls",a[1]);
                check(count<8 && nregions<255,"code page sections");
                U size;
                B *table=read_system(file,&size);
                check(size>512 && size<=0x40000,file);
                page[i]=a[1]; addr[i]=0x25000000+i*0x40000; bytes[i]=size;
                memcpy(map(addr[i],0x40000),table,size); free(table);
                regions[nregions++]=(Region){addr[i],0x40000};
                count++;
            }
            check(writable(a[3],4) && readable(a[13],4) && writable(WORD(a[13]),4),"code page output");
            WORD(a[3])=addr[i]; WORD(WORD(a[13]))=bytes[i]; a[0]=0;
        } else if (!strcmp(n,"NtTraceControl")) {
            a[0]=a[0]==0x18?0:0xc0000002; // ETW unavailable; registering the security provider (0x18) is accepted
        } else if (!strcmp(n,"NtSetInformationThread") && a[0]==~1u && a[1]==18) {
            check(a[3]==4 && writable(a[2],4),"ThreadBreakOnTermination");
            thread_critical=WORD(a[2])!=0;
            fprintf(stderr,"%s thread critical=%u\n",wininit?"WinInit":csrss?"CSRSS":"SMSS",thread_critical);
            a[0]=0;
        } else if (!strcmp(n,"NtQuerySystemInformationEx") && a[0]==107) {
            if (a[2]!=4) a[0]=0xc000000d;
            else if (!readable(a[1],4) || !readable(a[13],8)) a[0]=0xc0000005;
            else {
                U kind=WORD(a[1]),len=WORD(a[13]),ret=WORD(a[13]+4);
                a[0]=topology_query(kind,a[3],len,ret);
                fprintf(stderr,"P%u topology %x len %x status=%08x\n",generic_pid,kind,len,a[0]);
            }
        } else if (!strcmp(n,"NtOpenThreadToken") && a[0]==~1u) {
            if (!impersonating[current]) a[0]=0xc000007c;
            else {
                check(writable(a[3],4) && (wininit || !token_access),"thread token");
                token_client=impersonating[current];
                token_access=a[1]==0x02000000?0x1ff:a[1]; if (wininit) {
                    U h=client_token(token_access,token_client,2);
                    if (h) WORD(a[3])=h;
                    a[0]=h?0:0xc000009a;
                } else { token_refs++; WORD(a[3])=0x40; a[0]=0; }
            }
        } else if (!strcmp(n,"NtOpenProcess") && readable(a[3],8) && (known_service_pid(WORD(a[3])) || (session->launch_ui && (WORD(a[3])==MOBILEUI_PID || known_app_pid(WORD(a[3])))) || WORD(a[3])==4 || (WORD(a[3])>=12 && WORD(a[3])<=60 && !(WORD(a[3])&3)))) {
            // Handle for a known guest process, used by LSA audit records to reach its token.
            check(writable(a[0],4),"process handle");
            WORD(a[0])=known_app_pid(WORD(a[3]))?(APP_HANDLE_BASE+(WORD(a[3])-APP_PID_BASE)):(0x7f00+WORD(a[3])); a[0]=0;
        } else if (!strcmp(n,"NtClose") && ((a[0]>=0x7f04 && a[0]<=0x7f3c) || known_service_pid(a[0]-0x7f00) || (session->launch_ui && (a[0]==0x7f00+MOBILEUI_PID || (a[0]>=APP_HANDLE_BASE && a[0]<APP_THREAD_BASE && known_app_pid(APP_PID_BASE+(a[0]-APP_HANDLE_BASE))))))) {
            a[0]=0;
        } else if ((!strcmp(n,"NtOpenProcessToken") || (!strcmp(n,"NtOpenProcessTokenEx") && !(a[2]&~0x200u))) && (a[0]==~0u || (((a[0]>=0x7f04 && a[0]<=0x7f3c) || known_service_pid(a[0]-0x7f00) || (session->launch_ui && (a[0]==0x7f00+MOBILEUI_PID || (a[0]>=APP_HANDLE_BASE && a[0]<APP_THREAD_BASE && known_app_pid(APP_PID_BASE+(a[0]-APP_HANDLE_BASE))))))) || (WORD(TEB+32)==28 && csr_child(a[0],NULL)))) {
            U out=a[!strcmp(n,"NtOpenProcessTokenEx")?3:2];
            check(writable(out,4) && (wininit || !token_access),"token handle");
            token_access=a[1]==0x02000000?0x1ff:a[1]; 
            if (wininit) {
                U pid=a[0]==~0u?WORD(TEB+32):(a[0]>=APP_HANDLE_BASE && a[0]<APP_THREAD_BASE?APP_PID_BASE+(a[0]-APP_HANDLE_BASE):a[0]-0x7f00);
                U h=0;
                if (generic && known_service_pid(pid) && session->primary[(pid-SVCHOST_PID)/8].type) {
                    struct ServiceToken copy=session->primary[(pid-SVCHOST_PID)/8];
                    copy.access=token_access;
                    h=publish_token(generic_pid,copy);
                } else if (generic && known_app_pid(pid) && session->apps[(pid-APP_PID_BASE)/8].primary.type) {
                    struct ServiceToken copy=session->apps[(pid-APP_PID_BASE)/8].primary;
                    copy.access=token_access;
                    h=publish_token(generic_pid,copy);
                } else h=client_token(token_access,0,1);
                if (h) WORD(out)=h;
                a[0]=h?0:0xc000009a;
            } else { token_refs++; WORD(out)=0x40; a[0]=0; }
        } else if (!strcmp(n,"NtQueryInformationToken") && a[0]==0x40 && (token_access&8) && a[1]==3) {
            // TokenPrivileges of LocalSystem: LUIDs 2..35.
            U need=4+34*12;
            check(writable(a[13],4) && writable(WORD(a[13]),4),"privilege length");
            WORD(WORD(a[13]))=need;
            if (a[3]<need) { a[0]=0xc0000023; continue; }
            check(writable(a[2],need),"privileges");
            WORD(a[2])=34;
            for (U k=0;k<34;k++) { WORD(a[2]+4+12*k)=k+2; WORD(a[2]+8+12*k)=0; WORD(a[2]+12+12*k)=privileges[k+2]; }
            a[0]=0;
        } else if (!strcmp(n,"NtQueryInformationToken") && a[0]==0x40 && (token_access&8) && a[1]==2) {
            U groups[]={2,a[2]+20,0xf,a[2]+36,7,0x201,0x05000000,32,544,0x101,0x01000000,0};
            check(readable(a[13],4) && writable(WORD(a[13]),4),"token group length");
            WORD(WORD(a[13]))=sizeof groups;
            if (a[3]<sizeof groups) { a[0]=0xc0000023; continue; }
            check(writable(a[2],sizeof groups),"token groups");
            memcpy(PTR(a[2]),groups,sizeof groups);
            a[0]=0;
        } else if (!strcmp(n,"NtQueryInformationToken") && a[0]==0x40 && (token_access&8) &&
                   a[1]>=4 && a[1]<=6) {
            U sid[]={0x101,0x05000000,18};
            U acl[]={0x001c0002,1,0x00140000,0x10000000,0x101,0x05000000,18};
            U len=a[1]==6?sizeof acl:sizeof sid;
            check(readable(a[13],4) && writable(WORD(a[13]),4),"token owner length");
            WORD(WORD(a[13]))=len+4;
            if (a[3]<len+4) { a[0]=0xc0000023; continue; }
            check(writable(a[2],len+4),"token owner");
            WORD(a[2])=a[2]+4;
            memcpy(PTR(a[2]+4),a[1]==6?acl:sid,len);
            a[0]=0;
        } else if (!strcmp(n,"NtQueryInformationToken") && a[0]==0x40 && (token_access&8) && a[1]==25) {
            U label[]={a[2]+8,0x60,0x101,0x10000000,0x4000};
            check(readable(a[13],4) && writable(WORD(a[13]),4),"integrity length");
            WORD(WORD(a[13]))=sizeof label;
            if (a[3]<sizeof label) { a[0]=0xc0000023; continue; }
            check(writable(a[2],sizeof label),"integrity label");
            memcpy(PTR(a[2]),label,sizeof label); a[0]=0;
        } else if (!strcmp(n,"NtQueryInformationToken") && ((a[0]==0x40 && (token_access&8)) || a[0]==~3u || a[0]==~4u || a[0]==~5u) && (a[1]==29 || a[1]==31) && a[3]>=4) {
            check(writable(a[2],4) && readable(a[13],4) && writable(WORD(a[13]),4),"app container query");
            WORD(a[2])=0; WORD(WORD(a[13]))=4; a[0]=0;
        } else if (!strcmp(n,"NtQueryInformationToken") && ((a[0]==0x40 && (token_access&8)) || a[0]==~3u || ((a[0]==~4u || a[0]==~5u) && wininit)) && a[1]==1) {
            check(readable(a[13],4) && writable(WORD(a[13]),4),"token user length");
            WORD(WORD(a[13]))=20;
            if (a[3]<20) { a[0]=0xc0000023; continue; }
            check(writable(a[2],20),"token user");
            U user[]={a[2]+8,0,0x101,0x05000000,18}; // TOKEN_USER with S-1-5-18
            memcpy(PTR(a[2]),user,sizeof user);
            a[0]=0;
        } else if (!strcmp(n,"NtQueryInformationToken") && a[0]==0x40 && (token_access&8) &&
                   a[1]==10 && a[3]<56) {
            check(readable(a[13],4) && writable(WORD(a[13]),4),"token statistics length");
            WORD(WORD(a[13]))=56; a[0]=0xc0000023;
        } else if (!strcmp(n,"NtQueryInformationToken") && a[0]==0x40 && (token_access&8) &&
                   a[1]==10 && a[3]>=56) {
            check(writable(a[2],56) && readable(a[13],4) && writable(WORD(a[13]),4),"token statistics");
            // Session SMSS runs in the same guest LocalSystem logon session.
            U who=impersonating[current]?impersonating[current]:WORD(TEB+32);
            U stats[14]={who,0,0x3e7,0,~0u,0x7fffffff,impersonating[current]?2:1,2,0,0,0,0,who?who:1,1};
            memcpy(PTR(a[2]),stats,56); WORD(WORD(a[13]))=56;
            a[0]=0;
        } else if (!strcmp(n,"NtClose") && a[0]==0x40 && token_access) {
            if (token_refs && --token_refs) { a[0]=0; continue; } // another thread still holds a handle
            token_client=token_access=0;
            a[0]=0;
        } else if (!strcmp(n,"NtAdjustPrivilegesToken") && a[0]==0x40 && (token_access&32)) {
            check(!a[1] && writable(a[2],4) && writable(a[13],8),"guest privileges");
            U count=WORD(a[2]),prev=WORD(a[13]),ret=WORD(a[13]+4);
            check(count<=64 && writable(a[2],4+12*count),"privilege list");
            U state[193]={0},missing=0;
            for (U k=0;k<count;k++) {
                U p=a[2]+4+12*k,id=WORD(p),flags=WORD(p+8);
                check(!WORD(p+4) && id<64 && (!(flags&~2u) || flags==4),"guest privilege flags");
                if (privileges[id]==4) { missing=1; continue; }
                if (flags!=4 && flags!=privileges[id]) {
                    U ix=1+3*state[0]++;
                    state[ix]=id; state[ix+2]=privileges[id];
                }
            }
            U bytes=4+12*state[0];
            if (ret) { check(writable(ret,4),"privilege length"); WORD(ret)=bytes; }
            if (prev && a[3]<bytes) { a[0]=0xc0000023; continue; }
            for (U k=0;k<count;k++) {
                U p=a[2]+4+12*k;
                if (privileges[WORD(p)]!=4) privileges[WORD(p)]=WORD(p+8);
            }
            if (prev) { check(writable(prev,bytes),"prior privileges"); memcpy(PTR(prev),state,bytes); }
            a[0]=missing?0x106:0;
        } else if (!strcmp(n,"NtCreateIoCompletion") && !a[2]) {
            check(writable(a[0],4),"completion port");
            if (!completion) { completion=a[3]?a[3]:1; WORD(a[0])=PORT; }
            else {
                check(nioc<MAX_PORTS,"completion port limit");
                WORD(a[0])=port_handle(nioc++);
            }
            a[0]=0;
        } else if (!strcmp(n,"NtSetInformationProcess") && a[0]==~0u && a[1]==5) {
            check(a[3]==4 && writable(a[2],4),"ProcessBasePriority");
            priority=WORD(a[2]);
            fprintf(stderr,"%s priority=%u\n",csrss?"CSRSS":"SMSS",priority);
            a[0]=0;
        } else if (!strcmp(n,"NtSetInformationProcess") && a[0]==~0u && a[1]==29) {
            check(a[3]==4 && writable(a[2],4),"ProcessBreakOnTermination");
            critical=WORD(a[2])!=0;
            fprintf(stderr,"%s critical=%u\n",wininit?"WinInit":csrss?"CSRSS":"SMSS",critical);
            a[0]=0;
        } else if (!strcmp(n,"NtSetInformationProcess") && a[0]==~0u && a[1]==54 &&
                   a[2]-STACK<=TOP-STACK-4 && a[3]==4) {
            a[0]=0xc0000003; // unsupported process information class
        } else {
            if (!strcmp(n,"NtRaiseHardError") && a[2]&1 && readable(a[3],16)) {
                char name[512];
                if (guest_name(WORD(a[3]),name)) fprintf(stderr,"hard error %08x %s %x %x %x\n",a[0],name,WORD(a[3]+4),WORD(a[3]+8),WORD(a[3]+12));
            }
            if (!strcmp(n,"NtRaiseHardError") && writable(a[3],8)) fprintf(stderr,"hard error parameter %x status %x\n", WORD(a[3]),WORD(a[3]+4));
            if (!strncmp(n,"Nt",2) && strstr(n,"InformationFile") && readable(a[13],4)) fprintf(stderr,"file information class %u handle %x length %x\n",WORD(a[13]),a[0],a[3]);
            if (wininit) {
                // Benign answers for calls whose full behaviour is not needed yet (checkpoint 10).
                if (!strcmp(n,"NtOpenSection")) { a[0]=0xc0000034; continue; }                 // no such named section: callers create it
                if (!strcmp(n,"NtClose")) { a[0]=a[0]?0:0xc0000008; continue; }                 // handle 0 is invalid, anything else closes
                if (!strcmp(n,"NtNotifyChangeKey") && readable(a[13],4) && writable(WORD(a[13]),8)) {
                    WORD(WORD(a[13]))=0x103; WORD(WORD(a[13])+4)=0; a[0]=0x103; continue;       // pending, never fires
                }
            }
            fprintf(stderr,"P%u unimplemented NT request: %s\n",WORD(TEB+32),n);
            if (wininit) { a[0]=0xc0000002; continue; }
            exit(5);
        }
    }
    check(0,"syscall budget exhausted");
    return 0;
}
/* Guest code fills count pixels. Arguments: {destination, count, colour}. */
static void gfx_fill(U surface,U x,U y,U w,U h,U colour) {
    U args=ENV+0x3300;
    for (U row=y;row<y+h;row++) {
        WORD(args)=surface+4*(row*GFX_WIDTH+x); WORD(args+4)=w; WORD(args+8)=colour;
        check(!invoke(gfx_code|1,args,0),"guest fill");
    }
}
static int gfx_draw(U enumerate,U shut) {
    U adapters=ENV+0x3000,dev=ENV+0x3400,alloc=ENV+0x3480,info=ENV+0x3500,data=ENV+0x3580;
    U lock=ENV+0x3600,list=ENV+0x3680,unlock=ENV+0x3700,present=ENV+0x3800,destroy=ENV+0x3900;
    U create=gfx_exports(sm,"D3DKMTCreateDevice"),make=gfx_exports(sm,"D3DKMTCreateAllocation2");
    U map_it=gfx_exports(sm,"D3DKMTLock"),unmap_it=gfx_exports(sm,"D3DKMTUnlock");
    U show=gfx_exports(sm,"D3DKMTPresent"),drop=gfx_exports(sm,"D3DKMTDestroyAllocation");
    U end=gfx_exports(sm,"D3DKMTDestroyDevice");
    /* ldm r0!,{r1-r3}; 1: stm r1!,{r3}; subs r2,#1; bne 1b; movs r0,#0; bx lr */
    uint16_t code[]={0xc80e,0xc108,0x3a01,0xd1fc,0x2000,0x4770};
    gfx_code=0x22000000u;
    memcpy(map(gfx_code,4096),code,sizeof code);
    check(!invoke(enumerate,adapters,0),"enumerate adapters");
    U adapter=WORD(adapters+4);
    memset(PTR(dev),0,0x600);
    WORD(dev)=adapter;
    check(!invoke(create,dev,0) && WORD(dev+8),"create device");
    U device=WORD(dev+8);
    U ctx=ENV+0x4000,mutex=ENV+0x4100;
    U start=gfx_exports(sm,"D3DKMTCreateContext"),stop=gfx_exports(sm,"D3DKMTDestroyContext");
    U init=gfx_exports(sm,"D3DKMTCreateSynchronizationObject2"),release=gfx_exports(sm,"D3DKMTDestroySynchronizationObject");
    memset(PTR(ctx),0,512);
    WORD(ctx)=WORD(mutex)=device;
    WORD(mutex+8)=2;
    check(invoke(init,mutex,0)==0xc000000d,"zero semaphore limit");
    WORD(mutex+8)=1;
    check(!invoke(init,mutex,0) && WORD(mutex+88),"create mutex");
    check(!invoke(start,ctx,0) && WORD(ctx+28) && WORD(ctx+32) && WORD(ctx+36),"create context");
    check(!invoke(stop,ctx+28,0) && invoke(stop,ctx+28,0)==0xc000000d,"release context once");
    check(!invoke(release,mutex+88,0) && invoke(release,mutex+88,0)==0xc000000d,"release mutex once");
    U open_sync=gfx_exports(sm,"D3DKMTOpenSynchronizationObject");
    WORD(mutex+8)=3; WORD(mutex+12)=1;
    check(!invoke(init,mutex,0) && WORD(mutex+80),"export shared fence");
    WORD(mutex+96)=WORD(mutex+80);
    check(!invoke(open_sync,mutex+96,0) && WORD(mutex+100)!=WORD(mutex+88),"open shared fence");
    check(!invoke(release,mutex+100,0) && !invoke(release,mutex+88,0),"release shared fence");
    check(invoke(open_sync,mutex+96,0)==0xc0000008,"reject stale shared fence");
    WORD(data)=GFX_MAGIC; WORD(data+4)=GFX_WIDTH; WORD(data+8)=GFX_HEIGHT; WORD(data+12)=21;
    WORD(info+8)=data; WORD(info+12)=16;
    WORD(alloc)=device; WORD(alloc+28)=1; WORD(alloc+32)=info;
    WORD(data+4)=GFX_WIDTH+1;
    check(invoke(make,alloc,0)==0xc000000d,"oversized allocation");
    WORD(data+4)=GFX_WIDTH;
    check(!invoke(make,alloc,0) && WORD(info),"create allocation");
    WORD(list)=WORD(info);
    WORD(lock)=device; WORD(lock+4)=WORD(info);
    check(!invoke(map_it,lock,0) && WORD(lock+20),"lock");
    U surface=WORD(lock+20);
    /* Original test pattern. Red, green, blue and white expose channel order. */
    gfx_fill(surface,0,0,GFX_WIDTH,GFX_HEIGHT,0xff101820);
    U colours[6]={0xffff0000,0xff00ff00,0xff0000ff,0xffffffff,0xff00a0b0,0xffe0a000};
    for (U k=0;k<6;k++) gfx_fill(surface,30+(k&1)*220,100+(k/2)*220,200,200,colours[k]);
    WORD(unlock)=device; WORD(unlock+4)=1; WORD(unlock+8)=list;
    check(!invoke(unmap_it,unlock,0),"unlock");
    check(invoke(unmap_it,unlock,0)==0xc000000d,"double unlock");
    WORD(present)=device; WORD(present+12)=WORD(info); WORD(present+72)=1;
    check(!invoke(show,present,0),"present");
    GfxFrame *f=gfx_framebuffer();
    check(f && f->pixels[0]==0xff101820 && f->pixels[100*GFX_WIDTH+30]==0xffff0000 &&
          f->pixels[739*GFX_WIDTH+449]==0xffe0a000,"framebuffer contents");
    /* Partial blit: copy the red tile's corner to the top left. */
    WORD(present+72)=0xc1;
    WORD(present+32)=WORD(present+36)=20; WORD(present+40)=30; WORD(present+44)=100;
    WORD(present+48)=50; WORD(present+52)=120;
    U frames=f->frames;
    check(!invoke(show,present,0) && f->pixels[0]==0xffff0000 && f->pixels[20]==0xff101820 &&
          f->frames==frames+1,"partial present");
    WORD(present+32)=GFX_WIDTH+20; WORD(present+24)=GFX_WIDTH;
    check(invoke(show,present,0)==0xc000000d,"off-screen present");
    WORD(present+72)=4;
    check(invoke(show,present,0)==0xc00000bb,"flip is unsupported");
    WORD(destroy)=device; WORD(destroy+8)=list; WORD(destroy+12)=1;
    check(!invoke(drop,destroy,0),"destroy allocation");
    check(invoke(map_it,lock,0)==0xc000000d,"lock after destroy");
    WORD(destroy)=device;
    check(!invoke(end,destroy,0),"destroy device");
    check(invoke(end,destroy,0)==0xc000000d,"double destroy");
    WORD(destroy)=adapter;
    check(!invoke(shut,destroy,0),"close adapter");
    struct ClientFrame *client=&session->client_frames[0];
    session->textures[0].client=session->textures[1].client=client->pid=316;
    U stale=1;
    client->pixels[0]=2; client->seq=2;
    check(*gfx_client_source(1,&stale)==2,"submitted surface");
    client->seq=3; client->pixels[0]=3;
    check(*gfx_client_source(2,&stale)==2,"incomplete rotating surface");
    client->seq=4;
    check(*gfx_client_source(2,&stale)==3,"completed rotating surface");
    client->pid=324;
    check(gfx_client_source(2,&stale)==&stale,"retired client surface");
    fprintf(stderr,"present %u frames OK\n",f->frames);
    return 0;
}
/* Test-only: run the firmware's own gdi32 stubs against the display model. */
static int gfx_check(void) {
    U adapters=ENV+0x3000,query=ENV+0x3200,modes=ENV+0x3240,handle=ENV+0x3280;
    U mode_args[4]={0,~0u,modes,0};
    const char *mode_name=gfx_name(0x1004);
    check(mode_name && !strcmp(mode_name,"NtUserEnumDisplaySettings"),"USER32 mode service");
    WORD(modes+68)=220;
    check(gfx_call(mode_name,mode_args) && !mode_args[0] && WORD(modes+172)==GFX_WIDTH &&
          WORD(modes+176)==GFX_HEIGHT && WORD(modes+184)==60,"USER32 current display");
    mode_args[1]=1;
    check(gfx_call(mode_name,mode_args) && mode_args[0]==0x8000001a,"USER32 mode limit");
    U enumerate=gfx_exports(sm,"D3DKMTEnumAdapters");
    U list=gfx_exports(sm,"D3DKMTGetDisplayModeList");
    U shut=gfx_exports(sm,"D3DKMTCloseAdapter");
    check(!invoke(enumerate,adapters,0) && WORD(adapters)==1,"enumerate adapters");
    WORD(handle)=WORD(query)=WORD(adapters+4);
    WORD(query+4)=WORD(query+8)=WORD(query+12)=0;
    check(!invoke(list,query,0) && WORD(query+12)==1,"mode count");
    WORD(query+8)=modes; WORD(query+12)=0;
    check(invoke(list,query,0)==0xc0000023,"short mode list");
    WORD(query+12)=1;
    check(!invoke(list,query,0) && WORD(modes)==GFX_WIDTH && WORD(modes+4)==GFX_HEIGHT &&
          WORD(modes+8)==21,"display mode");
    check(invoke(list,16,0)==0xc0000005,"bad query pointer");
    check(!invoke(shut,handle,0),"close adapter");
    check(invoke(shut,handle,0)==0xc000000d,"double close");
    check(invoke(list,query,0)==0xc000000d,"closed adapter");
    fprintf(stderr,"display %ux%u discovery OK\n",WORD(modes),WORD(modes+4));
    return gfx_draw(enumerate,shut);
}
static void unicode(U field,U buffer,const char *s) {
    U n=strlen(s);
    WORD(field)=2*n | ((2*n+2)<<16);
    WORD(field+4)=buffer;
    for (U j=0;j<n;j++) PTR(buffer)[2*j]=s[j];
}
#include "persist.h"
static int gfx_check(void);
int main(int argc,char **argv) {
    if (argc==4 && !strcmp(argv[1],"--disk") && !strcmp(argv[3],"--reset"))
        return reset_overlay(argv[2]);
    launch_ticks=system_time();
    check(sysconf(_SC_PAGESIZE)==4096,"requires a 4 KiB page host");
    alarm(getenv("WP8_TIME")?atoi(getenv("WP8_TIME")):180);
    check(getrandom(&cookie,4,0)==4,"cookie");
    if (argc==3 && !strcmp(argv[1],"--kernel-worker")) return kernel_process(argv[2]);
    if ((argc==3 && !strcmp(argv[1],"--kernel-test")) || (argc==4 && !strcmp(argv[1],"--disk") && !strcmp(argv[3],"--kernel-test"))) {
        open_disk(argv[2]); return kernel_check();
    }
    wininit=argc==4 && !strcmp(argv[1],"--wininit") && strlen(argv[3])<512;
    if (argc==5 && !strcmp(argv[1],"--proc") && strlen(argv[3])<512 && (atoi(argv[4])==MOBILEUI_PID || atoi(argv[4])==52 || atoi(argv[4])==60 || (atoi(argv[4])>=SVCHOST_PID && atoi(argv[4])<SVCHOST_END) || (atoi(argv[4])>=APP_PID_BASE && atoi(argv[4])<APP_PID_BASE+APP_MAX*8))) {
        generic=wininit=1; // services.exe or lsass.exe from WinInit, svchost.exe from services.exe
        generic_pid=atoi(argv[4]);

    }
    csrss=argc==4 && !strcmp(argv[1],"--csrss") && strlen(argv[3])<512;
    session_smss=argc==4 && !strcmp(argv[1],"--session");
    if (session_smss) {
        off_t len=lseek(98,0,SEEK_END);
        check(len>0 && len<=0x1000000 && strlen(argv[3])<128,"session parameters");
        sections[nsections++]=(Section){98,(U)len};
        fprintf(stderr,"session SMSS inherited section %lx bytes\n",(long)len);
    }
    bootprep=argc==3 && !strcmp(argv[1],"--bootprep");
    worker_test=argc==4 && !strcmp(argv[3],"--worker-test");
    int probe=argc==4 && !strcmp(argv[3],"--test");
    int gfx_probe=argc==4 && !strcmp(argv[3],"--gfx-test");
    int boot_ui=argc==4 && !strcmp(argv[3],"--boot-ui");
    ui_probe=argc==4 && !strcmp(argv[3],"--mobileui");
    check(wininit || csrss || session_smss || bootprep || ((argc==3 || worker_test || probe || gfx_probe || ui_probe || boot_ui) && !strcmp(argv[1],"--disk")),
          "usage: wp8nt --disk phone.raw [--test | --worker-test | --gfx-test | --mobileui | --boot-ui]");
    disk_path=argv[2];
    /* stdout is otherwise repurposed for child IPC. Reserve a separate
     * one-line status channel before the first fork, never a guest handle. */
    if (getenv("WP8_HEADLESS") && !strcmp(argv[1],"--disk"))
        check(dup2(STDOUT_FILENO,93)==93,"headless status pipe");
    open_disk(disk_path);
    share_state(bootprep || session_smss || csrss || wininit);
    if (boot_ui) {
        session->launch_ui=1;
        if (!getenv("WP8_VOLATILE")) open_overlay(disk_path);
    } else if (session->persistent) attach_overlay(disk_path,generic_pid);
    if (generic) generic_image=image_of_pid(generic_pid);
    // First-boot workaround. ExecMan resumes both clients together, and
    // StartHost takes over the foreground before setup completes. Park
    // that host until the existing setup process exit object is signaled.
    if (session->launch_ui && generic_image &&
        !strcasecmp(generic_image,"Programs\\Start\\StartHost.exe") &&
        !getenv("WP8_CONCURRENT_START")) {
        for (U i=1;i<APP_MAX;i++) {
            U pid=__atomic_load_n(&session->apps[i].pid,__ATOMIC_ACQUIRE);
            if (!pid || pid>=generic_pid ||
                strcasecmp(session->apps[i].image,"Programs\\OOBE\\oobe.exe")) continue;
            U obj=session->app_exit[i];
            if (!obj || obj>SY_OBJECTS) continue;
            fprintf(stderr,"P%u StartHost waiting for setup P%u exit\n",generic_pid,pid);
            while (!__atomic_load_n(&session->sy[obj-1].count,__ATOMIC_ACQUIRE))
                usleep(100000);
        }
    }
    // LaunchAppSvc has already created and resumed the session process.
    // Let the other guest service hosts finish startup before UIXRender
    // enumerates RPC endpoints. Never set or publish a guest readiness flag.
    if (generic_pid==MOBILEUI_PID && session->launch_ui) {
        for (U j=0;j<3000 && __atomic_load_n(&session->boot_events,__ATOMIC_ACQUIRE)!=BOOT_ALL;j++)
            usleep(10000);
        fprintf(stderr,"MobileUI scheduled boot_events=%x\n",session->boot_events);
    }
    map_replies();
    if (wininit && !generic) check(dup2(97,94)==94,"keep shared section");
    if (worker_test) {
        // Test-only Thumb callback: read TPIDRURW, store through r1, return.
        uint16_t code[]={0xee1d,0x3f50,0x600b,0x4770};
        memcpy(map(CALLBACK,4096),code,sizeof code);
    }
    nt=load("ntdll.dll"); sm=load(gfx_probe?"gdi32.dll":ui_probe?"MobileUI.exe":generic?generic_image:wininit?"wininit.exe":csrss?"csrss.exe":bootprep?"bootprep.exe":"smss.exe");
    Image schema=load("apisetschema.dll");
    B *section=schema.base+u32(schema.base+60)+248;
    check(!memcmp(section,".apiset",7),"API set section");
    lookup(NULL);
    if (probe) bind_imports();
    protect_image(nt,ntprot); protect_image(sm,smprot);
    map(STACK,TOP-STACK); map(ENV,65536); map(SHARED,4096);
    // NT_TIB, CLIENT_ID, PEB and normalized RTL_USER_PROCESS_PARAMETERS.
    WORD(TEB+4)=TOP; WORD(TEB+8)=STACK; WORD(TEB+24)=TEB;
    WORD(TEB+32)=generic?generic_pid:wininit?44:csrss?28:session_smss?20:bootprep?12:4; WORD(TEB+36)=generic?generic_pid+4:wininit?48:csrss?32:session_smss?24:bootprep?16:8;
    U schema_size=u32(section+8);
    check(schema_size && schema_size<=65536,"schema size");
    WORD(PEB+0x38)=0x23000000;
    memcpy(map(WORD(PEB+0x38),65536),at(schema,u32(section+12),schema_size),schema_size);
    munmap(schema.base,schema.size);
    WORD(TEB+48)=PEB;
    WORD(PEB+8)=(U)(uintptr_t)sm.base;
    U params=0x21000000;
    map(params,0x10000);
    regions[nregions++]=(Region){params,0x10000};
    WORD(PEB+16)=params;
    WORD(params)=0x10000; WORD(params+4)=0x1000; WORD(params+8)=1;
    if (generic && known_service_pid(generic_pid)) {
        U console=session->console[(generic_pid-SVCHOST_PID)/8];
        /* SCM services run detached in the headless session. Only pass the
         * detached sentinel. Host and guest console handles are unrelated. */
        if (console==~0u || !console) WORD(params+16)=~0u;
    } else if (generic && known_app_pid(generic_pid)) {
        WORD(params+16)=~0u;
    }
    unicode(params+0x24,params+0x400,"C:\\Windows\\System32\\");
    unicode(params+0x30,params+0x500,"C:\\Windows\\System32");
    char image_path[200];
    if (generic) {
        if (strchr(generic_image,'\\')) snprintf(image_path,sizeof image_path,"C:\\%s",generic_image);
        else snprintf(image_path,sizeof image_path,"C:\\Windows\\System32\\%s",generic_image);
    }
    unicode(params+0x38,params+0x600,ui_probe?"C:\\Windows\\System32\\MobileUI.exe":generic?image_path:wininit?"C:\\Windows\\System32\\wininit.exe":csrss?"C:\\Windows\\System32\\csrss.exe":bootprep?"C:\\Windows\\System32\\BootPrep.exe":"C:\\Windows\\System32\\smss.exe");
    unicode(params+0x40,params+0x700,(session_smss || csrss || wininit)?argv[3]:bootprep?"BootPrep":ui_probe?"C:\\Windows\\System32\\MobileUI.exe":"C:\\Windows\\System32\\smss.exe");
    WORD(params+0x48)=ENV+0x2000;
    unicode(ENV+0x1000,ENV+0x2000,"SystemRoot=C:\\Windows");
    unicode(ENV+0x1010,ENV+0x2000+2*(strlen("SystemRoot=C:\\Windows")+1),"SystemDrive=C:");
    unicode(ENV+0x1008,SHARED+0x30,"C:\\Windows");
    // PEB.CriticalSectionTimeout is a relative NT interval, in 100 ns units.
    // Zero causes contended ntdll locks to report immediate deadlocks.
    int64_t cs_timeout=-3600LL*10000000;
    memcpy(PTR(PEB+0x70),&cs_timeout,8);
    WORD(PEB+0x64)=1; WORD(PEB+0xa4)=6; WORD(PEB+0xa8)=2; WORD(PEB+0xac)=9900; WORD(PEB+0xb0)=2;
    WORD(SHARED+0x26c)=6; WORD(SHARED+0x270)=2;
    WORD(SHARED+0x264)=1; *PTR(SHARED+0x268)=1; // NtProductType = WinNt, ProductTypeIsValid
    const char *tables[]={"c_1252.nls","c_437.nls","l_intl.nls"};
    for (U j=0;j<3;j++) {
        U addr=0x20000000+j*0x20000;
        U size;
        B *table=read_system(tables[j],&size);
        check(size>512 && size<=0x20000,tables[j]);
        memcpy(map(addr,0x20000),table,size);
        if (j==2) casing_size=size;
        free(table);
        WORD(PEB+0x58+j*4)=addr;
    }
    if (wininit) {
        critical=generic?0:session->wininit_critical;
        check(session->csr_count<=64,"CSRSS directories");
        nobjects=session->csr_count;
        memcpy(objects,session->csr_dirs,sizeof objects);
        for (U j=0;j<nobjects;j++) objects[j].refs=0;
        // The global root comes from SMSS. The package's own child and
        // RPC directory belong to this session's per-process namespace.
        if (known_app_pid(generic_pid)) {
            const struct ServiceToken *tok=&session->apps[(generic_pid-APP_PID_BASE)/8].primary;
            const B *sid=tok->package;
            if (tok->package_len>=12 && sid[0]==1 && sid[1]<=15 &&
                tok->package_len==8+4*sid[1] && u32(sid+4)==0x0f000000 && u32(sid+8)==2) {
                char name[192]="S-1-15";
                for (U j=0;j<sid[1];j++) snprintf(name+strlen(name),sizeof name-strlen(name),"-%u",u32(sid+8+j*4));
                const char *root="\\Sessions\\0\\AppContainerNamedObjects";
                U i=0;
                while (i<nobjects && strcasecmp(objects[i].name,root)) i++;
                if (i<nobjects && nobjects<=61) {
                    snprintf(package_dir,sizeof package_dir,"%s\\%s",root,name);
                    Directory *child=&objects[nobjects++];
                    child->root=0x500+i*4;
                    strcpy(child->name,name);
                    snprintf(objects[nobjects++].name,512,"%s\\%s\\RPC Control",root,name);
                    snprintf(objects[nobjects++].name,512,"%s\\%s",root,name);
                    fprintf(stderr,"P%u package directory %s\n",generic_pid,name);
                }
            }
        }
    }
    if (!bootprep && !session_smss && !csrss && !wininit) {
        session->boot_time=system_time();
        session->boot_mono_ns=mono_ns();
        check(getrandom(session->boot_id,16,0)==16,"boot ID");
        session->uuids.sequence=u16(session->boot_id+12)&0x3fff;
        session->boot_id[7]=(session->boot_id[7]&15)|0x40;
        session->boot_id[8]=(session->boot_id[8]&63)|0x80;
    }
    if (session_smss || csrss || wininit) {
        check(session->env_size && session->env_size<=sizeof session->env,"inherited environment");
        U env=0x21100000;
        memcpy(map(env,65536),session->env,session->env_size);
        regions[nregions++]=(Region){env,65536};
        WORD(params+72)=env;
    }
    mount_registry();
    if (boot_ui) {
        seed_ui_profile("S-1-5-19","%SystemRoot%\\ServiceProfiles\\LocalService");
        seed_ui_profile("S-1-5-20","%SystemRoot%\\ServiceProfiles\\NetworkService");
        seed_ui_profile("S-1-5-18","C:\\Data\\Users\\System");
        seed_ui_profile("S-1-5-21-2702878673-795188819-444038987-2781","C:\\Data\\Users\\DefApps");
        for (U rid=2782;rid<=2850;rid++) {
            char sid[96],dir[64];
            snprintf(sid,sizeof sid,"S-1-5-21-2702878673-795188819-444038987-%u",rid);
            snprintf(dir,sizeof dir,"C:\\Data\\Users\\Svc%u",rid);
            seed_ui_profile(sid,dir);
        }
        seed_ui_start("CoreUINavigation",2);
        seed_ui_start("InputService",2);
        seed_ui_start("StorageSvc",2);
        seed_ui_wnf(0x41c61d22a3bc5075ULL,1); /* WNF_OS_CRITICAL_BOOT_SERVICES_READY */
        const char *ddir=getenv("WP8_DATA_DIR");
        if (!session->persistent) {
            if (ddir && *ddir) snprintf(session->data_root,sizeof session->data_root,"%s",ddir);
            else snprintf(session->data_root,sizeof session->data_root,"/data/local/tmp/wp8-data-%d",(int)getpid());
        }
        data_seed_skeleton();
        fprintf(stderr,"UI Data root: %s\n",session->data_root);
    }
    if (!bootprep && !session_smss && !csrss && !wininit) sy_boot_objects();
    if (!bootprep && !session_smss && !csrss && !wininit) seed_processor();

    jit=a32jit_new(16<<20);
    check(jit!=NULL,"JIT unavailable");
    a32jit_set_fetch_hook(jit,fetch);
    struct sigaction sa={.sa_sigaction=fault,.sa_flags=SA_SIGINFO};
    sigaction(SIGSEGV,&sa,NULL); sigaction(SIGBUS,&sa,NULL);
    check(invoke(lookup("RtlGetCurrentPeb"),0,0)==PEB,"TEB test");
    check(!invoke(lookup("NtQuerySystemTime"),ENV,0) && WORD(ENV+4),"time test");
    fprintf(stderr,"NTDLL Thumb/TEB/SVC OK\n");
    if (gfx_probe) return gfx_check();
    if (probe) {
        Key sample;
        char path[]="\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID";
        U result=ENV+0x1b00,out=ENV+0x1c00;
        check(!resolve_key(path,0,&sample),"probe registry key");
        check(query_key_name(sample,0,0,result)==0xc0000023 && WORD(result)>4,"registry sizing");
        U required=WORD(result);
        check(query_key_name(sample,out,6,result)==0x80000005 && WORD(out)==required-4,"registry overflow");
        check(!query_key_name(sample,out,required,result),"registry name");
        const char expected[]="\\REGISTRY\\MACHINE\\SOFTWARE\\CLASSES\\CLSID";
        check(WORD(out)==2*strlen(expected),"registry path size");
        for (U i=0;expected[i];i++) {
            U c=u16(PTR(out+4+2*i));
            if (c>='a' && c<='z') c-=32;
            check(c==expected[i],"registry path contents");
        }
        char users[]="\\Registry\\User",def[]="\\Registry\\User\\.DEFAULT",system[]="\\Registry\\User\\S-1-5-18";
        Key users_key,def_key,system_key;
        check(!resolve_key(users,0,&users_key) && nth_child(users_key,0)==default_mount &&
              !nth_child(users_key,1),"mounted HKU keys");
        check(!resolve_key(def,0,&def_key) && !resolve_key(system,0,&system_key) &&
              def_key.nk==system_key.nk && def_key.h==hives+4,"HKU system profile");
        char selection[]="\\Registry\\Machine\\SYSTEM\\Select";
        Key config;
        check(!resolve_key(selection,0,&config),"select key");
        U entry=ENV+0x1d00,us=entry+40,stack=entry+96;
        unicode(us,us+8,"Current");
        WORD(entry)=WORD(entry+16)=us;
        WORD(stack)=result; WORD(stack+4)=result+4; WORD(result)=0;
        U batch[16]={0,entry,2,out,[13]=stack};
        check(query_many(config,batch)==0x80000005 && WORD(result+4)==8,"batch size");
        WORD(result)=8;
        check(!query_many(config,batch) && WORD(entry+4)==4 && !WORD(entry+8) &&
              WORD(entry+12)==4 && WORD(entry+24)==4 && WORD(out)==WORD(out+4),"batch contents");
        // Exercise both dispositions of the guest access check without changing the boot path.
        U sd=ENV+0x1800,sp=ENV+0x1900;
        U descriptor[]={0x80040001,0,0,0,20,0x00200002,1,0x00180000,1,0x201,0x05000000,32,544};
        memcpy(PTR(sd),descriptor,sizeof descriptor);
        WORD(sp)=sp+32; WORD(sp+4)=sp+16; WORD(sp+8)=sp+20; WORD(sp+12)=sp+24;
        token_client=44; token_access=8;
        for (U deny=0;deny<2;deny++) {
            U args[16]={sd,0x40,1};
            args[13]=sp;
            WORD(sp+16)=8;
            *PTR(sd+28)=deny;
            check(object_call("NtAccessCheck",args) && !args[0] && WORD(sp+20)==!deny &&
                  WORD(sp+24)==(deny?0xc0000022:0),"guest ACL check");
        }
        fprintf(stderr,"guest ACL allow and deny OK\n");
        return 0;
    }
    check((sm.entry&1) && sm.entry<sm.size,"entry");
    // ARM CONTEXT for NtContinue after the Windows loader finishes.
    U context=ENV+0x4000;
    WORD(context)=0x200007;
    WORD(context+4)=(U)(uintptr_t)sm.base+sm.entry;
    WORD(context+8)=PEB;
    WORD(context+56)=TOP-0x100;
    WORD(context+64)=lookup("RtlUserThreadStart")&~1u;
    WORD(context+68)=0x30;
    invoke(lookup("LdrInitializeThunk"),context,(U)(uintptr_t)nt.base);
    return 6;
}
