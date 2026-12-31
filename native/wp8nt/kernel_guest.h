/* RM820 ARMNT native service experiment. A separate runner process owns
 * the original kernel image. No native code is run by the host CPU and no
 * guest request is forwarded to host system calls. */
#define KTHREAD_BASE 0x25000000u
#define KBUF 0x26000000u
#define KSVC_TABLE 0x19d100u
#define KPOOL_BASE 0x91000000u
#define KPOOL_SIZE (8u*1024*1024)
static U hal_irql,hal_raise,hal_lower,current_irql;
static U kalloc,kfree,kfree_tag,pool_used,expand_stack,expand_stack_ex;
#define KRETURN (RETURN+0x100u)
static struct { U ptr,size,tag; } pool_blocks[256];
static U kernel_allocate(U size,U tag) {
    if (!size || size>KPOOL_SIZE) return 0;
    U align=size>=4096?4096:16;
    U offset=(pool_used+align-1)&~(align-1);
    if (size>KPOOL_SIZE-offset) return 0;
    for (U i=0;i<256;i++) if (!pool_blocks[i].ptr) {
        U addr=KPOOL_BASE+offset;
        pool_blocks[i]=(typeof(pool_blocks[0])){addr,size,tag};
        pool_used=offset+size;
        return addr;
    }
    return 0;
}
static void kernel_free(U address,U tag) {
    for (U i=0;i<256;i++) if (address && pool_blocks[i].ptr==address) {
        check(!tag || tag==pool_blocks[i].tag,"guest pool tag");
        memset(PTR(address),0,pool_blocks[i].size);
        pool_blocks[i].ptr=0;
        return;
    }
    check(0,"unknown guest pool address");
}
static U ketw_write,ketw_write_ex,ketw_transfer;
static U ketw_register,ketw_unregister,ketw_enabled,ketw_event;
static int kernel_fetch(U pc) {
    if (pc==hal_irql || pc==hal_raise || pc==hal_lower) return A32_EXIT_KTRAP;
    if (pc==ketw_write || pc==ketw_write_ex || pc==ketw_transfer) return A32_EXIT_KTRAP;
    if (pc==ketw_register || pc==ketw_unregister || pc==ketw_enabled || pc==ketw_event)
        return A32_EXIT_KTRAP;
    if (pc==KRETURN || pc==expand_stack || pc==expand_stack_ex) return A32_EXIT_KTRAP;
    if (pc==kalloc || pc==kfree || pc==kfree_tag) return A32_EXIT_KTRAP;
    if (pc==RETURN) return A32_EXIT_KTRAP;
    U r=pc-(U)(uintptr_t)nt.base;
    if (r<nt.size && ntprot[r>>12]==0x20) return 0;
    return A32_EXIT_PREFETCH;
}
static U kernel_entry(U id) {
    check(id<=0x1ff,"service number");
    U target=u32(at(nt,KSVC_TABLE+id*4,4));
    check((target&1) && !kernel_fetch(target&~1u),"native service entry");
    return target;
}
static void kernel_start(void) {
    nt=load("ntoskrnl.exe");
    check((uintptr_t)nt.base==0x400000 && nt.size==0x510000,"RM820 ntoskrnl build");
    U pe=WORD(0x40003c);
    check(u32(at(nt,pe+8,4))==0x50419322 && u32(at(nt,pe+88,4))==0x4d0f9a,"RM820 kernel version");
    protect_image(nt,ntprot);
    check(kernel_entry(0xd)==lookup("NtClose") && kernel_entry(0x53)==lookup("NtCreateFile") &&
          kernel_entry(0x16)==lookup("NtAllocateVirtualMemory") &&
          kernel_entry(0x72)==lookup("NtAllocateUuids"),"RM820 service table");
    // The isolated service worker runs a single passive-level thread.
    U iat=0x605504;
    check(!strcmp(str(nt,WORD(iat)+2),"KeGetCurrentIrql"),"RM820 HAL import");
    hal_irql=WORD(iat)&~1u;
    check(!strcmp(str(nt,WORD(0x60550c)+2),"KfRaiseIrql") &&
          !strcmp(str(nt,WORD(0x605500)+2),"KfLowerIrql"),"HAL IRQL imports");
    hal_raise=WORD(0x60550c)&~1u; hal_lower=WORD(0x605500)&~1u;
    ketw_write=lookup("EtwWrite")&~1u;
    ketw_write_ex=lookup("EtwWriteEx")&~1u;
    ketw_transfer=lookup("EtwWriteTransfer")&~1u;
    ketw_register=lookup("EtwRegister")&~1u;
    ketw_unregister=lookup("EtwUnregister")&~1u;
    ketw_enabled=lookup("EtwProviderEnabled")&~1u;
    ketw_event=lookup("EtwEventEnabled")&~1u;
    expand_stack=lookup("KeExpandKernelStackAndCallout")&~1u;
    expand_stack_ex=lookup("KeExpandKernelStackAndCalloutEx")&~1u;
    kalloc=lookup("ExAllocatePoolWithTag")&~1u;
    kfree=lookup("ExFreePool")&~1u;
    kfree_tag=lookup("ExFreePoolWithTag")&~1u;
    check(mmap(PTR(KPOOL_BASE),KPOOL_SIZE,PROT_READ|PROT_WRITE,
          MAP_PRIVATE|MAP_ANONYMOUS,-1,0)==PTR(KPOOL_BASE),"kernel pool");
    map(STACK,TOP-STACK); map(KTHREAD_BASE,0x10000); map(KBUF,0x30000);
    map(SHARED,4096);
    // No pending kernel or user APCs on this isolated KTHREAD.
    for (U p=KTHREAD_BASE+0x64;p<=KTHREAD_BASE+0x6c;p+=8) WORD(p)=WORD(p+4)=p;
    WORD(KTHREAD_BASE+0x20)=TOP-0x40;
    WORD(KTHREAD_BASE+0x24)=STACK;
    *PTR(KTHREAD_BASE+0x15a)=1; // ARMNT KTHREAD.PreviousMode = UserMode
    WORD(lookup("MmHighestUserAddress"))=0x7ffeffffu;
    WORD(lookup("MmUserProbeAddress"))=0x7fff0000u;
    jit=a32jit_new(4<<20);
    check(jit!=NULL,"kernel JIT");
    a32jit_set_fetch_hook(jit,kernel_fetch);
    struct sigaction sa={.sa_sigaction=fault,.sa_flags=SA_SIGINFO};
    sigaction(SIGSEGV,&sa,NULL); sigaction(SIGBUS,&sa,NULL);
    // Match the ANSI code page mapped by the user-mode bootstrap. Use
    // the firmware's own CPTABLEINFO parser for this build's RTL globals.
    U bytes,table=0x27000000u,info=KBUF;
    B *cp=read_system("c_1252.nls",&bytes);
    check(bytes>=65536 && bytes<=0x20000,"ANSI table length");
    memcpy(map(table,0x20000),cp,bytes); free(cp);
    A32State nls={0};
    nls.r[0]=table; nls.r[1]=info; nls.r[13]=TOP-0x100; nls.r[14]=RETURN|1;
    nls.r[15]=lookup("RtlInitCodePageTable")&~1u; nls.thumb=1; nls.tpidruro=KTHREAD_BASE;
    check(a32jit_run(jit,&nls)==A32_EXIT_KTRAP && (nls.r[15]&~1u)==RETURN &&
          u16(PTR(info))==1252 && WORD(info+28)-table<=bytes-512 &&
          WORD(info+32)-table<=bytes-65536,"kernel ANSI conversion tables");
    WORD(0x853c10)=WORD(info+28); WORD(0x853c0c)=WORD(info+32);
    memcpy(PTR(lookup("NlsAnsiCodePage")),PTR(info),2);
    memset(PTR(info),0,64);
    // The RM820 INIT section uses this list initializer for the 64
    // ETW registration buckets, each with two heads and a push lock.
    U buckets=u32(at(nt,0x47af34,4));
    // INIT contains both data and Thumb code. Freeze this page before
    // allowing instruction fetch. Host pages with guest bytes stay NX.
    check(!mprotect(PTR(0x87a000),4096,PROT_READ),"INIT page");
    ntprot[0x47a]=0x20;
    check(buckets==0x5b9980 && !kernel_fetch(0x87af3c),"kernel tracing layout");
    for (U i=0;i<64;i++) {
        U head=buckets+20*i;
        A32State init={0};
        init.r[0]=head; init.r[13]=TOP-0x100; init.r[14]=RETURN|1;
        init.r[15]=0x87af3c; init.thumb=1; init.tpidruro=KTHREAD_BASE;
        check(a32jit_run(jit,&init)==A32_EXIT_KTRAP && (init.r[15]&~1u)==RETURN &&
              WORD(head)==head && WORD(head+8)==head+8,"trace list initialization");
    }
}
static U kernel_run(U number,U op,U buf,U size) {
    A32State s={0};
    s.tpidruro=KTHREAD_BASE;
    s.r[0]=op; s.r[1]=buf; s.r[2]=size;
    s.r[13]=TOP-0x100; s.r[14]=RETURN|1; s.r[15]=kernel_entry(number)&~1u; s.thumb=1;
    int why;
    // This private worker has no external tracing consumers. Keep its
    // registrations local, like the NtTraceControl model in the parent.
    struct { U active,callback,context; B guid[16]; } providers[32]={0};
    U saved_lr[8],depth=0;
    for (;;) {
        why=a32jit_run(jit,&s);
        U pc=s.r[15]&~1u;
        if (why!=A32_EXIT_KTRAP || pc==RETURN) break;
        if (pc==hal_irql) s.r[0]=current_irql;
        else if (pc==hal_raise || pc==hal_lower) {
            U next=s.r[0]&255;
            check(next<=15 && (pc==hal_raise?next>=current_irql:next<=current_irql),"IRQL transition");
            s.r[0]=current_irql; current_irql=next;
        }
        else if (pc==ketw_register) {
            U i=0;
            while (i<32 && providers[i].active) i++;
            if (i==32) s.r[0]=0xc000009a;
            else {
                providers[i].active=1;
                providers[i].callback=s.r[1]; providers[i].context=s.r[2];
                memcpy(providers[i].guid,PTR(s.r[0]),16);
                uint64_t handle=i+1;
                memcpy(PTR(s.r[3]),&handle,8);
                s.r[0]=0;
            }
        } else if (pc==ketw_write || pc==ketw_write_ex || pc==ketw_transfer) {
            U i=s.r[0]-1;
            s.r[0]=s.r[1] || i>=32 || !providers[i].active ? 0xc0000008:0;
        } else if (pc==ketw_unregister) {
            U i=s.r[0]-1;
            if (s.r[1] || i>=32 || !providers[i].active) s.r[0]=0xc0000008;
            else { providers[i].active=0; s.r[0]=0; }
        } else if (pc==ketw_enabled || pc==ketw_event) s.r[0]=0;
        else if (pc==expand_stack || pc==expand_stack_ex) {
            // Our full 1 MiB stack is committed. Enter the guest callback
            // directly when its requested working area already fits.
            U target=s.r[0]&~1u,sp=s.r[13];
            if (depth==8 || sp<STACK || sp>TOP || s.r[2]>sp-STACK || kernel_fetch(target)) {
                s.r[0]=0xc000009a;
            } else {
                saved_lr[depth++]=s.r[14];
                s.r[0]=s.r[1]; s.r[14]=KRETURN|1; s.r[15]=target; s.thumb=1;
                continue;
            }
        } else if (pc==KRETURN && depth) {
            s.r[14]=saved_lr[--depth]; s.r[0]=0;
        } else if (pc==kalloc) s.r[0]=kernel_allocate(s.r[1],s.r[2]);
        else if (pc==kfree || pc==kfree_tag) kernel_free(s.r[0],pc==kfree_tag?s.r[1]:0);
        else break;
        s.r[15]=s.r[14]&~1u; s.thumb=s.r[14]&1;
    }
    if (why!=A32_EXIT_KTRAP || (s.r[15]&~1u)!=RETURN) {
        fprintf(stderr,"kernel guest stop reason=%d pc=%x lr=%x info=%x\n",why,s.r[15],s.r[14],s.exit_info);
        _exit(5);
    }
    fprintf(stderr,"kernel service %x class %x len %u result %08x\n",number,op,size,s.r[0]);
    return s.r[0];
}
static int kernel_check(void) {
    kernel_start();
    check(kernel_run(0x183,0x86,KBUF,0)==0xc0000004,"kernel length check");
    check(kernel_run(0x183,0xffffffff,KBUF,0)==0xc0000003,"kernel class check");
    fprintf(stderr,"RM820 native dispatcher checks OK\n");
    return 0;
}

/* Mirror the ABI buffers in the helper's private user address space. The
 * only entry reachable via IPC is NtSetSystemInformation for class 134.
 * Never treat missing initialization or an interpreter failure as success. */
#define KCALL_FD 91
typedef struct { U in_size,out_size,version,status,returned; B input[65536],output[65536]; } GuestCall;
static int kernel_process(const char *disk) {
    alarm(4);
    GuestCall *job=mmap(NULL,sizeof *job,PROT_READ|PROT_WRITE,MAP_SHARED,KCALL_FD,0);
    if (job==MAP_FAILED || !job->in_size || job->in_size>65536 || job->out_size>65536) return 4;
    close(KCALL_FD);
    open_disk(disk);
    kernel_start();
    U in=KBUF+65536,out=KBUF+131072;
    U info[]={in,job->out_size?out:0,job->in_size,job->out_size,job->version};
    memcpy(PTR(KBUF),info,20);
    memcpy(PTR(in),job->input,job->in_size);
    U status=kernel_run(0x183,0x86,KBUF,20);
    U returned=WORD(KBUF+12);
    if (!(status&0x80000000u)) {
        if (returned>job->out_size) return 4;
        memcpy(job->output,PTR(out),returned);
    }
    job->returned=returned;
    job->status=status;
    return 0;
}
static int kernel_forward(U *a) {
    if (!generic || getenv("WP8_DISABLE_KERNEL_CALLS") || a[0]!=0x86 || a[2]!=20) return 0;
    U p=a[1];
    if ((p&3) || !writable(p,20)) { a[0]=0xc0000005; return 1; }
    U in=WORD(p),out=WORD(p+4),is=WORD(p+8),os=WORD(p+12);
    if (!is || is>65536 || os>65536 || !readable(in,is) || (os && !writable(out,os))) {
        a[0]=0xc000000d; return 1;
    }
    int fd=memfd_create("wp8-service",0);
    if (fd<0) return 0;
    if (ftruncate(fd,sizeof(GuestCall))) { close(fd); return 0; }
    GuestCall *job=mmap(NULL,sizeof *job,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if (job==MAP_FAILED) { close(fd); return 0; }
    job->in_size=is; job->out_size=os; job->version=WORD(p+16);
    job->status=0xc0000002;
    memcpy(job->input,PTR(in),is);
    pid_t child=fork();
    if (child==0) {
        prctl(PR_SET_PDEATHSIG,SIGKILL);
        if (dup2(fd,KCALL_FD)<0) _exit(6);
        for (int i=0;i<1024;i++) if (i!=2 && i!=KCALL_FD) close(i);
        execl(SELF_EXE,"wp8nt","--kernel-worker",disk_path,(char *)NULL);
        _exit(6);
    }
    close(fd);
    int result=0,done=0;
    if (child>0) {
        pid_t w;
        do w=waitpid(child,&result,0); while (w<0 && errno==EINTR);
        done=w==child && WIFEXITED(result) && !WEXITSTATUS(result);
    }
    if (done && ((job->status&0x80000000u) || job->returned<=os)) {
        if (!(job->status&0x80000000u) && job->returned) memcpy(PTR(out),job->output,job->returned);
        WORD(p+12)=job->returned;
        a[0]=job->status;
    } else { done=0; fprintf(stderr,"P%u kernel worker unavailable status=%x\n",generic_pid,result); }
    munmap(job,sizeof *job);
    return done;
}
