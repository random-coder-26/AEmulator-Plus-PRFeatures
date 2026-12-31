/* A guest image is selected from a fixed list. No guest path or command
 * line is ever used as a host executable or passed to a shell. */
#ifdef WP8_TEST_EXE
#define SELF_EXE (getenv("WP8_EXE")?getenv("WP8_EXE"):"/proc/self/exe") /* host test builds only */
#else
#define SELF_EXE "/proc/self/exe"
#endif
#include <sys/wait.h>
#include <sys/prctl.h>
static const char *disk_path;
static int wininit,csrss,session_smss,bootprep,data_open,volume_open,secmgr_open;
/* Checkpoint 3: generic guest children of WinInit. A generic runner sets wininit too, so it shares the
 * client-side paths, but its pid, image and command line come from this table. */
static int generic;
static U generic_pid;
static U publish_token(U owner,struct ServiceToken t);
static const char *generic_image;
static const struct { const char *image,*path; U pid; } guest_images[]={
    {"services.exe","C:\\Windows\\system32\\services.exe",52},
    {"lsass.exe","C:\\Windows\\system32\\lsass.exe",60},
};
#define NGUEST_IMAGES (sizeof guest_images/sizeof *guest_images)
/* services.exe starts any number of svchost.exe instances: pids 68, 76, ... */
#define SVCHOST_PID 68
#define SVCHOST_END (SVCHOST_PID+8*SERVICE_CAPACITY)
static U next_svchost=SVCHOST_PID;
static U service_exit_object(U pid);
static U app_exit_object(U pid);
static struct ServiceToken *logon_token(U h);
static int known_service_pid(U pid) {
    if (pid<SVCHOST_PID || pid>=SVCHOST_END || ((pid-SVCHOST_PID)&7)) return 0;
    return session->svc_child_pid[(pid-SVCHOST_PID)/8]==pid;
}
static int known_app_pid(U pid) {
    if (pid<APP_PID_BASE || ((pid-APP_PID_BASE)&7)) return 0;
    U idx=(pid-APP_PID_BASE)/8;
    return idx<APP_MAX && session->apps[idx].pid==pid;
}
static const char *image_of_pid(U pid) {
    if (pid==MOBILEUI_PID) return "MobileUI.exe";
    if (known_app_pid(pid)) return session->apps[(pid-APP_PID_BASE)/8].image;
    if (pid>=SVCHOST_PID && session->ril_pid==pid) return "RILAdaptationService.exe";
    if (pid>=SVCHOST_PID && pid<SVCHOST_END) return "svchost.exe";
    for (U j=0;j<NGUEST_IMAGES;j++) if (guest_images[j].pid==pid) return guest_images[j].image;
    if (ui_probe && pid==4) return "MobileUI.exe";
    return pid==44?"wininit.exe":pid==28?"csrss.exe":pid==12?"bootprep.exe":"smss.exe";
}
static char volume_path[512];
static struct { U record,cursor,size,position; B *data; char pat[128]; } sources[128];
/* Duplicated MainOS file handles share a single immutable stream and seek
 * position. Independent opens have their own allocation and cursor. */
static void source_seek(U i,U pos) {
    for (U j=0;j<128;j++) if (sources[j].data==sources[i].data) sources[j].position=pos;
}
static void source_close(U i) {
    B *data=sources[i].data;
    memset(&sources[i],0,sizeof sources[i]);
    for (U j=0;j<128;j++) if (sources[j].data==data) return;
    free(data);
}
static B *profile_file(U node,U *size) {
    B *r=mft+node*1024,*a=attribute(r,0x80,0,NULL);
    check(a!=NULL,"missing profile data");
    if (a[8]) return stream(r,size);
    U off=u16(a+20);
    *size=u32(a+16);
    check(off<=u32(a+4) && *size<=u32(a+4)-off,"resident stream");
    B *data=malloc(*size+1);
    check(data!=NULL,"profile data");
    memcpy(data,a+off,*size);
    return data;
}
static int dir_match(const char *pat,const char *name) {
    if (!pat || !*pat || !strcmp(pat,"*") || !strcmp(pat,"*.*") || !strcmp(pat,"<") || !strcmp(pat,"<\">")) return 1;
    const char *p=pat,*s=name,*star=NULL,*ss=NULL;
    while (*s) {
        char pc=*p,sc=*s;
        if (pc=='<') pc='*';
        else if (pc=='>') pc='?';
        else if (pc=='"') pc='.';
        if (pc>='A' && pc<='Z') pc+=32;
        if (sc>='A' && sc<='Z') sc+=32;
        if (pc=='?' || pc==sc) { p++; s++; }
        else if (pc=='*') { star=p++; ss=s; }
        else if (star) { p=star+1; s=++ss; }
        else return 0;
    }
    while (*p=='*' || *p=='<' || *p=='"' || *p=='>') p++;
    return !*p;
}
static U enumerate_file(U node,U *cursor,U p,U size,U cls,const char *pat) {
    U hdr=cls==1?64:cls==2?68:cls==3?94:cls==12?12:cls==37?104:0;
    if (!hdr) return 0;
    for (;*cursor<records;(*cursor)++) {
        B *r=mft+1024*(*cursor);
        if (!r[0]) continue;
        for (U off=u16(r+20);off<=1016;) {
            B *a=r+off;
            U type=u32(a),len=u32(a+4);
            if (type==0xffffffff) break;
            check(len>=24 && off+len<=1024 && len<=1024-off,"directory attribute");
            off+=len;
            if (type!=0x30) continue;
            U pos=u16(a+20);
            check(!a[8] && pos+66<=len,"file name attribute");
            B *v=a+pos;
            if (u32(v)!=node || v[65]==2) continue;
            U chars=v[64],bytes=2*chars;
            if (pos+66+bytes>len) continue;
            if (pat && *pat) {
                char ascii[256]; U k=0;
                for (;k<chars && k<255;k++) { U c=u16(v+66+2*k); ascii[k]=c<128?(char)c:'?'; }
                ascii[k]=0;
                if (!dir_match(pat,ascii)) continue;
            }
            if (hdr+bytes>size || !writable(p,hdr+bytes)) return 0;
            memset(PTR(p),0,hdr);
            if (cls==12) {
                WORD(p+4)=*cursor; WORD(p+8)=bytes;
                memcpy(PTR(p+12),v+66,bytes);
                (*cursor)++;
                return hdr+bytes;
            }
            WORD(p+4)=*cursor;
            B *si=attribute(r,0x10,0,NULL);
            if (si && !si[8] && u16(si+20)+36<=u32(si+4)) {
                B *s=si+u16(si+20);
                memcpy(PTR(p+8),s,8);      /* CreationTime */
                memcpy(PTR(p+16),s+24,8);  /* LastAccessTime */
                memcpy(PTR(p+24),s+8,8);   /* LastWriteTime */
                memcpy(PTR(p+32),s+16,8);  /* ChangeTime */
                WORD(p+56)=u32(s+32)|((u16(r+22)&2)?16:0);
            } else {
                memcpy(PTR(p+8),v+8,8);
                memcpy(PTR(p+16),v+32,8);
                memcpy(PTR(p+24),v+16,8);
                memcpy(PTR(p+32),v+24,8);
                WORD(p+56)=(u32(v+56)&0xffff)|((u16(r+22)&2)?16:0);
            }
            B *da=attribute(r,0x80,0,NULL);
            if (da && !(u16(r+22)&2)) {
                uint64_t fsz=da[8]?u64(da+48):u32(da+16),fal=(fsz+4095)&~4095ull;
                memcpy(PTR(p+40),&fsz,8);
                memcpy(PTR(p+48),&fal,8);
            } else {
                memcpy(PTR(p+40),v+48,8);
                memcpy(PTR(p+48),v+40,8);
            }
            WORD(p+60)=bytes;
            memcpy(PTR(p+hdr),v+66,bytes);
            (*cursor)++;
            return hdr+bytes;
        }
    }
    return 0;
}
typedef struct { U pid; char cmd[512]; int created,resumed,process,thread; U status,access,exit_object; pid_t host; int channel; } Child;
#define NCHILDREN SERVICE_CAPACITY
static Child children[NCHILDREN];
#include "process_refs.h"

/* Only reap direct children started by this runner. A closed status
 * channel without a guest exit packet means the runner failed. */
/* ExecMan uses unnamed jobs and completion ports to supervise workers.
 * A job tracks one child in this user-mode implementation. */
#define WP_JOB 0x35000u
static struct AppJob { U used,pid,key,port; B policy[32][112]; } jobs[APP_MAX];
static void job_exit(U pid) {
    for (U j=0;j<APP_MAX;j++) if (jobs[j].used && jobs[j].pid==pid) {
        struct AppJob *job=jobs+j;
        job->pid=0;
        int port=port_index(job->port);
        if (job->port && port>=0) {
            post_to(port,(Packet){job->key,7,0,pid});
            post_to(port,(Packet){job->key,4,0,0});
        }
    }
}
static int job_call(const char *n,U *a) {
    if (!strcmp(n,"NtCreateJobObject") && !a[2] && writable(a[0],4)) {
        for (U j=0;j<APP_MAX;j++) if (!jobs[j].used) {
            jobs[j]=(struct AppJob){.used=1};
            WORD(a[0])=WP_JOB+4*j; a[0]=0; return 1;
        }
        a[0]=0xc000009a; return 1;
    }
    U j=(a[0]-WP_JOB)/4;
    if (j>=APP_MAX || (a[0]&3) || !jobs[j].used) return 0;
    struct AppJob *job=jobs+j;
    if (!strcmp(n,"NtClose")) job->used=0;
    else if (!strcmp(n,"NtQueryInformationJobObject") && a[1]<32 && a[3]<=112 && writable(a[2],a[3]) && readable(a[13],4)) {
        U ret=WORD(a[13]);
        if (ret && !writable(ret,4)) { a[0]=0xc0000005; return 1; }
        memcpy(PTR(a[2]),job->policy[a[1]],a[3]);
        if (ret) WORD(ret)=a[3];
    } else if (!strcmp(n,"NtSetInformationJobObject") && readable(a[2],a[3])) {
        if (a[1]==7 && a[3]==8) {
            job->key=WORD(a[2]); job->port=WORD(a[2]+4);
            fprintf(stderr,"job %u completion port %x key %x\n",j,job->port,job->key);
        } else if (a[1]<32 && a[3] && a[3]<=112) {
            /* Retain advisory scheduling settings for this emulated job. */
            memcpy(job->policy[a[1]],PTR(a[2]),a[3]);
        } else return 0;
    } else if (!strcmp(n,"NtAssignProcessToJobObject") && a[1]>=APP_HANDLE_BASE && a[1]<APP_THREAD_BASE &&
               known_app_pid(APP_PID_BASE+a[1]-APP_HANDLE_BASE)) {
        job->pid=APP_PID_BASE+a[1]-APP_HANDLE_BASE;
        int port=port_index(job->port);
        if (job->port && port>=0) post_to(port,(Packet){job->key,6,0,job->pid});
        fprintf(stderr,"job %u assigned P%u\n",j,job->pid);
    } else if (strcmp(n,"NtTerminateJobObject") || job->pid) return 0;
    a[0]=0; return 1;
}
static void poll_children(void) {
    if (!generic || (generic_pid!=52 && !session->launch_ui)) return;
    for (U i=0;i<NCHILDREN;i++) {
        Child *c=children+i;
        if (!c->host || waitpid(c->host,NULL,WNOHANG)!=c->host) continue;
        U status;
        c->status=recv(c->channel,&status,sizeof status,MSG_DONTWAIT)==sizeof status?status:0xc0000001;
        close(c->channel); c->channel=-1; c->host=0;
        if (c->pid>=APP_PID_BASE) {
            __atomic_store_n(&session->apps[(c->pid-APP_PID_BASE)/8].exit_status,c->status,__ATOMIC_RELEASE);
            job_exit(c->pid);
            /* The producer has exited. A later client may reuse its display slot. */
            for (U j=0;j<4;j++) {
                struct ClientFrame *f=&session->client_frames[j];
                if (__atomic_load_n(&f->pid,__ATOMIC_ACQUIRE)!=c->pid) continue;
                __atomic_store_n(&f->seq,0,__ATOMIC_RELEASE);
                __atomic_store_n(&f->pid,0,__ATOMIC_RELEASE);
            }
            fprintf(stderr,"app child %u (%s) exited %08x\n",c->pid,image_of_pid(c->pid),c->status);
        } else {
            if (c->status) __atomic_add_fetch(&session->failed_children,1,__ATOMIC_RELEASE);
            fprintf(stderr,"guest child %u exited %08x\n",c->pid,c->status);
        }
        for (U j=0;j<256;j++) {
            U owner=c->pid;
            __atomic_compare_exchange_n(&session->tokens[j].owner,&owner,0,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
        }
        if (c->exit_object) __atomic_store_n(&session->sy[c->exit_object-1].count,1,__ATOMIC_RELEASE);
    }
}
static int duplicate_child(U *a) {
    ProcessRef *src=process_ref(a[1]);
    U slot,access,attrs=0;
    if (src) {
        if (!src->slot_plus_one) { a[0]=0xc0000008; return 1; }
        slot=src->slot_plus_one-1; access=src->access; attrs=src->attrs;
    } else {
        slot=(a[1]-0x800u)/16;
        if (slot>=NCHILDREN || (a[1]&15)) return 0;
        if (!children[slot].process) { a[0]=0xc0000008; return 1; }
        access=children[slot].access;
    }
    if (!readable(a[13],12) || !writable(a[3],4)) { a[0]=0xc0000005; return 1; }
    U flags=WORD(a[13]+8);
    if (flags&~7u) { a[0]=0xc000000d; return 1; }
    U h=new_ref(slot,(flags&2)?access:WORD(a[13]),(flags&4)?attrs:WORD(a[13]+4));
    if (!h) { a[0]=0xc000009a; return 1; }
    WORD(a[3])=h;
    if (flags&1) {
        if (src) *src=(ProcessRef){0};
        else children[slot].process=0;
    }
    fprintf(stderr,"duplicate child %u handle %x -> %x flags %x\n",children[slot].pid,a[1],h,flags);
    a[0]=0; return 1;
}

static U source_record(U h) {
    U i=(h-0xb00)/4;
    return !(h&3) && i<128 && sources[i].data?sources[i].record:0;
}
static int process_call(const char *n,U *a) {
    if (!strcmp(n,"NtIsProcessInJob")) { a[0]=0x00000123; return 1; }
    U slot=(a[0]==0x810 || a[0]==0x814);
    if (!strcmp(n,"NtCreateUserProcess")) slot=session_smss && children[0].pid==28;
    int app_spawner=session->launch_ui && generic && generic_pid>=68;
    if (app_spawner && job_call(n,a)) return 1;
    int spawner=wininit && (!generic || generic_pid==52 || app_spawner); // WinInit, services.exe, LaunchAppSvc
    if (spawner) {
        slot=(a[0]>=0x800 && a[0]<0x800+16*NCHILDREN)?(a[0]-0x800)/16:0;
        if (!strcmp(n,"NtCreateUserProcess")) {
            /* LaunchAppSvc drops local handles after duplication. An unrelated
               live child in the last slot must not block a later launch. */
            if (app_spawner) poll_children();
            for (slot=0;slot<NCHILDREN;slot++) {
                Child *c=children+slot;
                if (!c->created || (app_spawner && !c->thread && !c->process && !c->host && !referenced(slot))) break;
            }
            if (slot==NCHILDREN) { a[0]=0xc000009a; return 1; }
        }
    }
    /* ExecMan retains a local reference to the application while waiting
       for its exit. Process handles are stable per PID for this session. */
    if (app_spawner && !strcmp(n,"NtDuplicateObject") && a[0]==~0u &&
        a[2]==~0u && a[1]>=APP_HANDLE_BASE && a[1]<APP_THREAD_BASE &&
        known_app_pid(APP_PID_BASE+a[1]-APP_HANDLE_BASE) && readable(a[13],12)) {
        if (!writable(a[3],4)) { a[0]=0xc0000005; return 1; }
        if (WORD(a[13]+8)&~7u) { a[0]=0xc000000d; return 1; }
        WORD(a[3])=a[1];
        fprintf(stderr,"P%u retained application handle %x\n",generic_pid,a[1]);
        a[0]=0; return 1;
    }
    // LaunchApplicationSvc hands a guest process reference to Navigation
    // and ExecMan by duplicating it into the receiving service host.
    if (app_spawner && !strcmp(n,"NtDuplicateObject") && a[0]==~0u &&
        readable(a[13],12) && (known_service_pid(a[2]-0x7f00) ||
        (a[2]>=APP_HANDLE_BASE && a[2]<APP_THREAD_BASE && known_app_pid(APP_PID_BASE+a[2]-APP_HANDLE_BASE)))) {
        U recipient=a[2]>=APP_HANDLE_BASE?APP_PID_BASE+a[2]-APP_HANDLE_BASE:a[2]-0x7f00;
        U src=a[1],idx=(src-0x800)/16;
        U pid=(src>=APP_HANDLE_BASE && src<APP_THREAD_BASE)?APP_PID_BASE+src-APP_HANDLE_BASE:src-0x7f00;
        if ((known_service_pid(recipient) || known_app_pid(recipient)) && idx<NCHILDREN && (src&15)==4 && children[idx].thread && known_app_pid(children[idx].pid)) {
            Child *c=&children[idx];
            U ai=(c->pid-APP_PID_BASE)/8,flags=WORD(a[13]+8);
            if (!writable(a[3],4)) { a[0]=0xc0000005; return 1; }
            if (flags&~7u) { a[0]=0xc000000d; return 1; }
            memcpy(session->apps[ai].cmd,c->cmd,sizeof c->cmd);
            __atomic_store_n(&session->apps[ai].thread_owner,recipient,__ATOMIC_RELEASE);
            WORD(a[3])=APP_THREAD_BASE+4*ai;
            if (flags&1) c->thread=0;
            fprintf(stderr,"P%u duplicated initial thread P%u into P%u handle=%x\n",generic_pid,c->pid,recipient,WORD(a[3]));
            a[0]=0; return 1;
        }
        if (idx<NCHILDREN && !(src&15) && children[idx].process) pid=children[idx].pid;
        if (known_app_pid(pid) || known_service_pid(pid)) {
            if (!writable(a[3],4)) { a[0]=0xc0000005; return 1; }
            U flags=WORD(a[13]+8);
            if (flags&~7u) { a[0]=0xc000000d; return 1; }
            WORD(a[3])=known_app_pid(pid)?APP_HANDLE_BASE+(pid-APP_PID_BASE):0x7f00+pid;
            if ((flags&1) && idx<NCHILDREN) children[idx].process=0;
            fprintf(stderr,"P%u duplicated process P%u into P%u handle=%x\n",generic_pid,pid,recipient,WORD(a[3]));
            a[0]=0; return 1;
        }
    }
    if (!strcmp(n,"NtDuplicateObject") && a[0]==~0u && a[2]==~0u &&
        !(a[1]&3) && (a[1]-0xb00u)/4<128 && sources[(a[1]-0xb00u)/4].data) {
        U i=(a[1]-0xb00u)/4,j=0;
        if (!writable(a[3],4) || !readable(a[13],12)) { a[0]=0xc0000005; return 1; }
        while (j<128 && sources[j].record) j++;
        if (j==128) { a[0]=0xc000009a; return 1; }
        sources[j]=sources[i];
        WORD(a[3])=0xb00+4*j;
        fprintf(stderr,"P%u duplicate MainOS file %x -> %x bytes=%u\n",generic_pid,a[1],WORD(a[3]),sources[j].size);
        if (WORD(a[13]+8)&1) source_close(i);
        a[0]=0; return 1;
    }
    if (generic && (generic_pid==52 || app_spawner) && !strcmp(n,"NtDuplicateObject") && a[0]==~0u && (a[2]==~0u || a[2]==0x7f00+generic_pid))
        return duplicate_child(a);
    /* ExecMan resumes a suspended app via the duplicated thread. The
       recipient hosts its runner, retaining the original guest parent. */
    U ai=(a[0]-APP_THREAD_BASE)/4;
    int remote_thread=app_spawner && ai<APP_MAX && !(a[0]&3) &&
        __atomic_load_n(&session->apps[ai].thread_owner,__ATOMIC_ACQUIRE)==generic_pid;
    if (remote_thread && !strcmp(n,"NtClose")) {
        __atomic_store_n(&session->apps[ai].thread_owner,0,__ATOMIC_RELEASE);
        a[0]=0; return 1;
    }
    if (remote_thread && !strcmp(n,"NtResumeThread")) {
        if (a[1] && !writable(a[1],4)) { a[0]=0xc0000005; return 1; }
        for (slot=0;slot<NCHILDREN && children[slot].created && (children[slot].host || !children[slot].resumed || children[slot].process || referenced(slot));slot++);
        if (slot==NCHILDREN) { a[0]=0xc000009a; return 1; }
        children[slot]=(Child){.pid=session->apps[ai].pid,.thread=1,.created=1,
            .exit_object=session->app_exit[ai]};
        memcpy(children[slot].cmd,session->apps[ai].cmd,sizeof children[slot].cmd);
        a[0]=0x804+16*slot;
    }
    ProcessRef *ref=generic && (generic_pid==52 || app_spawner)?process_ref(a[0]):NULL;
    if (ref && (!strcmp(n,"NtClose") || !strcmp(n,"NtQueryInformationProcess") ||
                !strcmp(n,"NtWaitForSingleObject"))) {
        if (!ref->slot_plus_one) { a[0]=0xc0000008; return 1; }
        if (!strcmp(n,"NtClose")) { *ref=(ProcessRef){0}; a[0]=0; return 1; }
        slot=ref->slot_plus_one-1;
    } else ref=NULL;
    Child *child=children+slot;
    int proc_handle=ref || (a[0]==0x800+slot*16 && child->process);
    U handle=0x800+slot*16;
    if (csrss && a[0]==0x824 && (session->wininit_handles&2) && !strcmp(n,"NtResumeThread")) {
        handle=0x820;
        if (!child->created) {
            child->created=child->thread=child->process=1;
            child->pid=44;
            strcpy(child->cmd,session->wininit_cmd);
        }
    }
    U index=(a[0]-0xb00)/4;
    U source_dir=(index<128 && !(a[0]&3))?sources[index].record:0;
    if (!strcmp(n,"NtCreateUserProcess") && !bootprep && (!child->created || (!child->thread && !child->process && !referenced(slot) && !child->host))) {
        U sp=a[13];
        check(writable(sp,28) && writable(a[0],4) && writable(a[1],4),"create process arguments");
        U params=WORD(sp+16),ci=WORD(sp+20),attrs=WORD(sp+24);
        char path[512],cmd[512];
        check(writable(params,72) && guest_name(params+56,path) && guest_name(params+64,cmd),"child parameters");
        fprintf(stderr,"create suspended %s (%s)\n",path,cmd);
        if (csrss) return 0;
        memset(child,0,sizeof *child);
        child->access=a[2];
        if (session_smss && slot) {
            if (strcasecmp(path,"\\??\\C:\\Windows\\System32\\wininit.exe")) return 0;
            child->pid=44;
        } else if (session_smss) {
            if (strcasecmp(path,"\\??\\C:\\Windows\\System32\\csrss.exe")) return 0;
            child->pid=28;
        } else if (!strcasecmp(path,"\\??\\C:\\Windows\\System32\\BootPrep.exe") && !strcmp(cmd,"BootPrep")) child->pid=12;
        else if (!strcasecmp(path,"C:\\Windows\\System32\\smss.exe") && nsections &&
                 !strncasecmp(cmd,path,strlen(path)) && strlen(cmd)<sizeof child->cmd) child->pid=20;
        else if (generic && app_spawner) {
            const char *rel=path;
            if (!strncasecmp(rel,"\\??\\C:\\",7)) rel+=7;
            else if (!strncasecmp(rel,"C:\\",3)) rel+=3;
            if (find_mft_path(rel)>=records) return 0;
            if (strlen(cmd)>=sizeof child->cmd || strlen(rel)>=sizeof session->apps[0].image) return 0;
            // Reserve app slot zero for the session process. Creation and
            // resume still come from the firmware launch service.
            int shell=!strcasecmp(rel,"Windows\\System32\\MobileUI.exe");
            U idx=shell?0:1+__atomic_fetch_add(&session->app_count,1,__ATOMIC_ACQ_REL);
            if (shell && session->apps[0].pid) return 0;
            if (idx>=APP_MAX) return 0;
            child->pid=APP_PID_BASE+idx*8;
            child->exit_object=app_exit_object(child->pid);
            session->apps[idx].exit_status=0x103;
            session->apps[idx].parent=generic_pid;
            session->apps[idx].slot=slot;
            snprintf(session->apps[idx].image,sizeof session->apps[idx].image,"%s",rel);
            __atomic_store_n(&session->apps[idx].pid,child->pid,__ATOMIC_RELEASE);
            fprintf(stderr,"guest create P%u -> P%u image=%s cmd=%s\n",generic_pid,child->pid,rel,cmd);
        } else if (generic && spawner) {
            int ril=!strcasecmp(path,"C:\\Windows\\System32\\RILAdaptationService.exe");
            if ((ril ? session->ril_pid!=0 : strcasecmp(path,"C:\\Windows\\System32\\svchost.exe")) || strncasecmp(cmd,path,strlen(path)) ||
                strlen(cmd)>=sizeof child->cmd || next_svchost>=SVCHOST_END) return 0;
            child->pid=next_svchost; next_svchost+=8;
            if (ril) session->ril_pid=child->pid;
            if (!ril && generic_pid==52 && !strcasecmp(cmd+strlen(path)," -k RPCSS"))
                session->rpc_host=child->pid;
        } else if (wininit && !generic) {
            U j=0;
            while (j<NGUEST_IMAGES && strcasecmp(path,guest_images[j].path)) j++;
            if (j==NGUEST_IMAGES || strncasecmp(cmd,path,strlen(path))) return 0;
            for (U k=0;k<NCHILDREN;k++) check(children[k].pid!=guest_images[j].pid,"duplicate guest child");
            child->pid=guest_images[j].pid;
        } else return 0;
        if (child->pid!=12) {
            check(readable(params,76),"process environment pointer");
            U src=WORD(params+72),len=0;
            do {
                check(len<sizeof session->env && readable(src+len,2),"process environment");
                memcpy(session->env+len,PTR(src+len),2);
                len+=2;
            } while (len<4 || u32(session->env+len-4));
            session->env_size=len;
        }
        strcpy(child->cmd,cmd);
        check(WORD(sp+12)==1 && writable(ci,72) && WORD(ci)==72 && writable(attrs,4),"create info");
        U size=WORD(attrs);
        check(size<=512 && (size&15)==4 && writable(attrs,size),"process attributes");
        for (U j=4;j<size;j+=16) {
            U kind=WORD(attrs+j),len=WORD(attrs+j+4),p=WORD(attrs+j+8);
            if (generic && kind==0x60002 && len==4) {
                struct ServiceToken *tok=logon_token(p);
                if (tok) {
                    if (child->pid>=SVCHOST_PID && child->pid<SVCHOST_END) session->primary[(child->pid-SVCHOST_PID)/8]=*tok;
                    else if (known_app_pid(child->pid)) session->apps[(child->pid-APP_PID_BASE)/8].primary=*tok;
                }
            }
            if (kind==0x10003) {
                check(len==8 && writable(p,len),"child IDs");
                WORD(p)=child->pid; WORD(p+4)=child->pid+4;
            } else if (kind==6) {
                check(len==48 && writable(p,len),"section image information");
                U bytes;
                B *b=read_system(image_of_pid(child->pid),&bytes);
                check(bytes>=512 && u32(b+60)<=bytes-248,"BootPrep header");
                B *pe=b+u32(b+60),*opt=pe+24;
                memset(PTR(p),0,len);
                WORD(p)=u32(opt+28)+u32(opt+16);
                WORD(p+8)=u32(opt+72); WORD(p+12)=u32(opt+76);
                WORD(p+16)=u16(opt+68); WORD(p+20)=u16(opt+50)|(u16(opt+48)<<16);
                WORD(p+28)=u16(pe+22)|(u16(opt+70)<<16);
                WORD(p+32)=u16(pe+4)|0x10000;
                WORD(p+40)=bytes; WORD(p+44)=u32(opt+64);
                free(b);
            } else if (!(kind&0x20000)) return 0;
        }
        if (spawner) {
            // Success state: no file or section handle to close, the child's PEB and parameters.
            memset(PTR(ci+8),0,64);
            WORD(ci+24)=0x21000000; WORD(ci+40)=PEB;
        }
        WORD(ci+4)=6; // PsCreateSuccess
        WORD(a[0])=handle; WORD(a[1])=handle+4;
        child->created=child->process=child->thread=1;
        if (wininit && !generic) session->child_pid[slot]=child->pid;
        else if (spawner && generic_pid==52) {
            session->svc_child_pid[slot]=child->pid;
            U console=WORD(params+16);
            fprintf(stderr,"SCM child %u console %08x\n",child->pid,console);
            session->console[slot]=console;
            child->exit_object=service_exit_object(child->pid);
        } else if (app_spawner) {
            fprintf(stderr,"APP child %u (%s) from P%u\n",child->pid,image_of_pid(child->pid),generic_pid);
        }
        if (child->pid==44) {
            strcpy(session->wininit_cmd,cmd);
            session->wininit_time=system_time();
            session->wininit_created=1;
        }
    } else if (generic && generic_pid==52 && proc_handle && !strcmp(n,"NtTerminateProcess")) {
        poll_children();
        if (child->resumed && !child->host) { a[0]=0xc000010a; return 1; }
        if (!child->resumed && known_service_pid(child->pid)) {
            child->status=a[1]; child->resumed=1;
            if (child->exit_object) __atomic_store_n(&session->sy[child->exit_object-1].count,1,__ATOMIC_RELEASE);
            a[0]=0; return 1;
        }
        return 0;
    } else if (generic && generic_pid==52 && proc_handle && known_service_pid(child->pid) &&
               !strcmp(n,"NtOpenProcessToken")) {
        struct ServiceToken copy=session->primary[(child->pid-SVCHOST_PID)/8];
        if (!copy.type) return 0;
        if (!writable(a[2],4)) { a[0]=0xc0000005; return 1; }
        copy.access=a[1];
        U h=publish_token(generic_pid,copy);
        if (h) WORD(a[2])=h;
        a[0]=h?0:0xc000009a; return 1;
    } else if (!strcmp(n,"NtSetInformationProcess") && a[0]==handle && child->process &&
               child->pid==44 && a[1]==29 && a[3]==4 && readable(a[2],4)) {
        session->wininit_critical=WORD(a[2])&1;
        fprintf(stderr,"WinInit critical=%u\n",session->wininit_critical);
    } else if (!strcmp(n,"NtQueryInformationProcess") && proc_handle && a[1]==43 && child->pid>=68) {
        // ProcessImageFileNameWin32: inline ARM32 UNICODE_STRING and UTF-16 payload.
        char path[200];
        const char *img=image_of_pid(child->pid);
        if (strchr(img,'\\')) snprintf(path,sizeof path,"C:\\%s",img);
        else snprintf(path,sizeof path,"C:\\Windows\\System32\\%s",img);
        U bytes=8+2*(strlen(path)+1);
        if (!readable(a[13],4)) { a[0]=0xc0000005; return 1; }
        U ret=WORD(a[13]);
        if (ret && !writable(ret,4)) { a[0]=0xc0000005; return 1; }
        if (ret) WORD(ret)=bytes;
        if (a[3]<bytes) { a[0]=0xc0000004; return 1; }
        if (!writable(a[2],bytes)) { a[0]=0xc0000005; return 1; }
        WORD(a[2])=(bytes-10)|((bytes-8)<<16);
        WORD(a[2]+4)=a[2]+8;
        for (U j=0;j<(bytes-8)/2;j++) { PTR(a[2]+8)[2*j]=path[j]; PTR(a[2]+8)[2*j+1]=0; }
    } else if (!strcmp(n,"NtQueryInformationProcess") && proc_handle && !a[1]) {
        poll_children();
        U basic[]={child->resumed?child->status:0x103,PEB,1,8,child->pid,WORD(TEB+32)};
        check(a[3]==sizeof basic && writable(a[2],a[3]) && writable(a[13],4),"process basic info");
        memcpy(PTR(a[2]),basic,sizeof basic);
        U ret=WORD(a[13]);
        if (ret) { check(writable(ret,4),"process info result"); WORD(ret)=sizeof basic; }
    } else if (!strcmp(n,"NtOpenFile") && bootprep && readable(a[2],24)) {
        char path[512];
        if (!guest_name(WORD(a[2]+8),path) || strcasecmp(path,"\\??\\C:\\Data")) return 0;
        check(writable(a[0],4) && writable(a[3],8),"Data directory");
        WORD(a[0])=0x980; WORD(a[3])=0; WORD(a[3]+4)=1;
        data_open=1;
    } else if (!strcmp(n,"NtOpenFile") && wininit && readable(a[2],24) && WORD(a[2]+4) && !(WORD(a[2]+4)&3)) {
        U root=WORD(a[2]+4);
        char path[512];
        if (!guest_name(WORD(a[2]+8),path) || path[0]) return 0;
        if (!writable(a[0],4) || !writable(a[3],8)) { a[0]=0xc0000005; return 1; }
        if ((root-DIR_HANDLE_BASE)/4<ndirs) {
            directories[(root-DIR_HANDLE_BASE)/4].open++;
            WORD(a[0])=root; WORD(a[3])=0; WORD(a[3]+4)=1;
            a[0]=0; return 1;
        }
        if ((root-0xb00u)/4<128 && sources[(root-0xb00u)/4].record) {
            U i=0;
            while (i<128 && sources[i].record) i++;
            if (i==128) { a[0]=0xc000009a; return 1; }
            sources[i].record=sources[(root-0xb00u)/4].record;
            sources[i].cursor=sources[i].position=0;
            WORD(a[0])=0xb00+4*i; WORD(a[3])=0; WORD(a[3]+4)=1;
            a[0]=0; return 1;
        }
        return 0;
    } else if (!strcmp(n,"NtOpenFile") && wininit && readable(a[2],24) && !WORD(a[2]+4)) {
        char path[512];
        if (!guest_name(WORD(a[2]+8),path)) return 0;
        const char *rel=NULL;
        if (!strncasecmp(path,"\\??\\C:\\",7)) rel=path+7;
        else if (!strncasecmp(path,"\\Device\\HarddiskVolume1\\",24)) rel=path+24;
        else return 0;
        const char *sys32="Windows\\System32\\";
        if (!strncasecmp(rel,sys32,17) && rel[17] && !strchr(rel+17,'\\')) return 0;
        if (!session->launch_ui && !strncasecmp(rel,"Windows\\Fonts",13)) return 0;
        if (!writable(a[0],4) || !writable(a[3],8)) { a[0]=0xc0000005; return 1; }
        if (!strncasecmp(rel,"Data\\",5) || (session->launch_ui && (!strncasecmp(rel,"Programs\\",9) || !strncasecmp(rel,"Windows\\ServiceProfiles\\",24) || !strncasecmp(rel,"Windows\\System32\\Microsoft\\Protect",34)))) {
            char norm[512];
            snprintf(norm,sizeof norm,"\\??\\C:\\%s",rel);
            U nlen=(U)strlen(norm);
            while (nlen>12 && norm[nlen-1]=='\\') norm[--nlen]=0;
            U i=0;
            while (i<ndirs && strcasecmp(directories[i].path,norm)) i++;
            if (i==ndirs && session->launch_ui && ndirs<NPROFILES &&
                (!strcasecmp(norm,"\\??\\C:\\Data\\SharedData\\Sru") ||
                 !strcasecmp(norm,"\\??\\C:\\Data\\SharedData\\ServiceProfiles") ||
                 !strcasecmp(norm,"\\??\\C:\\Data\\Users\\System"))) {
                strcpy(directories[i].path,norm);
                directories[i].info[32]|=16;
                ndirs++;
            }
            if (i<ndirs) {
                directories[i].open++;
                WORD(a[0])=DIR_HANDLE_BASE+4*i; WORD(a[3])=0; WORD(a[3]+4)=1;
                a[0]=0; return 1;
            }
            if (!strncasecmp(rel,"Data\\",5)) { a[0]=0xc0000034; return 1; }
        }
        char copy[512];
        if (session->launch_ui && !strncasecmp(rel,"Programs\\DefApps\\Microsoft",26))
            snprintf(copy,sizeof copy,"PROGRAMS\\PHONEPROVISIONER\\Microsoft%s",rel+26);
        else if (session->launch_ui && !strncasecmp(rel,"Programs\\DefApps\\OEM",20))
            snprintf(copy,sizeof copy,"PROGRAMS\\PHONEPROVISIONER_OEM\\OEM%s",rel+20);
        else snprintf(copy,sizeof copy,"%s",rel);
        U node=5;
        char *save=NULL;
        for (char *part=strtok_r(copy,"\\",&save);part;part=strtok_r(NULL,"\\",&save)) {
            U j=0;
            for (;j<records;j++) if (mft[j*1024] && attribute(mft+j*1024,0x30,node,part)) break;
            if (j==records) { a[0]=0xc0000034; return 1; }
            node=j;
        }
        U i=0;
        while (i<128 && sources[i].record) i++;
        if (i==128) { a[0]=0xc000009a; return 1; }
        if (!(u16(mft+node*1024+22)&2)) sources[i].data=profile_file(node,&sources[i].size);
        sources[i].record=node; sources[i].cursor=sources[i].position=0;
        WORD(a[0])=0xb00+4*i; WORD(a[3])=0; WORD(a[3]+4)=1;
        a[0]=0; return 1;
    } else if (!strcmp(n,"NtClose") && a[0]==0x980 && data_open) {
        data_open=0;
    } else if (!strcmp(n,"NtFsControlFile") && a[0]==0x980 && data_open) {
        U sp=a[13]; check(writable(sp,24),"fsctl args");
        if (WORD(sp+4)!=0x900a8) return 0;
        U io=WORD(sp),out=WORD(sp+16),cap=WORD(sp+20);
        B buf[16384];
        U len;
        B *attr=attribute(mft+1024*find_record(5,"Data"),0xc0,0,NULL);
        check(attr && !attr[8],"Data reparse point");
        U pos=u16(attr+20); len=u32(attr+16);
        check(len<=sizeof buf && pos+len<=u32(attr+4),"reparse attribute");
        memcpy(buf,attr+pos,len);
        if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
        check(len>=16 && u16(buf+4)+8==len,"reparse data");
        if (len>cap) {
            if (cap>=8 && writable(out,8)) memcpy(PTR(out),buf,8);
            WORD(io)=a[0]=cap>=8?0x80000005:0xc0000023; WORD(io+4)=cap>=8?8:0;
            return 1;
        }
        if (!writable(out,len)) { a[0]=0xc0000005; return 1; }
        U off=16+u16(buf+8),bytes=u16(buf+10);
        check(u32(buf)==0xa0000003 && off+bytes<=len && !(bytes&1) && bytes>=4 && bytes<=1022,"mount point");
        volume_path[bytes/2]=0;
        for (U j=0;j<bytes;j+=2) volume_path[j/2]=buf[off+j];
        if (volume_path[bytes/2-1]=='\\') volume_path[bytes/2-1]=0;
        memcpy(PTR(out),buf,len);
        WORD(io)=0; WORD(io+4)=len;
    } else if (!strcmp(n,"NtCreateFile") && (bootprep || wininit) && readable(a[2],24)) {
        char path[512];
        if (!guest_name(WORD(a[2]+8),path)) return 0;
        if (!strcasecmp(path,"\\??\\SecMgr") || !strcasecmp(path,"\\Device\\SecMgr")) {
            if (!writable(a[0],4) || !writable(a[3],8)) { a[0]=0xc0000005; return 1; }
            WORD(a[0])=0x988; WORD(a[3])=0; WORD(a[3]+4)=1;
            secmgr_open++;
            a[0]=0; return 1;
        }
        if (volume_path[0] && !strcasecmp(path,volume_path)) {
            if (!writable(a[0],4) || !writable(a[3],8)) { a[0]=0xc0000005; return 1; }
            WORD(a[0])=0x984; WORD(a[3])=0; WORD(a[3]+4)=1;
            volume_open=1;
            a[0]=0; return 1;
        }
        if (session->launch_ui && !strncasecmp(path,"\\??\\C:\\Windows\\System32\\Microsoft\\Protect",41) && readable(a[13],20)) {
            if (!writable(a[0],4) || !writable(a[3],8)) { a[0]=0xc0000005; return 1; }
            U disp=WORD(a[13]+12),opts=WORD(a[13]+16);
            char norm[512];
            snprintf(norm,sizeof norm,"%s",path);
            U nlen=(U)strlen(norm);
            while (nlen>41 && norm[nlen-1]=='\\') norm[--nlen]=0;
            U i=0;
            while (i<ndirs && strcasecmp(directories[i].path,norm)) i++;
            if (disp==1 && i==ndirs) { WORD(a[3]+4)=0; WORD(a[3])=a[0]=0xc0000034; return 1; }
            if (disp==2 && i<ndirs) { WORD(a[3]+4)=4; WORD(a[3])=a[0]=0xc0000035; return 1; }
            if (i==ndirs) {
                if (ndirs>=NPROFILES) { WORD(a[3])=a[0]=0xc000009a; return 1; }
                strcpy(directories[i].path,norm);
                directories[i].size=0;
                if (opts&1) directories[i].info[32]|=16;
                ndirs++;
                WORD(a[3]+4)=2;
            } else {
                if (disp==4 || disp==5) directories[i].size=0;
                WORD(a[3]+4)=(disp==4 || disp==5)?3:1;
            }
            directories[i].position=0;
            directories[i].open++;
            WORD(a[0])=DIR_HANDLE_BASE+4*i; WORD(a[3])=0; a[0]=0; return 1;
        }
        if (wininit && readable(a[13],20)) fprintf(stderr,"WinInit file disposition %x flags %x\n",WORD(a[13]+12),WORD(a[13]+16));
        if (!strncasecmp(path,"\\??\\C:\\Windows\\ServiceProfiles\\",31) && readable(a[13],20) && !(WORD(a[13]+16)&1)) {
            a[0]=0xc0000034; return 1;
        }
        /* PackageManager opens existing XML with OPEN_ALWAYS and requests
           write access even for parsing. profile_file supplies a private copy. */
        static const char manifests[]="\\??\\C:\\Windows\\System32\\Manifests\\";
        int manifest=session->launch_ui && !strncasecmp(path,manifests,sizeof manifests-1) &&
            !strchr(path+sizeof manifests-1,'\\') && strlen(path)>sizeof manifests+3 &&
            !strcasecmp(path+strlen(path)-4,".xml") && readable(a[13],20) &&
            WORD(a[13]+12)==3 && !(WORD(a[13]+16)&1);
        if (wininit && !manifest && (!readable(a[13],20) || (WORD(a[13]+12)!=1 && WORD(a[13]+12)!=2) || (a[1]&0x40000116))) return 0;
        if (!strncasecmp(path,"\\??\\C:\\Data\\",12) || (session->launch_ui && (WORD(a[13]+16)&1) && (!strncasecmp(path,"\\??\\C:\\Programs\\",16) || !strncasecmp(path,"\\??\\C:\\Windows\\ServiceProfiles\\",31)))) {
            check(writable(a[13],20) && writable(a[0],4) && writable(a[3],8),"Data create arguments");
            U disposition=WORD(a[13]+12),opts=WORD(a[13]+16);
            fprintf(stderr,"Data request disposition=%x options=%x\n",disposition,opts);
            if (disposition==1) {
                char norm[512];
                snprintf(norm,sizeof norm,"%s",path);
                U nlen=(U)strlen(norm);
                while (nlen>11 && norm[nlen-1]=='\\') norm[--nlen]=0;
                if (!strcasecmp(norm,"\\??\\C:\\Data")) {
                    WORD(a[0])=0x980; WORD(a[3])=0; WORD(a[3]+4)=1;
                    data_open=1; a[0]=0; return 1;
                }
                U i=0;
                while (i<ndirs && strcasecmp(directories[i].path,norm)) i++;
                if (i==ndirs) { WORD(a[3]+4)=0; WORD(a[3])=a[0]=0xc0000034; return 1; }
                directories[i].open++;
                WORD(a[0])=DIR_HANDLE_BASE+4*i; WORD(a[3])=0; WORD(a[3]+4)=1;
                a[0]=0; return 1;
            }
            int mkdir_only=(opts&1) && disposition==2 && session->launch_ui;
            if (!mkdir_only && !((opts&1) && disposition==3) && !((opts&0x10) && disposition==5)) return 0;
            U i=0;
            while (i<ndirs && strcasecmp(directories[i].path,path)) i++;
            if (mkdir_only && i<ndirs) {
                WORD(a[3]+4)=4;
                WORD(a[3])=a[0]=0xc0000035;
                return 1;
            }
            if (i>=NPROFILES) { WORD(a[3])=a[0]=0xc000009a; return 1; }
            WORD(a[3]+4)=i<ndirs?1:2;
            if (i==ndirs) { strcpy(directories[i].path,path); ndirs++; }
            if (mkdir_only) directories[i].info[32]|=16;
            directories[i].open++;
            WORD(a[0])=DIR_HANDLE_BASE+4*i;
            WORD(a[3])=a[0]=0;
            return 1;
        }
        if (!strncasecmp(path,"\\??\\C:\\",7)) {
            check(writable(a[13],20) && writable(a[0],4) && writable(a[3],8),"source directory");
            char copy[512];
            if (session->launch_ui && !strncasecmp(path+7,"Programs\\DefApps\\Microsoft",26))
                snprintf(copy,sizeof copy,"PROGRAMS\\PHONEPROVISIONER\\Microsoft%s",path+7+26);
            else if (session->launch_ui && !strncasecmp(path+7,"Programs\\DefApps\\OEM",20))
                snprintf(copy,sizeof copy,"PROGRAMS\\PHONEPROVISIONER_OEM\\OEM%s",path+7+20);
            else snprintf(copy,sizeof copy,"%s",path+7);
            U node=5;
            char *save=NULL;
            for (char *part=strtok_r(copy,"\\",&save);part;part=strtok_r(NULL,"\\",&save))
            {
                U j=0;
                for (;j<records;j++) if (mft[j*1024] && attribute(mft+j*1024,0x30,node,part)) break;
                if (j==records) { a[0]=0xc0000034; return 1; }
                node=j;
            }

            if (wininit && WORD(a[13]+12)==2) {
                WORD(a[3])=a[0]=0xc0000035;
                WORD(a[3]+4)=4;
                return 1;
            }
            U i=0;
            while (i<128 && sources[i].record) i++;
            check(i<128,"profile handles");
            if (!(u16(mft+node*1024+22)&2)) sources[i].data=profile_file(node,&sources[i].size);
            sources[i].record=node; sources[i].cursor=sources[i].position=0;
            if (manifest) fprintf(stderr,"P%u opened manifest %s size=%u\n",generic_pid,path+sizeof manifests-1,sources[i].size);
            WORD(a[0])=0xb00+4*i;
            WORD(a[3])=0; WORD(a[3]+4)=1;
            a[0]=0;
            return 1;
        }
        if (!volume_path[0] || strcasecmp(path,volume_path)) return 0;
        check(writable(a[0],4) && writable(a[3],8),"Data volume");
        WORD(a[0])=0x984; WORD(a[3])=0; WORD(a[3]+4)=1;
        volume_open=1;
    } else if (!strcmp(n,"NtCreateSection") && wininit && readable(a[13],12) && !a[3] &&
               WORD(a[13])==2 && WORD(a[13]+4)==0x8000000 && !(WORD(a[13]+8)&3) &&
               (WORD(a[13]+8)-0xe00u)/4<nfiles && files[(WORD(a[13]+8)-0xe00u)/4] && writable(a[0],4)) {
        U rec=files[(WORD(a[13]+8)-0xe00)/4],len;
        B *data=stream(mft+rec*1024,&len);
        U size=(len+4095)&~4095u;
        int fd=memfd_create("wp8-raw-section",MFD_CLOEXEC);
        int ok=fd>=0 && size>=len && !ftruncate(fd,size) && pwrite(fd,data,len,0)==len;
        free(data);
        if (!ok) { if (fd>=0) close(fd); a[0]=0xc000009a; return 1; }
        U slot=section_slot();
        sections[slot]=(Section){fd,size,0,1};
        WORD(a[0])=0xc00+4*slot;
    } else if (!strcmp(n,"NtCreateSection") && wininit && readable(a[13],12) && WORD(a[13]+8)>=0xb00 &&
               !(WORD(a[13]+8)&3) && (WORD(a[13]+8)-0xb00)/4<128 && sources[(WORD(a[13]+8)-0xb00)/4].data &&
               WORD(a[13])==2 && (WORD(a[13]+4)&~0x400000u)==0x8000000) {
        // Read-only data view of a file already opened from MainOS, e.g. a .mui resource file.
        U i=(WORD(a[13]+8)-0xb00)/4,len=sources[i].size;
        check(writable(a[0],4) && len && len<=0x4000000,"file section");
        U sz=(len+4095)&~4095u;
        int fd=memfd_create("wp8-file-section",0);
        check(fd>=0 && !ftruncate(fd,sz) && pwrite(fd,sources[i].data,len,0)==(ssize_t)len,"file section storage");
        U slot=section_slot();
        sections[slot]=(Section){fd,sz,0,1};
        WORD(a[0])=0xc00+4*slot;
        fprintf(stderr,"file data section %u bytes\n",len);
        a[0]=0;
    } else if (!strcmp(n,"NtCreateSection") && wininit && readable(a[13],12) &&
               WORD(a[13]+8)>=0x15400 && WORD(a[13]+8)<0x15420 && !(WORD(a[13]+8)&3) &&
               WORD(a[13]+4)==0x8000000 && writable(a[0],4)) {
        U sz=65536;
        if (a[3] && readable(a[3],8) && WORD(a[3])>0 && WORD(a[3])<=0x100000) sz=(WORD(a[3])+4095)&~4095u;
        int fd=memfd_create("wp8-vol-section",MFD_CLOEXEC);
        if (fd<0 || ftruncate(fd,sz)) { if (fd>=0) close(fd); a[0]=0xc000009a; return 1; }
        U slot=section_slot();
        sections[slot]=(Section){fd,sz,0,0};
        WORD(a[0])=0xc00+4*slot;
        a[0]=0;
    } else if (!strcmp(n,"NtClose") && a[0]==0x988 && secmgr_open) {
        secmgr_open--;
    } else if (!strcmp(n,"NtDeviceIoControlFile") && a[0]==0x988 && secmgr_open) {
        U sp=a[13];
        if (!readable(sp,24)) { a[0]=0xc0000005; return 1; }
        U io=WORD(sp),code=WORD(sp+4),out=WORD(sp+16),out_len=WORD(sp+20);
        if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
        fprintf(stderr,"P%u SecMgr ioctl=%x in=%x out=%x\n",WORD(TEB+32),code,WORD(sp+12),out_len);
        if (code==0x22e008 || code==0x22e028 || code==0x22e050) {
            WORD(io)=0; WORD(io+4)=0; a[0]=0; return 1;
        }
        if (code==0x226054) {
            if (out_len<8) { WORD(io+4)=0; WORD(io)=a[0]=0xc0000023; return 1; }
            if (!writable(out,8)) { a[0]=0xc0000005; return 1; }
            WORD(out)=0; WORD(out+4)=0;
            WORD(io)=0; WORD(io+4)=8; a[0]=0; return 1;
        }
        WORD(io+4)=0; WORD(io)=a[0]=0xc0000010; return 1;
    } else if (!strcmp(n,"NtClose") && a[0]==0x984 && volume_open) {
        volume_open=0;
    } else if (!strcmp(n,"NtDeviceIoControlFile") && a[0]==0x984 && volume_open) {
        U sp=a[13]; check(writable(sp,24),"IOCTL stack");
        fprintf(stderr,"volume ioctl %x input=%x output=%x\n",WORD(sp+4),WORD(sp+12),WORD(sp+20));
        if (WORD(sp+4)==0x70000) { // IOCTL_DISK_GET_DRIVE_GEOMETRY
            U p=WORD(sp+16),io=WORD(sp);
            check(WORD(sp+20)>=24 && writable(p,24) && writable(io,8),"drive geometry");
            U geometry[]={20971520/(255*63),0,12,255,63,512};
            memcpy(PTR(p),geometry,sizeof geometry);
            WORD(io)=0; WORD(io+4)=sizeof geometry;
            a[0]=0;
            return 1;
        }
        if (WORD(sp+4)!=0x70048) return 0; // IOCTL_DISK_GET_PARTITION_INFO_EX
        U out=WORD(sp+16),io=WORD(sp);
        check(WORD(sp+20)>=144 && writable(out,144) && writable(io,8),"partition info");
        check(data_partition && u64(data_gpt+40)>=u64(data_gpt+32),"Data partition");
        uint64_t start=u64(data_gpt+32)*512, size=(1+u64(data_gpt+40)-u64(data_gpt+32))*512;
        memset(PTR(out),0,144);
        WORD(out)=1;
        memcpy(PTR(out+8),&start,8); memcpy(PTR(out+16),&size,8);
        WORD(out+24)=data_partition;
        memcpy(PTR(out+32),data_gpt,32);
        memcpy(PTR(out+64),data_gpt+48,80);
        WORD(io)=0; WORD(io+4)=144;
    } else if (!strcmp(n,"NtFsControlFile") && a[0]==0x984 && volume_open) {
        U sp=a[13];
        check(writable(sp,24),"volume fsctl");
        fprintf(stderr,"fsctl %x input=%x output=%x\n",WORD(sp+4),WORD(sp+12),WORD(sp+20));
        if (WORD(sp+4)!=0x900f0) return 0;
        U io=WORD(sp);
        check(WORD(sp+12)==8 && readable(WORD(sp+8),8) && writable(io,8),"volume extension request");
        uint64_t sectors=u64(PTR(WORD(sp+8)));
        uint64_t capacity=u64(data_gpt+40)-u64(data_gpt+32)+1;
        fprintf(stderr,"Data sectors requested=%llu capacity=%llu\n",(unsigned long long)sectors,(unsigned long long)capacity);
        // This FFU already spans the partition. Never write to the host disk.
        a[0]=WORD(io)=sectors==capacity?0:0xc00000a2;
        WORD(io+4)=0;
        return 1;
    } else if (!strcmp(n,"NtClose") && (a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3)) {
        U i=(a[0]-DIR_HANDLE_BASE)/4;
        check(directories[i].open,"directory handle");
        directories[i].open--;
    } else if (!strcmp(n,"NtQueryDirectoryFile") && (a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3)) {
        U sp=a[13];
        if (!readable(sp,12) || !writable(WORD(sp),8)) { a[0]=0xc0000005; return 1; }
        U io=WORD(sp);
        WORD(io+4)=0; WORD(io)=a[0]=0x80000006; // STATUS_NO_MORE_FILES
        return 1;
    } else if (!strcmp(n,"NtQueryDirectoryFile") && source_dir) {
        U sp=a[13]; check(writable(sp,28),"directory arguments");
        U io=WORD(sp);
        if (!writable(io,8)) { a[0]=0xc0000005; return 1; }
        U cls=WORD(sp+12),pat_ptr=WORD(sp+20);
        if (cls!=1 && cls!=2 && cls!=3 && cls!=12 && cls!=37) { WORD(io+4)=0; WORD(io)=a[0]=0xc0000003; return 1; }
        char pat[256]="";
        if (pat_ptr && !guest_name(pat_ptr,pat)) { WORD(io+4)=0; WORD(io)=a[0]=0xc0000005; return 1; }
        int first=!sources[index].cursor || WORD(sp+24);
        if (WORD(sp+24)) sources[index].cursor=0;
        if (pat[0]) snprintf(sources[index].pat,sizeof sources[index].pat,"%s",pat);
        const char *use_pat=sources[index].pat;
        U len=enumerate_file(source_dir,&sources[index].cursor,WORD(sp+4),WORD(sp+8),cls,use_pat);
        if (session->launch_ui && generic_pid>=APP_PID_BASE)
            fprintf(stderr,"P%u dir enum node=%u cls=%u pat=%s len=%u\n",generic_pid,source_dir,cls,use_pat,len);
        WORD(io+4)=len;
        WORD(io)=a[0]=len?0:(first && use_pat[0]?0xc000000f:0x80000006);
        return 1;
    } else if (!strcmp(n,"NtClose") && source_dir) {
        source_close(index);
    } else if (!strcmp(n,"NtQueryVolumeInformationFile") && source_dir) {
        U sp=a[13],io=a[1],out=a[2];
        if (!readable(sp,4) || !writable(io,8)) { a[0]=0xc0000005; return 1; }
        U cls=WORD(sp),need=cls==1?18:cls==4?8:0;
        WORD(io+4)=0;
        if (!need) { WORD(io)=a[0]=0xc0000003; return 1; }
        if (a[3]<need) { WORD(io)=a[0]=0xc0000004; return 1; }
        if (!writable(out,need)) { WORD(io)=a[0]=0xc0000005; return 1; }
        memset(PTR(out),0,need);
        if (cls==1) { WORD(out+8)=0x57503801u; WORD(io+4)=18; }
        else { WORD(out)=7; WORD(out+4)=0x20; WORD(io+4)=8; }
        WORD(io)=a[0]=0; return 1;
    } else if (!strcmp(n,"NtQueryInformationFile") && source_dir) {
        U sp=a[13],io=a[1],out=a[2];
        if (!readable(sp,4) || !writable(io,8)) { a[0]=0xc0000005; return 1; }
        U cls=WORD(sp),need=cls==4?40:cls==5?24:cls==6?8:cls==14?8:cls==18?104:0;
        WORD(io+4)=0;
        if (cls==55) { WORD(io)=a[0]=0xc000000d; return 1; }
        if (!need) { fprintf(stderr,"source file information class %u unsupported\n",cls); WORD(io)=a[0]=0xc0000003; return 1; }
        if (a[3]<need) { WORD(io)=a[0]=0xc0000004; return 1; }
        if (!writable(out,need)) { WORD(io)=a[0]=0xc0000005; return 1; }
        if (cls!=4 && cls!=18) {
            uint64_t size=sources[index].size,alloc=(size+4095)&~4095ull;
            memset(PTR(out),0,need);
            if (cls==5) {
                memcpy(PTR(out),&alloc,8); memcpy(PTR(out+8),&size,8);
                WORD(out+16)=u16(mft+source_dir*1024+18);
                PTR(out)[21]=!sources[index].data;
            } else if (cls==6) WORD(out)=source_dir;
            else WORD(out)=sources[index].position;
            WORD(io+4)=need; WORD(io)=a[0]=0; return 1;
        }
        B *attr=attribute(mft+1024*source_dir,0x10,0,NULL);
        check(attr && !attr[8] && u16(attr+20)+36<=u32(attr+4),"standard info");
        B *s=attr+u16(attr+20);
        memset(PTR(out),0,need);
        memcpy(PTR(out),s,8);      /* CreationTime */
        memcpy(PTR(out+8),s+24,8); /* LastAccessTime */
        memcpy(PTR(out+16),s+8,8); /* LastWriteTime */
        memcpy(PTR(out+24),s+16,8);/* ChangeTime */
        WORD(out+32)=u32(s+32);
        if (!sources[index].data) WORD(out+32)|=16; WORD(out+36)=0;
        if (cls==18) {
            uint64_t size=sources[index].size,alloc=(size+4095)&~4095ull;
            memcpy(PTR(out+40),&alloc,8); memcpy(PTR(out+48),&size,8);
            WORD(out+56)=u16(mft+source_dir*1024+18);
            PTR(out)[61]=!sources[index].data;
            WORD(out+64)=source_dir;
            WORD(out+80)=sources[index].position;
        }
        WORD(io)=0; WORD(io+4)=need;
    } else if (!strcmp(n,"NtSetInformationFile") && (a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3)) {
        if (!readable(a[13],4) || !writable(a[1],8)) { a[0]=0xc0000005; return 1; }
        if (WORD(a[13])!=4) { WORD(a[1]+4)=0; WORD(a[1])=a[0]=0xc0000003; return 1; }
        if (a[3]<40 || !readable(a[2],40)) { a[0]=0xc000000d; return 1; }
        memcpy(directories[(a[0]-DIR_HANDLE_BASE)/4].info,PTR(a[2]),40);
        WORD(a[1])=0; WORD(a[1]+4)=0;
    } else if (!strcmp(n,"NtSetInformationFile") && source_dir && sources[index].data &&
               readable(a[13],4) && WORD(a[13])==14) {
        if (!writable(a[1],8) || !readable(a[2],8)) { a[0]=0xc0000005; return 1; }
        WORD(a[1]+4)=0;
        if (a[3]<8 || WORD(a[2]+4)) { WORD(a[1])=a[0]=0xc000000d; return 1; }
        source_seek(index,WORD(a[2]));
        WORD(a[1])=0;
    } else if (!strcmp(n,"NtSetInformationFile") && source_dir && readable(a[13],4) && WORD(a[13])==4) {
        if (!writable(a[1],8) || !readable(a[2],40)) { a[0]=0xc0000005; return 1; }
        if (a[3]<40) { WORD(a[1]+4)=0; WORD(a[1])=a[0]=0xc0000004; return 1; }
        WORD(a[1])=0; WORD(a[1]+4)=0;
    } else if (!strcmp(n,"NtQueryInformationFile") && (a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3) && readable(a[13],4) &&
               (WORD(a[13])==4 || WORD(a[13])==5 || WORD(a[13])==14 || WORD(a[13])==55)) {
        if (!writable(a[1],8)) { a[0]=0xc0000005; return 1; }
        U cls=WORD(a[13]);
        if (cls==55) { WORD(a[1]+4)=0; WORD(a[1])=a[0]=0xc000000d; return 1; }
        U need=cls==4?40:cls==5?24:8;
        if (a[3]<need) { WORD(a[1]+4)=0; WORD(a[1])=a[0]=0xc0000004; return 1; }
        if (!writable(a[2],need)) { a[0]=0xc0000005; return 1; }
        U i=(a[0]-DIR_HANDLE_BASE)/4;
        if (cls==4) memcpy(PTR(a[2]),directories[i].info,40);
        else if (cls==5) {
            uint64_t sz=directories[i].size,al=(sz+4095)&~4095ull;
            memset(PTR(a[2]),0,24);
            memcpy(PTR(a[2]),&al,8); memcpy(PTR(a[2]+8),&sz,8);
            WORD(a[2]+16)=1; PTR(a[2])[21]=!!(directories[i].info[32]&16);
        } else {
            uint64_t pos=directories[i].position;
            memcpy(PTR(a[2]),&pos,8);
        }
        WORD(a[1])=0; WORD(a[1]+4)=need;
    } else if (!strcmp(n,"NtQuerySecurityObject") && (source_dir || ((a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3))) && readable(a[13],4)) {
        static const U sd[]={0x80040001,20,32,0,48,
                0x101,0x05000000,18,0x201,0x05000000,32,544,
                0x001c0002,1,0x00140000,0x1f01ff,0x101,0x05000000,18};
        U ret=WORD(a[13]);
        if (!writable(ret,4)) { a[0]=0xc0000005; return 1; }
        WORD(ret)=sizeof sd;
        if (a[3]<sizeof sd) { a[0]=0xc0000023; return 1; }
        if (!writable(a[2],sizeof sd)) { a[0]=0xc0000005; return 1; }
        memcpy(PTR(a[2]),sd,sizeof sd);
    } else if (!strcmp(n,"NtSetSecurityObject") && (source_dir || ((a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3)))) {
        a[0]=0; return 1;
    } else if (!strcmp(n,"NtQueryVolumeInformationFile") && (source_dir || ((a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3))) &&
               readable(a[13],4) && WORD(a[13])==4) {
        if (!writable(a[1],8) || !writable(a[2],8)) { a[0]=0xc0000005; return 1; }
        if (a[3]<8) { WORD(a[1]+4)=0; WORD(a[1])=a[0]=0xc0000004; return 1; }
        WORD(a[2])=7; WORD(a[2]+4)=0x20000; // FILE_DEVICE_DISK | FILE_DEVICE_IS_MOUNTED
        WORD(a[1])=0; WORD(a[1]+4)=8;
    } else if (!strcmp(n,"NtQueryObject") && (source_dir || ((a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3))) && a[1]==1 && readable(a[13],4)) {
        const char *full=((a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3)) ? directories[(a[0]-DIR_HANDLE_BASE)/4].path : "\\Device\\HarddiskVolume1\\Windows";
        char buf[600];
        if (!strncasecmp(full,"\\??\\C:\\",7)) snprintf(buf,sizeof buf,"\\Device\\HarddiskVolume1\\%s",full+7);
        else snprintf(buf,sizeof buf,"%s",full);
        U bytes=2*(U)strlen(buf),need=8+bytes+2,ret=WORD(a[13]);
        if (ret && !writable(ret,4)) { a[0]=0xc0000005; return 1; }
        if (ret) WORD(ret)=need;
        if (a[3]<need) { a[0]=0xc0000004; return 1; }
        if (!writable(a[2],need)) { a[0]=0xc0000005; return 1; }
        WORD(a[2])=bytes|((bytes+2)<<16); WORD(a[2]+4)=a[2]+8;
        for (U j=0;j<=bytes/2;j++) ((uint16_t*)PTR(a[2]+8))[j]=(B)buf[j];
    } else if (!strcmp(n,"NtReadFile") && source_dir && sources[index].data) {
        U sp=a[13];
        check(writable(sp,20),"read arguments");
        U io=WORD(sp),buf=WORD(sp+4),len=WORD(sp+8),off=WORD(sp+12);
        check(writable(io,8) && (!off || readable(off,8)),"read offsets");
        uint64_t pos=off?u64(PTR(off)):sources[index].position;
        if (pos==(uint64_t)-2) pos=sources[index].position;
        if (!len) { WORD(io+4)=0; WORD(io)=a[0]=0; return 1; }
        if (pos>=sources[index].size) {
            WORD(io+4)=0; WORD(io)=a[0]=0xc0000011; return 1;
        }
        if (len>sources[index].size-pos) len=sources[index].size-pos;
        for (U o=0;o<len;o+=65536) { U c=len-o<65536?len-o:65536; if (!writable(buf+o,c)) { a[0]=0xc0000005; return 1; } }
        memcpy(PTR(buf),sources[index].data+pos,len);
        source_seek(index,pos+len);
        WORD(io)=0; WORD(io+4)=len;
    } else if (!strcmp(n,"NtReadFile") && (a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3)) {
        U i=(a[0]-DIR_HANDLE_BASE)/4,sp=a[13];
        if (!readable(sp,20) || !directories[i].open) { a[0]=0xc000000d; return 1; }
        U io=WORD(sp),buf=WORD(sp+4),len=WORD(sp+8),off=WORD(sp+12);
        if (!writable(io,8) || (off && !readable(off,8))) { a[0]=0xc0000005; return 1; }
        uint64_t pos=off?u64(PTR(off)):directories[i].position;
        if (!directories[i].data_slot || pos>=directories[i].size) { WORD(io+4)=0; WORD(io)=a[0]=0xc0000011; return 1; }
        if (len>directories[i].size-pos) len=directories[i].size-pos;
        for (U o=0;o<len;o+=65536) { U c=len-o<65536?len-o:65536; if (!writable(buf+o,c)) { a[0]=0xc0000005; return 1; } }
        memcpy(PTR(buf),session->profile_data[directories[i].data_slot-1]+pos,len);
        directories[i].position=pos+len;
        WORD(io)=0; WORD(io+4)=len;
    } else if (!strcmp(n,"NtWriteFile") && (a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3)) {
        U i=(a[0]-DIR_HANDLE_BASE)/4,sp=a[13];
        check(writable(sp,20) && directories[i].open,"write arguments");
        U io=WORD(sp),buf=WORD(sp+4),len=WORD(sp+8),off=WORD(sp+12);
        check(writable(io,8) && readable(buf,len) && (!off || readable(off,8)),"write offsets");
        uint64_t pos=off?u64(PTR(off)):directories[i].position;
        check(pos<=directories[i].size && len<=1048576-pos,"write range");
        if (!directories[i].data_slot) {
            U slot=__atomic_add_fetch(&session->nprofile_data,1,__ATOMIC_RELAXED);
            if (slot>NPROFILE_DATA) { WORD(io+4)=0; WORD(io)=a[0]=0xc000009a; return 1; }
            directories[i].data_slot=slot;
        }
        if (pos+len>directories[i].size) {
            directories[i].size=pos+len;
        }
        memcpy(session->profile_data[directories[i].data_slot-1]+pos,PTR(buf),len);
        directories[i].position=pos+len;
        WORD(io)=0; WORD(io+4)=len;
        fprintf(stderr,"profile write %u bytes\n",len);
    } else if (!strcmp(n,"NtFlushBuffersFile") && (a[0]-DIR_HANDLE_BASE)/4<ndirs && !(a[0]&3)) {
        check(writable(a[1],8) && directories[(a[0]-DIR_HANDLE_BASE)/4].open,"flush");
        WORD(a[1])=WORD(a[1]+4)=0;
    } else if (!strcmp(n,"NtFlushBuffersFile") && a[0]==0x984 && volume_open) {
        check(writable(a[1],8),"volume flush");
        WORD(a[1])=WORD(a[1]+4)=0;
    } else if (!strcmp(n,"NtResumeThread") && child->thread && a[0]==handle+4 && !child->resumed) {
        if (child->pid==44 && !csrss) return 0;
        if (child->pid>=52 && !spawner) return 0;
        if (known_app_pid(child->pid)) {
            U idx=(child->pid-APP_PID_BASE)/8;
            if (__atomic_exchange_n(&session->apps[idx].started,1,__ATOMIC_ACQ_REL)) {
                if (remote_thread) *child=(Child){0};
                if (a[1] && writable(a[1],4)) WORD(a[1])=0;
                a[0]=0; return 1;
            }
        }
        if (a[1]) { check(writable(a[1],4),"suspend count"); WORD(a[1])=1; }
        int fd[2];
        check(!socketpair(AF_UNIX,SOCK_SEQPACKET,0,fd),"child status pipe");
        if (child->pid==44) {
            session->csr_count=nobjects;
            memcpy(session->csr_dirs,objects,sizeof objects);
            api_fd=memfd_create("wp8-api",0);
            check(api_fd>=0 && !ftruncate(api_fd,PORT_SIZE),"client port memory");
        }
        pid_t parent=getpid(),pid=fork();
        check(pid>=0,"child fork");
        if (!pid) {
            prctl(PR_SET_PDEATHSIG,SIGKILL);
            // Carry a direct route to the initial SMSS through CSRSS to WinInit.
            if (child->pid==28 && dup2(1,95)<0) _exit(7);
            if (getppid()!=parent || dup2(fd[1],STDOUT_FILENO)<0) _exit(7);
            close(fd[0]); close(fd[1]);
            close(fileno(raw));
            if (dup2(session_fd,99)<0) _exit(7);
            if (child->pid==44 && (shared_fd<0 || dup2(shared_fd,97)<0 || dup2(api_fd,96)<0)) _exit(7);
            if (child->pid>=52) {
                char role[8];
                snprintf(role,sizeof role,"%u",child->pid);
                execl(SELF_EXE,"wp8nt","--proc",disk_path,child->cmd,role,(char *)NULL);
            } else if (child->pid==44) execl(SELF_EXE,"wp8nt","--wininit",disk_path,child->cmd,(char *)NULL);
            else if (child->pid==28) execl(SELF_EXE,"wp8nt","--csrss",disk_path,child->cmd,(char *)NULL);
            else if (child->pid==20) {
                if (dup2(sections[0].fd,98)<0) _exit(7);
                execl(SELF_EXE,"wp8nt","--session",disk_path,child->cmd,(char *)NULL);
            } else execl(SELF_EXE,"wp8nt","--bootprep",disk_path,(char *)NULL);
            _exit(7);
        }
        close(fd[1]);
        if (child->pid>=52) {
            // Long-running service process: do not wait for it. The status socket stays open.
            child->host=pid; child->channel=fd[0];
            child->resumed=1; child->status=0x103;
            fprintf(stderr,"started guest process %u (%s) host pid %d\n",child->pid,image_of_pid(child->pid),(int)pid);
            a[0]=0; return 1;
        }
        if (child->pid==44) {
            U msg[80];
            int got=recv(fd[0],msg,sizeof msg,MSG_PEEK);
            if (got>4) {
                check(got>=24 && msg[1]==10 && msg[2]==44,"WinInit connection");
                U j=1;
                while (j<nth && (threads[j].state!=WAIT_ALPC || threads[j].wait!=0x300)) j++;
                check(j<nth,"API listener");
                Thread *t=threads+j;
                check(got<=t->capacity && recv(fd[0],PTR(t->output),got,0)==got,"API delivery");
                map_port_view(api_fd);
                WORD(t->count)=got;
                if (t->attrs) {
                    U attr=t->attrs;
                    check(writable(attr,24),"API attrs");
                    fprintf(stderr,"API attributes %x\n",WORD(attr));
                    check((WORD(attr)&0xc0000000)==0x40000000,"API view attribute");
                    WORD(attr+4)=0x40000000;
                    WORD(attr+8)=WORD(attr+12)=0;
                    WORD(attr+16)=PORT_BASE; WORD(attr+20)=PORT_SIZE;
                }
                t->state=RUNNING;
                api_channel=fd[0]; api_pid=pid;
                csr_clients[0]=(CsrClient){fd[0],44,0,PORT_BASE};
                api_pending=csr_clients;
                csr_listen_open();
                fprintf(stderr,"WinInit connection delivered to CSRSS T%u\n",j);
                child->resumed=1; child->status=0x103;
                a[0]=0; return 1;
            }
        }
        if (child->pid==20) {
            session_pid=pid; channel=fd[0];
            int got=recv(channel,connection,sizeof connection,0);
            check(got>=24 && got<=ports[0].max && ports[0].completion==PORT,"SMSS connection");
            message_size=got;
            connection[1]=10; // LPC_CONNECTION_REQUEST
            connection[2]=20; connection[3]=24; connection[4]=1;
            post((Packet){ports[0].key,0,0,0});
            if (ioc[0].used && nfac && !fac[0].workers) spawn_worker(0);
            child->resumed=1;
            a[0]=0; return 1;
        }
        if (child->pid==28) {
            // Relay the subsystem handshake while session SMSS waits for CSRSS.
            U msg[80];
            int count=recv(fd[0],msg,sizeof msg,MSG_PEEK);
            if (count>4) {
                check(count>=24 && msg[1]==10 && msg[2]==28,"CSRSS connect");
                check(recv(fd[0],msg,sizeof msg,0)==count && send(1,msg,count,MSG_NOSIGNAL)==count,"relay connect");
                int reply=recv(1,msg,sizeof msg,0);
                check(reply>=24 && send(fd[0],msg,reply,MSG_NOSIGNAL)==reply,"relay reply");
                count=recv(fd[0],msg,sizeof msg,MSG_PEEK);
                if (count==8 && msg[0]==0x300 && msg[1]==0x304) {
                    check(recv(fd[0],msg,sizeof msg,0)==8,"subsystem ready");
                    server_channel=fd[0]; server_pid=pid;
                    child->resumed=1; child->status=0x103;
                    a[0]=0; return 1;
                }
            }
        }
        int status;
        check(waitpid(pid,&status,0)==pid,"wait child");
        if (!WIFEXITED(status) || WEXITSTATUS(status)) {
            fprintf(stderr,"child runner stopped (wait status %x)\n",status);
            exit(WIFEXITED(status)?WEXITSTATUS(status):7);
        }
        check(read(fd[0],&child->status,4)==4,"child NT status");
        close(fd[0]);
        child->resumed=1;
        fprintf(stderr,"session now has %u Data entries and %u registry changes\n",ndirs,nchanges);
        fprintf(stderr,"%s finished %08x\n",child->cmd,child->status);
    } else if (!strcmp(n,"NtTerminateProcess") && (bootprep || session_smss || csrss || wininit) && (!a[0] || a[0]==~0u)) {
        check(write(STDOUT_FILENO,&a[1],4)==4,"report exit");
        if (session_smss && server_channel>=0) {
            // The guest session creator has exited. Keep its host process alive
            // to supervise CSRSS and propagate the actual runner status.
            int status;
            check(waitpid(server_pid,&status,0)==server_pid,"wait for subsystem");
            _exit(WIFEXITED(status)?WEXITSTATUS(status):7);
        }
        _exit(0);
    } else if (!strcmp(n,"NtWaitForSingleObject") && child->resumed && (proc_handle || (child->thread && a[0]==handle+4))) {
        a[0]=0;
        return 1;
    } else if (!strcmp(n,"NtClose") && a[0]==handle+4 && child->thread) child->thread=0;
    else if (!strcmp(n,"NtClose") && a[0]==handle && child->process) child->process=0;
    else return 0;
    a[0]=0;
    return 1;
}
