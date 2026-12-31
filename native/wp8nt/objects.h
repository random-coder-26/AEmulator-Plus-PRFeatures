#include <sys/wait.h>
static const char *image_of_pid(U pid); /* process.h */
/* Boot-time object namespace, device directory metadata and section views.
 * Handles are local to one process. No host NT permissions are changed. */
#define syncs (session->events)
#define nsync (session->sync_count)
static Directory objects[96]={
    {.name="\\??"}, {.name="\\Device"}, {.name="\\GLOBAL??"}, {.name="\\RPC Control"}
};

static U alerts[MAX_THREADS];
static U nobjects=4;
static char prefixes[32][512];
typedef struct { int fd; U size,reserved,ro,id,data_file,base_offset; } Section; static U sec_seq; /* ro: read-only file data section */
static int shared_fd=-1,api_fd=-1;
static int ui_probe; /* checkpoint 39: --mobileui runs MobileUI.exe as the first image */
static pid_t api_pid;
static U api_outstanding,api_context;
#define PORT_BASE 0x24000000u
#define PORT_SIZE 0x10000u
#include "csr.h"
static void map_port_view(int fd) {
    check(nregions<256 && mmap(PTR(PORT_BASE),PORT_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0)==PTR(PORT_BASE),"API view");
    regions[nregions++]=(Region){PORT_BASE,PORT_SIZE,1};
}
static Section sections[64]; /* handles 0xc00..0xcff */
static B system_open[64];
static struct { U id; char name[64]; } capture_names[64];
static U nsections,system_handles,files[128],nfiles;
static U section_slot(void) { /* closed sections are reused */
    for (U j=0;j<nsections;j++) if (sections[j].fd<0) return j;
    check(nsections<64,"section handles");
    return nsections++;
}
static char file_names[128][512];
#include "images.h"
static U boot_phase,dir_open[2];
static B acl[99][2][4096];
static U wnf_mask,wnf_flags;
static U nports,peak_pages,error_mode,priority_class,broker_open,broker_key;
static struct { U iosb,context,output,length; } broker_read;
static struct { B name[1024]; U max,key,completion,flags; } ports[8];
#include "pipes.h"

static pid_t session_pid,server_pid;
static int win32k_registered,sm_connected,sm_handoff;
static int channel=-1,sender_open,server_channel=-1;
static U sb_request[6],session_wait;
static U connection[80],message_size;
static U impersonating[MAX_THREADS], identifying[MAX_THREADS], epm_sender[MAX_THREADS];
static U port_context,message_id=1,wininit_client;
#include "smclient.h"
static void next_message(void) {
    int got=sm_receive(channel,connection,sizeof connection);
    check(got>=0,"session receive");
    if (sm_from_late) {
        check(got>=24 && got<=ports[0].max && (connection[0]>>16)==got,"late SM request");
        if (connection[1]!=10) { connection[1]=1; connection[2]=SM_LATE_PID; }
        connection[4]=++message_id;
        message_size=got;
        fprintf(stderr,"SmApiPort late client request %u length %d type %u\n",message_id,got,connection[1]);
        post((Packet){ports[0].key,0,0,0});
        return;
    }
    if (got==8 && connection[0]==0x57414954) { session_wait=connection[1]; return; } // Session waiting for SMSS signal.
    if (got==4) {
        fprintf(stderr,"session SMSS exited %08x\n",connection[0]);
        if (!connection[0] && session->wininit_created) {
            // Transfer the serialized SM channel after session SMSS is done with it.
            U ready=44;
            check(send(channel,&ready,4,MSG_NOSIGNAL)==4,"SM channel handoff");
            got=recv(channel,connection,sizeof connection,0);
            check(got>=0,"WinInit receive");
        }
    }
    if (got<=4) {
        int status;
        check(waitpid(session_pid,&status,0)==session_pid,"wait session");
        close(channel);
        if (!WIFEXITED(status) || WEXITSTATUS(status))
            exit(WIFEXITED(status)?WEXITSTATUS(status):7);
        check(got==4 || session->wininit_created,"session exit status");
        exit(5);
    }
    check(got>=24 && got<=ports[0].max && (connection[0]>>16)==got,"ALPC request");
    if (connection[1]==10 && connection[2]==44) {
        fprintf(stderr,"WinInit connecting to SMSS\n");
        wininit_client=1;
    } else if (connection[1]==10 && connection[2]==28) {
        fprintf(stderr,"CSRSS connecting to SMSS\n");
        connection[3]=32;
    } else {
        connection[1]=1; connection[2]=wininit_client?44:20; connection[3]=wininit_client?48:24;
    }
    connection[4]=++message_id;
    message_size=got;
    fprintf(stderr,"SmApiPort request %u length %d context %x\n",message_id,got,port_context);
    if (got==36) fprintf(stderr,"SM API %x %x %x\n",connection[6],connection[7],connection[8]);
    post((Packet){ports[0].key,0,0,0});
}
/* CSRSS's names for guest processes it was given a handle to: WinInit's children at 0x840 (16 apart,
 * initial thread at +4), children of services.exe at 0x7400. */
#define SVC_DUP 0x7400u

static U csr_child(U process,U *parent) {
    if (process&15) return 0;
    if (process>=0x840 && process<0x880) { if (parent) *parent=44; return session->child_pid[(process-0x840)/16]; }
    if (process>=SVC_DUP && process<SVC_DUP+SERVICE_CAPACITY*16) { if (parent) *parent=52; return session->svc_child_pid[(process-SVC_DUP)/16]; }
    if (process>=APP_DUP && process<APP_DUP+APP_MAX*16) { U idx=(process-APP_DUP)/16; if (parent) *parent=session->apps[idx].parent; return session->apps[idx].pid; }
    return 0;
}
static int object_call(const char *n,U *a) {
    U sp=a[13];
    /* The guest compositor creates these named mappings before publishing
       their IDs to clients. Expose only their page-aligned data, never the
       surrounding session metadata. Slots live for one boot. */
    if (session->launch_ui && WORD(TEB+32)>=MOBILEUI_PID &&
        (!strcmp(n,"NtOpenSection") || !strcmp(n,"NtCreateSection")) && a[2] && readable(a[2],24)) {
        char raw[512];
        if (guest_name(WORD(a[2]+8),raw)) {
            const char *leaf=strrchr(raw,'\\');
            leaf=leaf?leaf+1:raw;
            int create=!strcmp(n,"NtCreateSection");
            // MobileUI captures its own surface during app launch. Its compositor
            // opens the same process-local mapping through the container path.
            if (!create && WORD(TEB+32)==MOBILEUI_PID && !strncasecmp(leaf,"ScreenCap.Map.",14)) {
                for (U j=0;j<nsections;j++) {
                    if (sections[j].fd<0 || !capture_names[j].id || sections[j].id!=capture_names[j].id ||
                        strcasecmp(leaf,capture_names[j].name)) continue;
                    if (!writable(a[0],4)) { a[0]=0xc0000005; return 1; }
                    int fd=dup(sections[j].fd);
                    if (fd<0) { a[0]=0xc000009a; return 1; }
                    U slot=section_slot();
                    sections[slot]=sections[j];
                    sections[slot].fd=fd;
                    capture_names[slot]=capture_names[j];
                    WORD(a[0])=0xc00+slot*4;
                    fprintf(stderr,"MobileUI reopened %s size=%u\n",leaf,sections[slot].size);
                    a[0]=0; return 1;
                }
            }
            if (!strncasecmp(leaf,"Compositor{",11) && strlen(leaf)<96 &&
                (!create || (WORD(TEB+32)==MOBILEUI_PID && readable(sp,12) &&
                 !WORD(sp+8) && WORD(sp)==4 && WORD(sp+4)==0x8000000))) {
                if (!writable(a[0],4)) { a[0]=0xc0000005; return 1; }
                U i=0;
                while (i<64 && __atomic_load_n(&session->composition[i].size,__ATOMIC_ACQUIRE)
                       && strcasecmp(leaf,session->composition[i].name)) i++;
                if (i==64) { a[0]=0xc000009a; return 1; }
                U size=__atomic_load_n(&session->composition[i].size,__ATOMIC_ACQUIRE);
                if (!size) {
                    if (!create) { a[0]=0xc0000034; return 1; }
                    if (!readable(a[3],8) || !u64(PTR(a[3])) || u64(PTR(a[3]))>65536) return 0;
                    size=(WORD(a[3])+4095)&~4095u;
                    strcpy(session->composition[i].name,leaf);
                    __atomic_store_n(&session->composition[i].size,size,__ATOMIC_RELEASE);
                }
                int fd=dup(session_fd);
                if (fd<0) { a[0]=0xc000009a; return 1; }
                U slot=section_slot();
                sections[slot]=(Section){.fd=fd,.size=size,.id=++sec_seq,
                    .base_offset=(U)(session->composition_data[i]-(B*)session)};
                WORD(a[0])=0xc00+slot*4;
                fprintf(stderr,"P%u compositor section %s size=%u\n",WORD(TEB+32),leaf,size);
                a[0]=0; return 1;
            }
        }
    }
    if (!strcmp(n,"NtSetInformationProcess") && a[0]==~0u && a[1]==12) {
        check(a[3]==4 && writable(a[2],4),"hard error mode");
        error_mode=WORD(a[2]);
    } else if (!strcmp(n,"NtAlpcCreatePort") || !strcmp(n,"NtCreatePort")) {
        int legacy=!strcmp(n,"NtCreatePort");
        check(nports<8 && writable(a[0],4) && readable(a[1],24) && (legacy || readable(a[2],44)),"ALPC attributes");
        U us=WORD(a[1]+8);
        check(readable(us,8),"ALPC name");
        U len=u16(PTR(us)),buf=WORD(us+4);
        if (!len || len>1022 || (len&1) || !readable(buf,len)) { a[0]=0xc000000d; return 1; }
        memcpy(ports[nports].name,PTR(buf),len);
        ports[nports].flags=legacy?0:WORD(a[2]);
        ports[nports].max=legacy?a[3]:WORD(a[2]+16);
        fprintf(stderr,legacy?"LPC port ":"ALPC port ");
        for (U j=0;j<len;j+=2) fputc(PTR(buf)[j],stderr);
        fprintf(stderr," max=%x\n",ports[nports].max);
        WORD(a[0])=0x300+4*nports++;
    } else if (!strcmp(n,"NtOpenEvent")) {
        a[0]=0xc0000034;
        return 1;
    } else if (!strcmp(n,"NtCreateSemaphore") && !a[2]) {
        // Semaphores reuse the shared sync table: signaled = count, owner = maximum.
        check(nsync<32 && writable(a[0],4) && readable(a[13],4),"semaphore handle");
        U max=WORD(a[13]);
        if (!max || a[3]>max) { a[0]=PS_INVALID_PARAMETER; return 1; }
        U i=nsync++;
        syncs[i].kind=3; syncs[i].signaled=a[3]; syncs[i].owner=max;
        WORD(a[0])=0x400+4*i;
    } else if (!strcmp(n,"NtReleaseSemaphore") && !(a[0]&3) && (a[0]-0x400)/4<nsync && syncs[(a[0]-0x400)/4].kind==3) {
        U j=(a[0]-0x400)/4;
        if (!a[1] || syncs[j].signaled+a[1]<syncs[j].signaled || syncs[j].signaled+a[1]>syncs[j].owner) { a[0]=0xc0000047; return 1; } // STATUS_SEMAPHORE_LIMIT_EXCEEDED
        if (a[2]) { check(writable(a[2],4),"previous count"); WORD(a[2])=syncs[j].signaled; }
        syncs[j].signaled+=a[1];
        for (U t=0;t<nth && syncs[j].signaled;t++) if (threads[t].state==0x400+j) { syncs[j].signaled--; threads[t].state=RUNNING; threads[t].cpu.r[0]=0; }
    } else if (!strcmp(n,"NtWaitForSingleObject") && !(a[0]&3) && (a[0]-0x400)/4<nsync && syncs[(a[0]-0x400)/4].kind==3 && !a[2]) {
        U j=(a[0]-0x400)/4;
        if (syncs[j].signaled) syncs[j].signaled--;
        else threads[current].state=0x400+j; // woken by NtReleaseSemaphore
    } else if (!strcmp(n,"NtCreateMutant") || !strcmp(n,"NtCreateEvent")) {
        check(nsync<32 && writable(a[0],4) && writable(sp,4),"sync handle");
        U i=nsync++;
        syncs[i].kind=!strcmp(n,"NtCreateMutant")?2:a[3];
        if (syncs[i].kind==2) syncs[i].owner=a[3]?current+1:0;
        else syncs[i].signaled=WORD(sp)&1;
        WORD(a[0])=0x400+4*i;
    } else if (!strcmp(n,"NtClose") && (a[0]-0x400)/4<nsync && !(a[0]&3)) {
        syncs[(a[0]-0x400)/4].kind=~0u;
    } else if (!strcmp(n,"NtCreateDirectoryObject") || !strcmp(n,"NtCreateDirectoryObjectEx") || !strcmp(n,"NtOpenDirectoryObject") ||
               !strcmp(n,"NtCreateSymbolicLinkObject")) {
        char path[512];
        check(writable(a[0],4) && readable(a[2],24) && guest_name(WORD(a[2]+8),path),"object name");
        U root=WORD(a[2]+4),i=0;
        for (;i<nobjects;i++) if (objects[i].root==root && (!objects[i].session_bound || objects[i].session_id==WORD(PEB+0x1d4)) && !strcasecmp(objects[i].name,path)) break;
        if (i==nobjects) {
            if (n[2]=='O' && (root || (strcasecmp(path,"\\Driver") && strcasecmp(path,"\\FileSystem")))) {
                a[0]=0xc0000034; return 1;
            }
            if (i>=96) { a[0]=0xc000009a; return 1; }
            strcpy(objects[i].name,path);
            objects[i].root=root;
            if (n[8]=='S') check(guest_name(a[3],objects[i].target),"link target");
            nobjects++;
        }
        objects[i].refs++;
        WORD(a[0])=0x500+i*4;
    } else if (!strcmp(n,"NtQueryDirectoryObject") && (a[0]-0x500)/4<nobjects && !(a[0]&3)) {
        U i=(a[0]-0x500)/4;
        if (strcasecmp(objects[i].name,"\\Driver") && strcasecmp(objects[i].name,"\\FileSystem")) return 0;
        if (!objects[i].refs) { a[0]=0xc0000008; return 1; }
        if (!readable(sp,12) || !writable(WORD(sp+4),4) || (WORD(sp+8) && !writable(WORD(sp+8),4))) {
            a[0]=0xc0000005; return 1;
        }
        /* Enumerate the built-in guest console broker and read-only NTFS
         * provider. Other drivers are absent. Two OBJECT_DIRECTORY_INFORMATION
         * records are needed, the second being the null terminator. */
        U ctx=WORD(sp+4),ret=WORD(sp+8),out=a[1];
        if (WORD(sp)&255) WORD(ctx)=0;
        if (ret) WORD(ret)=0;
        if (WORD(ctx)) { a[0]=0x8000001a; return 1; }
        const char *name=!strcasecmp(objects[i].name,"\\Driver")?"ConDrv":"Ntfs";
        U bytes=2*strlen(name),need=32+bytes+2+14;
        if (ret) WORD(ret)=need;
        if (a[2]<need) { a[0]=0xc0000023; return 1; }
        if (!writable(out,need)) { a[0]=0xc0000005; return 1; }
        memset(PTR(out),0,need);
        unicode(out,out+32,name);
        unicode(out+8,out+34+bytes,"Driver");
        WORD(ctx)=1; a[0]=0; return 1;
    } else if (!strcmp(n,"NtClose") && !(a[0]&3) && (a[0]-0x680)/4<32) {
        prefixes[(a[0]-0x680)/4][0]=0;
    } else if (!strcmp(n,"NtClose") && (a[0]-0x500)/4<nobjects && !(a[0]&3)) {
        U i=(a[0]-0x500)/4;
        check(objects[i].refs,"object references");
        objects[i].refs--;
    } else if (!strcmp(n,"NtCreateFile") && readable(a[2],24)) {
        char name[512];
        if (!guest_name(WORD(a[2]+8),name) ) return 0;
        const char *pipe="\\Device\\NamedPipe\\ProtectedPrefix";
        const char *mail="\\Device\\mailslot\\ProtectedPrefix";
        const char *prefix=!strncasecmp(name,pipe,strlen(pipe))?pipe:mail;
        const char *pipes="\\Device\\NamedPipe\\Sessions",*mails="\\Device\\mailslot\\Sessions";
        if (!strncasecmp(name,pipes,strlen(pipes))) prefix=pipes;
        if (!strncasecmp(name,mails,strlen(mails))) prefix=mails;
        U len=strlen(prefix);
        if (strncasecmp(name,prefix,len) || (name[len] && name[len]!='\\')) return 0;
        U nprefix=0;
        while (nprefix<32 && prefixes[nprefix][0]) nprefix++;
        if (nprefix>=32) { a[0]=0xc000009a; return 1; }
        check(writable(a[0],4) && writable(a[3],8),"prefix handle");
        strcpy(prefixes[nprefix],name);
        WORD(a[0])=0x680+4*nprefix;
        WORD(a[3])=0;
        WORD(a[3]+4)=1;
    } else if (!strcmp(n,"NtOpenFile") && readable(a[2],24)) {
        char name[512];
        if (!guest_name(WORD(a[2]+8),name)) return 0;
        if (!strcasecmp(name,"\\Device\\ConDrv\\Broker") && !broker_open) {
            check(writable(a[0],4) && writable(a[3],8),"ConDrv broker");
            broker_open=1;
            WORD(a[0])=0x9000; WORD(a[3])=0; WORD(a[3]+4)=1;
            a[0]=0; return 1;
        }
        if (!strcasecmp(name,"\\??\\C:\\Windows\\System32") || !strcasecmp(name,"\\??\\C:\\Windows\\System32\\")) {
            check(writable(a[0],4) && writable(a[3],8),"System32 open");
            check(system_handles<64,"system directory handles");
            system_open[system_handles]=1;
            WORD(a[0])=0xd00+4*system_handles++;
            WORD(a[3])=0; WORD(a[3]+4)=1;
            a[0]=0;
            return 1;
        }
        if ((WORD(a[2]+4)-0xd00)/4<system_handles) {
            fprintf(stderr,"System32 relative open: %s\n",name);
            return 0;
        }
        U slot=!strcasecmp(name,"\\Device\\Mailslot\\");
        if (!slot && strcasecmp(name,"\\Device\\NamedPipe\\")) return 0;
        check(writable(a[0],4) && writable(a[3],8),"device directory");
        dir_open[slot]=1; WORD(a[0])=0x700+slot*4;
        WORD(a[3])=0; WORD(a[3]+4)=1;
    } else if (!strcmp(n,"NtSetSecurityObject") && (a[0]==0x700 || a[0]==0x704 || ((a[0]==~0u || ((a[0]-0x500)/4<nobjects && !(a[0]&3))) && a[1]==4))) {
        U i=a[0]==~0u?2:a[0]<0x700?3+(a[0]-0x500)/4:(a[0]-0x700)/4;
        check(readable(a[2],20),"directory descriptor");
        U ctl=u16(PTR(a[2]+2));
        for (U j=0;j<2;j++) {
            U ptr=WORD(a[2]+12+4*j);
            if (!ptr) continue;
            if (ctl&0x8000) ptr+=a[2];
            check(readable(ptr,8),"ACL header");
            U size=u16(PTR(ptr)+2);
            check(size>=8 && size<=4096 && readable(ptr,size),"ACL size");
            memcpy(acl[i][j],PTR(ptr),size);
        }
    } else if (!strcmp(n,"NtClose") && (a[0]==0x700 || a[0]==0x704)) {
        dir_open[(a[0]-0x700)/4]=0;
    } else if (!strcmp(n,"NtQuerySystemInformation") && (a[0]==133 || a[0]==138)) {
        a[0]=0xc0000003;
        return 1;
    } else if (!strcmp(n,"NtSerializeBoot")) {
        // Cooperative execution serializes these boot operations.
        if (!boot_phase) boot_phase=1;
    } else if (!strcmp(n,"NtQueryAttributesFile")) {
        char path[512];
        check(readable(a[0],24) && guest_name(WORD(a[0]+8),path),"attributes path");
        fprintf(stderr,"query %s\n",path);
        const char prefix[]="\\??\\C:\\Windows\\System32\\";
        U j=0;
        if (!strncasecmp(path,prefix,sizeof prefix-1) && !strchr(path+sizeof prefix-1,'\\')) {
            if (!strcasecmp(path+sizeof prefix-1,"wp8umd.dll")) j=WP8UMD_RECORD; else for (;j<records;j++)
                if (mft[j*1024] && attribute(mft+j*1024,0x30,system32,path+sizeof prefix-1)) break;
            if (j==records) j=0;
        } else {
            const char *rel=NULL;
            if (!strncasecmp(path,"\\??\\C:\\",7)) rel=path+7;
            else if (!strncasecmp(path,"\\Device\\HarddiskVolume1\\",24)) rel=path+24;
            if (rel && *rel) {
                char copy[512];
                snprintf(copy,sizeof copy,"%s",rel);
                U node=5;
                char *save=NULL;
                for (char *part=strtok_r(copy,"\\",&save);part;part=strtok_r(NULL,"\\",&save)) {
                    U k=0;
                    for (;k<records;k++) if (mft[k*1024] && attribute(mft+k*1024,0x30,node,part)) break;
                    if (k==records) { node=0; break; }
                    node=k;
                }
                j=node;
            }
        }
        if (!j) {
            a[0]=0xc0000034;
            return 1;
        }
        check(writable(a[1],40),"basic file attributes");
        memset(PTR(a[1]),0,40);
        WORD(a[1]+32)=(j!=WP8UMD_RECORD && (u16(mft+j*1024+22)&2))?0x10:0x20;
    } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==1) {
        check(a[2]==12 && writable(a[1],12),"processor information");
        uint16_t info[]={5,7,0,1,0,0};
        memcpy(PTR(a[1]),info,12);
        if (a[3]) { check(writable(a[3],4),"processor size"); WORD(a[3])=12; }
    } else if (!strcmp(n,"NtSetSystemInformation") && a[0]==34) {
        a[0]=0xc0000003;
        return 1;
    } else if (!strcmp(n,"NtQueryInformationProcess") && a[0]==~0u && a[1]==37 && a[3]==48) {
        // ProcessImageInformation (SECTION_IMAGE_INFORMATION), derived from the loaded main image's PE headers.
        check(writable(a[2],48) && readable(a[13],4) && (!WORD(a[13]) || writable(WORD(a[13]),4)),"process image information");
        U base=WORD(PEB+8),nth_=base+u32(PTR(base+60)),opt=nth_+24;
        check(readable(nth_,248) && u32(PTR(nth_))==0x4550 && u16(PTR(opt))==0x10b,"main image headers");
        U info[12]={base+u32(PTR(opt+16)),0,u32(PTR(opt+72)),u32(PTR(opt+76)),u16(PTR(opt+68)),
                    u16(PTR(opt+48))|(u16(PTR(opt+50))<<16)/*minor,major*/,0,
                    u16(PTR(nth_+22))|(u16(PTR(opt+70))<<16),u16(PTR(nth_+4)),0,u32(PTR(opt+88)),u32(PTR(opt+56))};
        info[8]=u16(PTR(nth_+4))|((u32(PTR(opt+4))?1u:0u)<<16); /* Machine, ImageContainsCode */
        info[9]=u32(PTR(opt+88)); info[10]=u32(PTR(opt+56)); /* LoaderFlags, SizeOfImage as file size */
        info[11]=u32(PTR(opt+64));
        // Layout: entry, zerobits, stack reserve, stack commit, subsystem, version, gp, char|dllchar, machine|code, loader, size, checksum.
        info[7]=u16(PTR(nth_+22))|(u16(PTR(opt+70))<<16);
        info[8]=u16(PTR(nth_+4))|((u32(PTR(opt+4))?1u:0u)<<16);
        memcpy(PTR(a[2]),info,48);
        if (WORD(a[13])) WORD(WORD(a[13]))=48;
    } else if (!strcmp(n,"NtQueryInformationProcess") && a[0]==~0u && a[1]==12 && a[3]==4) {
        // ProcessDefaultHardErrorMode: nothing has set one, so report the default of zero.
        check(writable(a[2],4),"hard error mode");
        WORD(a[2])=0;
        if (a[13] && WORD(a[13])) { check(writable(WORD(a[13]),4),"hard error length"); WORD(WORD(a[13]))=4; }
    } else if (!strcmp(n,"NtQueryInformationProcess") && a[0]==~0u && a[1]==23) {
        check(a[3]==36 && writable(a[2],36),"device map");
        memset(PTR(a[2]),0,36);
        WORD(a[2])=4; PTR(a[2])[6]=3; // C: fixed disk
    } else if (!strcmp(n,"NtClose") && !(a[0]&3) && (a[0]-0xd00)/4<system_handles) {
        system_open[(a[0]-0xd00)/4]=0;
    } else if (!strcmp(n,"NtAlpcSetInformation") && a[1]==2 && (a[0]-0x300)/4<nports) {
        check(a[3]==8 && readable(a[2],8),"ALPC completion association");
        U j=(a[0]-0x300)/4;
        ports[j].key=WORD(a[2]); ports[j].completion=WORD(a[2]+4);
        fprintf(stderr,"ALPC key=%x port=%x\n",ports[j].key,ports[j].completion);
    } else if (!strcmp(n,"NtWaitForSingleObject") && (a[0]-0x400)/4<nsync && !a[2]) {
        U j=(a[0]-0x400)/4;
        if (syncs[j].kind>1) return 0;
        if (syncs[j].signaled) syncs[j].signaled=!syncs[j].kind;
        else threads[current].state=0x400+j;
    } else if (!strcmp(n,"NtSetEvent") && (a[0]-0x400)/4<nsync) {
        U j=(a[0]-0x400)/4;
        if (syncs[j].kind>1) return 0;
        if (a[1]) {check(writable(a[1],4),"old event");WORD(a[1])=syncs[j].signaled;}
        syncs[j].signaled=1;
        if (channel>=0 && session_wait==a[0]) {
            U wake[]={0x57414b45,session_wait};
            session_wait=0;
            check(send(channel,wake,8,MSG_NOSIGNAL)==8,"wake session");
            next_message();
        }
        for (U k=0;k<nth;k++) if (threads[k].state==0x400+j) {
            threads[k].state=RUNNING;
            if (syncs[j].kind) {syncs[j].signaled=0;break;}
        }
    } else if (!strcmp(n,"NtWaitForAlertByThreadId") && !a[1]) {
        if (alerts[current]) { alerts[current]=0; a[0]=0x101; return 1; }
        threads[current].state=WAIT_ALERT;
    } else if (!strcmp(n,"NtAlertThreadByThreadId")) {
        U j=0;
        while (j<nth && WORD(threads[j].teb+36)!=a[0]) j++;
        check(j<nth,"alert thread ID");
        if (threads[j].state==WAIT_ALERT) {
            threads[j].state=RUNNING;
            threads[j].cpu.r[0]=0x101;
        } else alerts[j]=1;
    } else if (!strcmp(n,"NtQueryInformationProcess") && a[1]==24 && a[3]==4 && (a[0]==0x800 || (a[0]==0x808 && sender_open) || (a[0]==0x830 && wininit_client))) {
        check(writable(a[2],4),"session ID");
        WORD(a[2])=0;
    } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==3 && a[2]==48) {
        uint64_t tod[]={session->boot_time,system_time(),0,0,0,0};
        check(writable(a[1],sizeof tod),"time of day");
        memcpy(PTR(a[1]),tod,sizeof tod);
        if (a[3]) { check(writable(a[3],4),"time length"); WORD(a[3])=sizeof tod; }
    } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==9 && a[2]==4) {
        check(writable(a[1],4),"system flags");
        WORD(a[1])=WORD(PEB+0x68);
    } else if (!strcmp(n,"NtAlpcConnectPort")) {
        check(writable(sp,28) && writable(a[0],4),"connection arguments");
        char path[512];
        if (!guest_name(a[1],path)) return 0;
        fprintf(stderr,"ALPC destination %s\n",path);
        if ((WORD(TEB+32)!=20 && WORD(TEB+32)!=28 && WORD(TEB+32)!=44 && WORD(TEB+32)!=SM_LATE_PID) || strcasecmp(path,"\\SmApiPort")) return 0;
        U m=WORD(sp+8),cap=WORD(sp+12);
        check(writable(cap,4) && writable(m,24),"connection buffer");
        U len=u16(PTR(m+2));
        check(len>=24 && len<=sizeof connection && len<=WORD(cap) && writable(m,len),"connection message");
        fprintf(stderr,"connecting to %s bytes=%u\n",path,len);
        WORD(m+4)=10; WORD(m+8)=WORD(TEB+32); WORD(m+12)=WORD(TEB+36);
        int sm_fd=WORD(TEB+32)==SM_LATE_PID?sm_connect():WORD(TEB+32)==44?95:1;
        if (sm_fd==95 && !sm_handoff) {
            U ready=0;
            check(recv(sm_fd,&ready,4,0)==4 && ready==44,"WinInit SM channel");
            sm_handoff=1;
        }
        check(send(sm_fd,PTR(m),len,MSG_NOSIGNAL)==len,"ALPC send");
        int got=recv(sm_fd,PTR(m),len,0);
        if (got<=0) _exit(7);
        check(got>=24,"ALPC accept");
        WORD(cap)=got; WORD(a[0])=0x340; sm_connected=1;
    } else if (!strcmp(n,"NtWaitForMultipleObjects") && a[0]==2 && a[2]==1 && readable(a[1],8)) {
        U x=WORD(a[1]),y=WORD(a[1]+4);
        fprintf(stderr,"wait pair %x %x\n",x,y);
        if (WORD(TEB+32)==20 && y==0x800 && (x-0x400)/4<nsync && !syncs[(x-0x400)/4].signaled) {
            U req[]={0x57414954,x};
            check(send(1,req,8,MSG_NOSIGNAL)==8,"publish session wait");
            for (;;) {
                U packet[80];
                int got=recv(1,packet,sizeof packet,0);
                if (got==8) {memcpy(req,packet,8);break;}
                if (got<=0) _exit(7);
                check(got>=24 && send(server_channel,packet,got,MSG_NOSIGNAL)==got,"relay SB message");
                int reply=recv(server_channel,packet,sizeof packet,0);
                if (reply<=0) _exit(7);
                check(send(1,packet,reply,MSG_NOSIGNAL)==reply,"relay SB response");
            }
            check(req[0]==0x57414b45 && req[1]==x,"session wake");
            fprintf(stderr,"SMSS signaled subsystem ready\n");
        }
        if (x==0x800 && (y-0x400)/4<nsync && syncs[(y-0x400)/4].signaled) {
            U j=(y-0x400)/4;
            if (syncs[j].kind) syncs[j].signaled=0;
            a[0]=1; return 1;
        }
        if ((x-0x400)/4<nsync && syncs[(x-0x400)/4].signaled) {
            U j=(x-0x400)/4;
            if (syncs[j].kind) syncs[j].signaled=0;
        } else return 0;
    } else if (!strcmp(n,"NtAlpcSendWaitReceivePort") && a[0]==0x300 && !a[2]) {
        check(writable(sp,16),"ALPC stack");
        U out=WORD(sp),len=WORD(sp+4),attrs=WORD(sp+8);
        if (WORD(TEB+32)==28 && !message_size && !WORD(sp+12)) {
            check(writable(len,4) && writable(out,WORD(len)),"API receive");
            Thread *t=&threads[current];
            t->state=WAIT_ALPC; t->wait=a[0]; t->attrs=attrs; t->output=out; t->capacity=WORD(len); t->count=len;
            a[0]=0; return 1;
        }
        if (!message_size) {a[0]=0x102;return 1;}
        check(writable(len,4) && WORD(len)>=message_size && writable(out,message_size),"ALPC receive");
        memcpy(PTR(out),connection,message_size); WORD(len)=message_size;
        if (attrs) {check(writable(attrs,8),"attributes"); WORD(attrs+4)=0;}
        if (connection[1]==10) fprintf(stderr,"delivered LPC_CONNECTION_REQUEST\n");
        else if (attrs && WORD(attrs)==0x20000000) {
            check(writable(attrs,28),"ALPC context");
            WORD(attrs+4)=0x20000000; WORD(attrs+8)=sm_from_late?sm_late_context:port_context;
            WORD(attrs+12)=0; WORD(attrs+16)=message_id;
            WORD(attrs+20)=message_id; WORD(attrs+24)=0;
        }
        message_size=0;
    } else if (!strcmp(n,"NtAlpcImpersonateClientOfPort") && a[0]==(sm_from_late?0x314:wininit_client?0x310:0x308) && channel>=0 && !a[2]) {
        check(readable(a[1],24) && WORD(a[1]+16)==message_id && WORD(a[1]+8)==(sm_from_late?SM_LATE_PID:wininit_client?44:20),"session sender");
        impersonating[current]=WORD(a[1]+8);
    } else if (!strcmp(n,"NtSetInformationThread") && a[0]==~1u && a[1]==5 && a[3]==4 &&
               readable(a[2],4) && !WORD(a[2])) {
        impersonating[current]=0;
    } else if (!strcmp(n,"NtAlpcOpenSenderThread") && a[1]==0x300 && WORD(TEB+32)==28) {
        if (!api_outstanding || a[3] || !readable(sp,8) || !readable(a[2],24) ||
            memcmp(PTR(a[2]+8),request_sender,sizeof request_sender) || !writable(a[0],4)) {
            a[0]=0xc000000d; return 1;
        }
        U i=0;
        while (i<64 && sender_threads[i].tid) i++;
        if (i==64) { a[0]=0xc000009a; return 1; }
        sender_threads[i]=(typeof(sender_threads[0])){request_sender[0],request_sender[1],WORD(sp),system_time()};
        WORD(a[0])=SENDER_THREAD_BASE+4*i;
        fprintf(stderr,"CSR sender thread %u.%u access %x\n",request_sender[0],request_sender[1],WORD(sp));
    } else if (WORD(TEB+32)==28 && !(a[0]&3) && (a[0]-SENDER_THREAD_BASE)/4<64 &&
               (!strcmp(n,"NtClose") || !strcmp(n,"NtQueryInformationThread"))) {
        typeof(sender_threads[0]) *ref=&sender_threads[(a[0]-SENDER_THREAD_BASE)/4];
        if (!ref->tid) { a[0]=0xc0000008; return 1; }
        if (!strcmp(n,"NtClose")) ref->tid=0;
        else {
            U size=a[1]==1?32:a[1]==20?4:0;
            if (!size) { a[0]=0xc0000003; return 1; }
            if (!(ref->access&0x840)) { a[0]=0xc0000022; return 1; }
            if (a[3]!=size || !writable(a[2],size) || !readable(sp,4) ||
                (WORD(sp) && !writable(WORD(sp),4))) { a[0]=0xc0000004; return 1; }
            memset(PTR(a[2]),0,size);
            if (size==32) memcpy(PTR(a[2]),&ref->opened,8);
            if (WORD(sp)) WORD(WORD(sp))=size;
        }
    } else if (!strcmp(n,"NtAlpcOpenSenderProcess") && a[1]==0x300 && channel>=0) {
        check(writable(a[0],4) && readable(a[2],24) && WORD(a[2]+8)==connection[2] && WORD(a[2]+16)==message_id,"ALPC sender");
        WORD(a[0])=wininit_client?0x830:0x808; if (!wininit_client) sender_open=1;
    } else if (!strcmp(n,"NtClose") && a[0]==0x830 && wininit_client) {
        // Temporary sender reference.
    } else if (!strcmp(n,"NtClose") && a[0]==0x808 && sender_open) {
        // Alias of the session process, owned by the parent.
        sender_open=0;
    } else if (!strcmp(n,"NtAlpcAcceptConnectPort") && a[1]==0x300 && channel>=0) {
        check(writable(sp,20) && writable(a[0],4),"accept args");
        U msg=WORD(sp+8);
        check(readable(msg,24) && WORD(msg+16)==message_id && (WORD(sp+16)&1),"accept message");
        U len=u16(PTR(msg+2));
        check(len>=24 && len<=sizeof connection && readable(msg,len),"accept length");
        WORD(a[0])=sm_from_late?0x314:wininit_client?0x310:connection[2]==28?0x30c:0x308;
        fprintf(stderr,"SMSS accepted ALPC connection\n");
        check(send(sm_from_late?sm_late_fd:channel,PTR(msg),len,MSG_NOSIGNAL)==len,"accept reply");
        if (sm_from_late) sm_late_context=WORD(sp+4);
        else if (connection[2]==20 || wininit_client) port_context=WORD(sp+4);
        next_message();
    } else if (!strcmp(n,"NtAlpcSendWaitReceivePort") && a[0]==0x340 && sm_connected && a[1]==0x20000 && (WORD(TEB+32)==20 || WORD(TEB+32)==44 || WORD(TEB+32)==SM_LATE_PID)) {
        check(readable(sp,16) && readable(a[2],24),"client ALPC");
        U out=WORD(sp),cap=WORD(sp+4),len=u16(PTR(a[2]+2));
        check(len>=24 && len<=sizeof connection && readable(a[2],len) && writable(cap,4),"request");
        int sm_fd=WORD(TEB+32)==SM_LATE_PID?sm_late_fd:WORD(TEB+32)==44?95:1;
        check(send(sm_fd,PTR(a[2]),len,MSG_NOSIGNAL)==len,"request send");
        U reply[80];
        int got;
        for (;;) {
            got=recv(sm_fd,reply,sizeof reply,0);
            if (got<24 || reply[1]!=1 || reply[2]!=4) break;
            check(send(server_channel,reply,got,MSG_NOSIGNAL)==got,"relay SB request");
            int response=recv(server_channel,reply,sizeof reply,0);
            if (response<=0) {
                int status;
                check(waitpid(server_pid,&status,0)==server_pid,"wait CSRSS");
                exit(WIFEXITED(status)?WEXITSTATUS(status):7);
            }
            check(send(1,reply,response,MSG_NOSIGNAL)==response,"relay SB reply");
        }
        if (got<=0) _exit(7);
        check(got>=24 && got<=WORD(cap) && writable(out,got),"reply length");
        memcpy(PTR(out),reply,got); WORD(cap)=got;
    } else if (!strcmp(n,"NtSetSystemInformation") && a[0]==38 && a[2]==8) {
        char driver[512];
        check(guest_name(a[1],driver),"service table image");
        if (strcasecmp(driver,"\\SystemRoot\\System32\\win32k.sys")) return 0;
        if (win32k_registered) { a[0]=0xc000010e; return 1; }
        // Reserve the guest GUI service table. Individual calls still trap.
        win32k_registered=1;
        fprintf(stderr,"registered %s for HLE (GUI calls unsupported)\n",driver);
    } else if (!strcmp(n,"NtClose") && a[0]==0x9000 && broker_open) {
        if (broker_read.iosb) return 0;
        broker_key=broker_open=0;
    } else if (!strcmp(n,"NtSetInformationObject") && a[1]==5 && !a[2] && !a[3] &&
               !(a[0]&3) && (a[0]-0x500)/4<nobjects) {
        U j=(a[0]-0x500)/4;
        if (!objects[j].refs || objects[j].target[0]) return 0;
        objects[j].session_id=WORD(PEB+0x1d4);
        objects[j].session_bound=1;
        fprintf(stderr,"directory %s associated with session %u\n",objects[j].name,objects[j].session_id);
    } else if (!strcmp(n,"NtQueryInformationProcess") && a[0]==~0u && (a[1]==26 || a[1]==28) && a[3]==4) {
        check(writable(a[2],4) && readable(sp,4),"LUID device maps");
        WORD(a[2])=0; // Native ARM32, one shared DOS device map.
        if (WORD(sp)) { check(writable(WORD(sp),4),"device maps length"); WORD(WORD(sp))=4; }
    } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==50 && a[2]==4) {
        check(writable(a[1],4),"system range start");
        WORD(a[1])=0x80000000u;
        if (a[3]) { check(writable(a[3],4),"range length"); WORD(a[3])=4; }
    } else if (!strcmp(n,"NtInitializeNlsFiles")) {
        check(writable(a[0],4) && writable(a[1],4) && writable(a[2],8),"NLS initialization");
        if (!locale_base) {
            U len;
            B *data=read_system("locale.nls",&len);
            check(len>=32 && len<=0x100000,"locale tables");
            locale_base=0x20100000;
            memcpy(map(locale_base,0x100000),data,len);
            free(data);
            check(!mprotect(PTR(locale_base),0x100000,PROT_READ),"locale protection");
            fprintf(stderr,"mapped locale.nls (%u bytes)\n",len);
        }
        WORD(a[0])=locale_base; WORD(a[1])=0x409;
        WORD(a[2])=casing_size; WORD(a[2]+4)=0;
    } else if (!strcmp(n,"NtQueryVirtualMemory") && a[0]==~0u && a[2]==4) {
        check(readable(sp,8),"working set args");
        U len=WORD(sp),ret=WORD(sp+4);
        check(len && !(len&7) && writable(a[3],len),"working set list");
        for (U j=0;j<len;j+=8) {
            U addr=WORD(a[3]+j);
            View *v=view_at(addr);
            U prot=v?v->prot[(addr-(U)(uintptr_t)v->image.base)>>12]:writable(addr,1)?4:readable(addr,1)?2:0;
            WORD(a[3]+j+4)=prot?(1|(prot<<4)):0;
        }
        if (ret) {check(writable(ret,4),"working set length"); WORD(ret)=len;}
    } else if (!strcmp(n,"NtFlushInstructionCache") && a[0]==~0u) {
        if (!a[1] || !a[2] || a[1]+a[2]<a[1] || !a32jit_invalidate(jit,a[1],a[1]+a[2]))
            a32jit_flush(jit);
    } else if (!strcmp(n,"NtSetInformationFile") && a[0]==0x9000 && broker_open && a[3]==8 &&
               readable(sp,4) && WORD(sp)==30) {
        check(readable(a[2],8) && writable(a[1],8) && WORD(a[2])==PORT,"broker completion");
        broker_key=WORD(a[2]+4);
        WORD(a[1])=WORD(a[1]+4)=0;
    } else if (!strcmp(n,"NtDeviceIoControlFile") && a[0]==0x9000 && broker_open && readable(sp,24)) {
        fprintf(stderr,"broker ioctl %x in %x/%x out %x/%x\n",WORD(sp+4),WORD(sp+8),WORD(sp+12),WORD(sp+16),WORD(sp+20));
        if (WORD(sp+4)!=0x500006 || WORD(sp+12) || !broker_key || broker_read.iosb || a[1] || a[2]) return 0;
        check(writable(WORD(sp),8) && writable(WORD(sp+16),WORD(sp+20)),"broker read");
        // No console clients yet. Keep the request outstanding on the guest port.
        broker_read.iosb=WORD(sp); broker_read.context=a[3];
        broker_read.output=WORD(sp+16); broker_read.length=WORD(sp+20);
        a[0]=0x103; return 1;
    } else if (!strcmp(n,"NtCreateThreadEx") && a[3]==~0u && readable(sp,28)) {
        fprintf(stderr,"thread %x param=%x flags=%x zero=%x stack=%x reserve=%x attrs=%x\n",WORD(sp),WORD(sp+4),WORD(sp+8),WORD(sp+12),WORD(sp+16),WORD(sp+20),WORD(sp+24));
        U list=WORD(sp+24),flags=WORD(sp+8);
        if ((flags&~1u) || WORD(sp+12) || fetch(WORD(sp)&~1u)) return 0;
        if (list && (!readable(list,20) || WORD(list)!=20 || WORD(list+4)!=0x10003 ||
                     WORD(list+8)!=8 || !writable(WORD(list+12),8))) return 0;
        check(writable(a[0],4),"thread output");
        U j=spawn_thread(WORD(sp),WORD(sp+4),WORD(sp+20),WORD(sp+16),0);
        threads[j].state=flags?SUSPENDED:RUNNING;
        threads[j].open=1;
        if (list) {
            U out=WORD(list+12);
            WORD(out)=WORD(TEB+32); WORD(out+4)=WORD(threads[j].teb+36);
        }
        WORD(a[0])=0x3000+4*j;
    } else if (!(a[0]&3) && (a[0]-0x3000)/4<nth && threads[(a[0]-0x3000)/4].open) {
        Thread *t=threads+(a[0]-0x3000)/4;
        if (!strcmp(n,"NtClose")) {
            if (!--t->open) memset(t->handle_flags,0,2);
        }
        else if (!strcmp(n,"NtResumeThread")) {
            if (a[1]) {check(writable(a[1],4),"suspend count"); WORD(a[1])=t->state==SUSPENDED;}
            if (t->state==SUSPENDED) t->state=RUNNING;
        } else return 0;
    } else if (!strcmp(n,"NtReplyWaitReceivePort") && WORD(TEB+32)==28 &&
               !(a[0]&3) && (a[0]-0x300)/4<nports) {
        Thread *t=&threads[current];
        if (a[2]) {
            check(readable(a[2],24),"SB header");
            U len=u16(PTR(a[2]+2));
            check(len>=24 && len<=sizeof connection && writable(a[2],len),"SB response");
            WORD(a[2]+4)=2;
            check(send(1,PTR(a[2]),len,MSG_NOSIGNAL)==len,"SB response send");
        }
        t->state=WAIT_ALPC; t->wait=a[0]; t->output=a[3]; t->capacity=ports[(a[0]-0x300)/4].max;
        t->count=a[1];
        check(writable(t->output,t->capacity) && (!t->count || writable(t->count,4)),"LPC receive");
    } else if (!strcmp(n,"NtTerminateThread") && a[0]==~1u && WORD(TEB+32)==28 && !a[1]) {
        threads[current].state=FINISHED;
    } else if (!strcmp(n,"NtSetDefaultHardErrorPort") && a[0]==0x300 && nports && !session->error_port) {
        session->error_owner=WORD(TEB+32);
        session->error_port=a[0];
    } else if (!strcmp(n,"NtConnectPort") && channel>=0 && readable(sp,16)) {
        char path[512];
        check(guest_name(a[1],path),"port name");
        fprintf(stderr,"LPC connect %s args %x %x %x %x\n",path,WORD(sp),WORD(sp+4),WORD(sp+8),WORD(sp+12));
        if (strcasecmp(path,"\\Windows\\SbApiPort") || a[3] || WORD(sp) || WORD(sp+8)) return 0;
        U msg[6]={24<<16,10,WORD(TEB+32),WORD(threads[current].teb+36),1,0};
        check(send(channel,msg,24,MSG_NOSIGNAL)==24,"SB connect");
        int got=recv(channel,msg,24,0);
        if (got<=0) {next_message(); return 0;}
        check(got==24 && msg[1]==2 && writable(a[0],4),"SB accept");
        WORD(a[0])=0x350;
    } else if (!strcmp(n,"NtAcceptConnectPort") && WORD(TEB+32)==28 && a[3]==1 && !a[1]) {
        check(writable(a[0],4) && readable(a[2],24) && WORD(a[2]+4)==10 && WORD(a[2]+8)==4,"SB accept");
        memcpy(sb_request,PTR(a[2]),24);
        WORD(a[0])=0x354;
    } else if (!strcmp(n,"NtCompleteConnectPort") && a[0]==0x354 && sb_request[1]==10) {
        sb_request[1]=2;
        check(send(1,sb_request,24,MSG_NOSIGNAL)==24,"SB reply");
    } else if (!strcmp(n,"NtDuplicateObject") && WORD(TEB+32)==28 && a[0]==0x820 && (session->wininit_handles&1) &&
               a[1]>=0x800 && a[1]<0x840 && !(a[1]&3) && a[2]==~0u) {
        // CSRSS duplicates WinInit's process/thread handles of a child it creates (BaseSrv CreateProcess).
        U slot=(a[1]-0x800)/16;
        check(slot<4 && session->child_pid[slot] && writable(a[3],4),"duplicate child handle");
        WORD(a[3])=a[1]+0x40; // 0x840.. in the CSRSS handle table
        fprintf(stderr,"CSRSS duplicated WinInit handle %x (pid %u) as %x\n",a[1],session->child_pid[slot],WORD(a[3]));
        a[0]=0;
    } else if (!strcmp(n,"NtDuplicateObject") && WORD(TEB+32)==28 && csr_child(a[0],NULL)==52 &&
               a[1]>=0x800 && a[1]<0x800+SERVICE_CAPACITY*16 && !(a[1]&3) && a[2]==~0u) {
        // CSRSS takes over services.exe's handles of a child it creates.
        U slot=(a[1]-0x800)/16;
        check(session->svc_child_pid[slot] && writable(a[3],4),"duplicate service child handle");
        WORD(a[3])=SVC_DUP+(a[1]-0x800);
        fprintf(stderr,"CSRSS duplicated services handle %x (pid %u) as %x\n",a[1],session->svc_child_pid[slot],WORD(a[3]));
        a[0]=0;
    } else if (!strcmp(n,"NtDuplicateObject") && WORD(TEB+32)==28 && session->launch_ui &&
               csr_child(a[0],NULL)>=68 && a[1]>=0x800 && a[1]<0x800+32*16 && !(a[1]&3) && a[2]==~0u) {
        U ppid=csr_child(a[0],NULL), slot=(a[1]-0x800)/16, idx=APP_MAX;
        /* App IDs increase monotonically, but launcher slots are reused. */
        for (U j=APP_MAX;j--;) if (__atomic_load_n(&session->apps[j].pid,__ATOMIC_ACQUIRE) && session->apps[j].parent==ppid && session->apps[j].slot==slot) { idx=j; break; }
        check(idx<APP_MAX && writable(a[3],4),"duplicate app child handle");
        WORD(a[3])=APP_DUP+idx*16+(a[1]&15);
        fprintf(stderr,"CSRSS duplicated P%u handle %x (pid %u) as %x\n",ppid,a[1],session->apps[idx].pid,WORD(a[3]));
        a[0]=0;
    } else if (!strcmp(n,"NtQueryInformationThread") && WORD(TEB+32)==28 && (a[0]&15)==4 && csr_child(a[0]-4,NULL) &&
               a[1]==1 && a[3]==32) { // ThreadTimes of a child's initial thread
        check(writable(a[2],32) && readable(sp,4) && (!WORD(sp) || writable(WORD(sp),4)),"child thread times");
        uint64_t times[]={system_time(),0,0,0};
        memcpy(PTR(a[2]),times,32);
        if (WORD(sp)) WORD(WORD(sp))=32;
        a[0]=0;
    } else if (!strcmp(n,"NtQueryInformationThread") && WORD(TEB+32)==28 && (a[0]&15)==4 && csr_child(a[0]-4,NULL) &&
               a[1]==20 && a[3]==4) { // ThreadIsTerminated
        check(writable(a[2],4) && readable(sp,4) && (!WORD(sp) || writable(WORD(sp),4)),"child thread terminated");
        WORD(a[2])=0;
        if (WORD(sp)) WORD(WORD(sp))=4;
        a[0]=0;
    } else if (!strcmp(n,"NtSetInformationProcess") && WORD(TEB+32)==28 && csr_child(a[0],NULL)) {
        U pid=csr_child(a[0],NULL);
        check(pid && readable(a[2],a[3]),"child process set");
        if (a[1]==8 && a[3]==4) { // ProcessExceptionPort: remember nothing, no exception delivery yet
            fprintf(stderr,"CSRSS set exception port %x for pid %u\n",WORD(a[2]),pid);
            a[0]=0;
        } else if (a[1]==25 && a[3]==1) { // ProcessForegroundInformation
            a[0]=0;
        } else {
            fprintf(stderr,"CSRSS child process set class %u length %u\n",a[1],a[3]);
            return 0;
        }
    } else if (!strcmp(n,"NtQueryInformationProcess") && WORD(TEB+32)==28 && csr_child(a[0],NULL)) {
        U parent=0,pid=csr_child(a[0],&parent);
        check(pid && writable(a[2],a[3]) && (!a[13] || writable(a[13],4)),"child process query");
        if (a[1]==0 && a[3]==24) { // ProcessBasicInformation
            U basic[]={0x103,PEB,1,8,pid,parent};
            memcpy(PTR(a[2]),basic,24);
            if (a[13]) WORD(a[13])=24;
            a[0]=0;
        } else {
            fprintf(stderr,"CSRSS child process query class %u length %u\n",a[1],a[3]);
            return 0;
        }
    } else if (!strcmp(n,"NtDuplicateObject") && channel>=0 && a[0]==0x800 && a[2]==0x808 && sender_open &&
               (a[1]==0x810 || a[1]==0x814) && session->wininit_created) {
        check(writable(a[3],4) && readable(sp,12),"duplicate handle");
        U index=(a[1]-0x810)/4;
        fprintf(stderr,"transfer WinInit handle %x options %x\n",a[1],WORD(sp+8));
        session->wininit_handles|=1u<<index;
        WORD(a[3])=0x820+4*index;
    } else if (!strcmp(n,"NtRequestWaitReplyPort") && channel>=0 && a[0]==0x350 && readable(a[1],24)) {
        U len=u16(PTR(a[1]+2)),req[80];
        check(len>=24 && len<=sizeof req && readable(a[1],len),"SB request");
        memcpy(req,PTR(a[1]),len);
        req[1]=1; req[2]=4; req[3]=WORD(threads[current].teb+36); req[4]=2;
        fprintf(stderr,"SB request %u bytes\n",len);
        check(send(channel,req,len,MSG_NOSIGNAL)==len,"send SB request");
        int got=recv(channel,req,sizeof req,0);
        if (got<=0) {next_message(); return 0;}
        check(got>=24 && got<=len && req[1]==2 && writable(a[2],got),"SB reply");
        memcpy(PTR(a[2]),req,got);
    } else if (!strcmp(n,"NtSetInformationProcess") && a[0]==0x820 && (session->wininit_handles&1) &&
               a[1]==8 && a[3]==4 && readable(a[2],4) && WORD(a[2])==0x300) {
        session->wininit_exception_port=WORD(a[2]);
    } else if (!strcmp(n,"NtQueryInformationThread") && a[0]==0x824 && (session->wininit_handles&2) &&
               a[1]==1 && a[3]==32 && readable(sp,4)) {
        uint64_t times[]={session->wininit_time,0,0,0};
        check(writable(a[2],32),"initial thread times");
        memcpy(PTR(a[2]),times,32);
        if (WORD(sp)) {check(writable(WORD(sp),4),"thread time length"); WORD(WORD(sp))=32;}
    } else if (!strcmp(n,"NtQueryInformationThread") && a[0]==0x824 && (session->wininit_handles&2) &&
               a[1]==20 && a[3]==4 && readable(sp,4)) {
        check(writable(a[2],4),"initial thread termination");
        WORD(a[2])=0;
        if (WORD(sp)) {check(writable(WORD(sp),4),"thread status length"); WORD(WORD(sp))=4;}
    } else if (!strcmp(n,"NtSetInformationProcess") && a[0]==0x820 && (session->wininit_handles&1) &&
               a[1]==25 && a[3]==1 && readable(a[2],1)) {
        session->wininit_foreground=*PTR(a[2]);
    } else if (ui_probe && !strcmp(n,"NtOpenSection") && readable(a[2],24)) {
        // Checkpoint 39: the probe has no CSRSS session, so say so and watch what MobileUI does next.
        char name[512];
        if (!guest_name(WORD(a[2]+8),name) || strcasecmp(name,"\\Windows\\SharedSection")) return 0;
        fprintf(stderr,"UI probe: no CSR session, refusing %s\n",name);
        a[0]=0xc0000034; return 1;
    } else if (!strcmp(n,"NtOpenSection") && WORD(TEB+32)>=44 && a[1]==5 && readable(a[2],24)) {
        char name[512];
        if (!guest_name(WORD(a[2]+8),name) || strcasecmp(name,"\\Windows\\SharedSection")) return 0;
        // The guest may have closed an earlier handle on 97; 94 keeps the section for this process and its children.
        if (lseek(97,0,SEEK_END)<0) check(dup2(94,97)==97,"reopen shared section");
        off_t size=lseek(97,0,SEEK_END);
        check(size>0 && size<=0x1000000 && nsections<16 && writable(a[0],4),"shared section");
        sections[nsections]=(Section){97,(U)size,0};
        WORD(a[0])=0xc00+4*nsections++;
    } else if (!strcmp(n,"NtConnectPort") && WORD(TEB+32)>=44 && readable(sp,16)) {
        char path[512];
        check(guest_name(a[1],path) && readable(a[3],24) && readable(WORD(sp+12),4),"API port");
        U v=a[3];
        fprintf(stderr,"connect %s view %x %x %x %x %x %x reply %x %x %x size %x\n",path,WORD(v),WORD(v+4),WORD(v+8),WORD(v+12),WORD(v+16),WORD(v+20),WORD(sp),WORD(sp+4),WORD(sp+8),WORD(WORD(sp+12)));
        U sec=(WORD(v+4)-0xc00)/4,pid=WORD(TEB+32);
        if (strcasecmp(path,"\\Windows\\ApiPort") || (WORD(v+4)&3) || sec>=nsections ||
            (pid==44 && sections[sec].fd!=96) || WORD(v+8) || WORD(v+12)!=PORT_SIZE) return 0;
        U len=WORD(WORD(sp+12)),data=WORD(sp+8),msg[80]={0};
        check(len<=sizeof msg-24 && writable(data,len) && writable(v,24),"API data");
        map_port_view(sections[sec].fd);
        msg[0]=len|((len+24)<<16); msg[1]=10; msg[2]=pid; msg[3]=WORD(threads[current].teb+36); msg[4]=1; msg[5]=PORT_SIZE;
        memcpy(msg+6,PTR(data),len);
        U server_view=PORT_BASE;
        if (pid==44) {
            csr_fd=1;
            check(send(csr_fd,msg,len+24,MSG_NOSIGNAL)==len+24,"API connect send");
        } else csr_connect(msg,len+24,sections[sec].fd);
        int got=recv(csr_fd,msg,sizeof msg,0);
        if (got<=0) _exit(7);
        check(got==len+24+(pid==44?0:4) && msg[1]==2 && writable(a[0],4),"API reply");
        memcpy(PTR(data),msg+6,len);
        if (pid!=44) server_view=msg[(len+24)/4];
        WORD(v+16)=PORT_BASE; WORD(v+20)=server_view;
        if (WORD(sp)) { check(writable(WORD(sp),12),"remote port view"); WORD(WORD(sp)+4)=WORD(WORD(sp)+8)=0; }
        if (WORD(sp+4)) {check(writable(WORD(sp+4),4),"max message"); WORD(WORD(sp+4))=0xe0;}
        if (pid==MOBILEUI_PID) fprintf(stderr,"P%u MobileUI connected to ApiPort\n",pid);
        WORD(a[0])=0x360;
    } else if (!strcmp(n,"NtRequestWaitReplyPort") && WORD(TEB+32)>=44 && a[0]==0x360 && csr_fd>=0 && readable(a[1],24)) {
        static U api_msgid=100;
        U len=u16(PTR(a[1]+2)),msg[80];
        check(len>=24 && len<=sizeof msg && readable(a[1],len),"API request");
        memcpy(msg,PTR(a[1]),len);
        msg[1]=(msg[1]&0xffff0000u)|1; // LPC_REQUEST
        msg[2]=WORD(TEB+32); msg[3]=WORD(threads[current].teb+36); msg[4]=++api_msgid;
        fprintf(stderr,"API request %x len %u api %08x\n",msg[4],len,len>=28?msg[6]:0);
        check(send(csr_fd,msg,len,MSG_NOSIGNAL)==(ssize_t)len,"API request send");
        int got=recv(csr_fd,msg,sizeof msg,0);
        if (got<=0) _exit(7);
        check(got>=24 && (msg[1]&0xffff)==2 && a[2] && writable(a[2],got),"API reply receive");
        memcpy(PTR(a[2]),msg,got);
        fprintf(stderr,"API reply received %d bytes status %08x\n",got,got>=32?msg[7]:0);
        a[0]=0;
    } else if (!strcmp(n,"NtAlpcAcceptConnectPort") && api_channel>=0 && a[1]==0x300 && readable(sp,20)) {
        U msg=WORD(sp+8),attrs=WORD(sp+12);
        check(readable(msg,24) && api_outstanding==0 && api_pending && WORD(msg+8)==api_pending->pid,"API sender");
        fprintf(stderr,"API accept %x context %x attrs %x len %x\n",WORD(sp+16),WORD(sp+4),attrs,WORD(msg));
        if (!WORD(sp+16) || attrs || !writable(a[0],4) || !writable(msg,52) || WORD(msg)!=0x34001c) return 0;
        WORD(a[0])=0x364+4*(U)(api_pending-csr_clients); WORD(msg+4)=2;
        api_pending->context=WORD(sp+4);
        U reply[14];
        memcpy(reply,PTR(msg),52);
        U extra=api_pending==csr_clients?0:4;
        reply[13]=api_pending->view;
        check(send(api_pending->fd,reply,52+extra,MSG_NOSIGNAL)==52+extra,"API response");
        api_pending=NULL;
    } else if (!strcmp(n,"NtAlpcSendWaitReceivePort") && WORD(TEB+32)==28 && api_channel>=0 && api_outstanding &&
               a[0]==0x300 && a[2] && readable(sp,16)) {
        U len=u16(PTR(a[2]+2)),msg[80];
        check(len>=24 && len<=sizeof msg && readable(a[2],len),"API reply");
        memcpy(msg,PTR(a[2]),len);
        msg[1]=(msg[1]&0xffff0000u)|2; // LPC_REPLY
        check(send(api_reply_fd,msg,len,MSG_NOSIGNAL)==(ssize_t)len,"API reply send");
        api_outstanding=0;
        fprintf(stderr,"API reply %x (%u bytes)\n",msg[4],len);
        a[0]=0;
        if (WORD(sp)) { // reply and receive in one call: wait for the next request
            U out=WORD(sp),lenp=WORD(sp+4),attrs=WORD(sp+8);
            check(writable(lenp,4) && writable(out,WORD(lenp)),"API receive after reply");
            Thread *t=&threads[current];
            t->state=WAIT_ALPC; t->wait=a[0]=0x300; t->attrs=attrs; t->output=out; t->capacity=WORD(lenp); t->count=lenp;
            a[0]=0;
        }
    } else if (!strcmp(n,"NtAlpcSendWaitReceivePort") && channel>=0 && a[0]==0x300 && a[2]) {
        if (!readable(sp,4) || WORD(sp)) return 0; // reply-only path
        check(readable(a[2],24),"session reply");
        U len=u16(PTR(a[2]+2));
        check(len>=24 && len<=sizeof connection && writable(a[2],len),"session response");
        WORD(a[2]+4)=2;
        check(send(sm_from_late?sm_late_fd:channel,PTR(a[2]),len,MSG_NOSIGNAL)==len,"session response send");
        next_message();

    } else if (!strcmp(n,"NtWaitForMultipleObjects") && a[0]==1 && a[2]==1 && readable(a[1],4)) {
        if (WORD(a[1])!=0x808 || !sender_open) return 0;
        threads[current].state=WAIT_ALPC; threads[current].wait=0x808;
    } else if (!strcmp(n,"NtClose") && !(a[0]&3) && (a[0]-0xc00)/4<nsections) {
        Section *sec=&sections[(a[0]-0xc00)/4];
        if (sec->fd<0) return 0;
        close(sec->fd); sec->fd=-1;
    } else if (!strcmp(n,"NtQueryVirtualMemory") && a[0]==~0u && !a[2] &&
               (view_at(a[1]) || a[1]-(U)(uintptr_t)nt.base<nt.size || a[1]-(U)(uintptr_t)sm.base<sm.size)) {
        View *v=view_at(a[1]);
        Image img=v?v->image:a[1]-(U)(uintptr_t)nt.base<nt.size?nt:sm;
        U *prot=v?v->prot:img.base==nt.base?ntprot:smprot;
        U base=(U)(uintptr_t)img.base,page=(a[1]-base)>>12,end=page+1;
        while (end<img.size/4096 && prot[end]==prot[page]) end++;
        U info[]={base+page*4096,base,0x80,(end-page)*4096,0x1000,prot[page],0x1000000};
        check(readable(sp,8) && WORD(sp)>=sizeof info && writable(a[3],sizeof info),"image memory query");
        memcpy(PTR(a[3]),info,sizeof info);
        if (WORD(sp+4)) {check(writable(WORD(sp+4),4),"image memory length"); WORD(WORD(sp+4))=sizeof info;}
    } else if (!strcmp(n,"NtQueryVirtualMemory") && a[0]==~0u && a[2]==2 && readable(sp,8)) {
        View *v=view_at(a[1]);
        const char *file=v?v->section->name:a[1]-(U)(uintptr_t)nt.base<nt.size?"ntdll.dll":NULL;
        if (!file && a[1]-(U)(uintptr_t)sm.base<sm.size)
            file=image_of_pid(WORD(TEB+32));
        if (!file) return 0;
        char path[600];
        snprintf(path,sizeof path,"\\Device\\HarddiskVolume1\\Windows\\System32\\%s",file);
        U len=2*strlen(path),ret=WORD(sp+4);
        if (ret) {check(writable(ret,4),"mapped filename size"); WORD(ret)=10+len;}
        if (WORD(sp)<10+len) {a[0]=0x80000005; return 1;}
        check(writable(a[3],10+len),"mapped filename");
        WORD(a[3])=len|((len+2)<<16); WORD(a[3]+4)=a[3]+8;
        for (U j=0;j<=len/2;j++) ((uint16_t*)PTR(a[3]+8))[j]=(B)path[j];
    } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==5) {
        U need=184;
        if (a[3]) { check(writable(a[3],4),"process list length"); WORD(a[3])=need; }
        if (a[2]<need) { a[0]=0xc0000004; return 1; }
        if (!writable(a[1],need)) { a[0]=0xc0000005; return 1; }
        memset(PTR(a[1]),0,need);
        WORD(a[1]+68)=WORD(TEB+32);
    } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==35 && a[2]==2) {
        check(writable(a[1],2),"kernel debugger info");
        PTR(a[1])[0]=0; PTR(a[1])[1]=1;
        if (a[3]) { check(writable(a[3],4),"debug info length"); WORD(a[3])=2; }
    } else if (!strcmp(n,"NtSetInformationProcess") && a[0]==~0u && a[1]==18 && a[3]==2 && readable(a[2],2)) {
        priority_class=u16(PTR(a[2]));
        fprintf(stderr,"guest priority class %u\n",priority_class>>8);
    } else if (!strcmp(n,"NtSetInformationThread") && a[0]==~1u && a[1]==3 && a[3]==4 && readable(a[2],4)) {
        threads[current].priority=WORD(a[2]);
    } else if (!strcmp(n,"NtAllocateLocallyUniqueId") && writable(a[0],8)) {
        WORD(a[0])=0x10000+__atomic_fetch_add(&session->luid_count,1,__ATOMIC_RELAXED);
        WORD(a[0]+4)=0;
    } else if (!strcmp(n,"NtQuerySecurityObject") && ((a[0]==0x50c && objects[3].refs) || (session->launch_ui && !(a[0]&3) && a[0]>=0x500 && (a[0]-0x500)/4<nobjects && objects[(a[0]-0x500)/4].refs)) &&
               !(a[1]&~0x17u) && readable(sp,4)) {
        // Self-relative guest descriptor. LocalSystem owns the directory,
        // Administrators is its group. Only LocalSystem has full access.
        U sd[]={0x80040001,20,32,0,48,
                0x101,0x05000000,18,0x201,0x05000000,32,544,
                0x001c0002,1,0x00140000,0xf000f,0x101,0x05000000,18};
        check(writable(WORD(sp),4),"security descriptor length");
        WORD(WORD(sp))=sizeof sd;
        if (a[3]<sizeof sd) {a[0]=0xc0000023; return 1;}
        check(writable(a[2],sizeof sd),"RPC security");
        memcpy(PTR(a[2]),sd,sizeof sd);
    } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==123 && a[2]==16) {
        U pages=0;
        for (U j=0;j<sizeof committed;j++) pages+=!!committed[j];
        if (pages>peak_pages) peak_pages=pages;
        U info[]={262144-pages,pages,262144,peak_pages};
        check(writable(a[1],16),"basic performance");
        memcpy(PTR(a[1]),info,16);
        if (a[3]) {check(writable(a[3],4),"performance size"); WORD(a[3])=16;}
    } else if (!strcmp(n,"NtQueryInformationProcess") && a[0]==~0u && a[1]==1 && (a[3]==32 || a[3]==56)) {
        U limits[]={~0u,~0u,0x32000,0x159000,VM_END-VM_START,0,~0u,~0u};
        check(writable(a[2],a[3]) && readable(sp,4),"quota limits");
        memset(PTR(a[2]),0,a[3]);
        memcpy(PTR(a[2]),limits,32);
        if (WORD(sp)) {check(writable(WORD(sp),4),"quota size"); WORD(WORD(sp))=a[3];}
    } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==0x15 && a[2]==36) {
        U info[9]={0x100000,0x200000,0,0x100000,0x800000,0x100,0x200,0,0};
        check(writable(a[1],36),"file cache info");
        memcpy(PTR(a[1]),info,36);
        if (a[3]) {check(writable(a[3],4),"file cache size"); WORD(a[3])=36;}
    } else if (!strcmp(n,"NtQueryInformationProcess") && a[0]==~0u && a[1]==3 && a[3]==44) {
        U bytes=0;
        for (U j=0;j<sizeof committed;j++) bytes+=committed[j]?4096:0;
        U reserved=next_vm-VM_START;
        U info[]={reserved,reserved,0,peak_pages*4096,bytes,0,0,0,0,bytes,peak_pages*4096};
        check(writable(a[2],44) && readable(sp,4),"VM counters");
        memcpy(PTR(a[2]),info,44);
        if (WORD(sp)) {check(writable(WORD(sp),4),"counter size"); WORD(WORD(sp))=44;}
    } else if (!strcmp(n,"NtDuplicateObject") && a[0]==~0u && a[1]==~1u && a[2]==~0u) {
        check(writable(a[3],4),"duplicate thread"); // repeated duplicates share one handle value
        threads[current].open++;
        WORD(a[3])=0x3000+4*current;
    } else if (!strcmp(n,"NtDuplicateObject") && session->launch_ui && a[0]==~0u && a[2]==~0u &&
               !(a[1]&3) && a[1]>=0x500 && (a[1]-0x500)/4<nobjects && objects[(a[1]-0x500)/4].refs) {
        check(writable(a[3],4),"duplicate directory");
        objects[(a[1]-0x500)/4].refs++;
        WORD(a[3])=a[1];
    } else if (!strcmp(n,"NtAlpcQueryInformation") && a[1]==0 && a[3]==12 &&
               !(a[0]&3) && (a[0]-0x300)/4<nports) {
        U j=(a[0]-0x300)/4;
        check(writable(a[2],12) && readable(sp,4),"port information");
        WORD(a[2])=ports[j].flags;
        WORD(a[2]+4)=j+1; WORD(a[2]+8)=0;
        if (WORD(sp)) {check(writable(WORD(sp),4),"port information size"); WORD(WORD(sp))=12;}
    } else if (!strcmp(n,"NtQueryWnfStateData") && readable(a[0],8) && !a[1] && !a[2]) {
        fprintf(stderr,"WNF lookup %08x%08x\n",WORD(a[0]+4),WORD(a[0]));
        if (u64(PTR(a[0]))!=0x07851e3fa3bc0875ULL) {a[0]=0xc0000034;return 1;}
        check(readable(sp,8) && writable(WORD(sp+4),4) && writable(a[3],4),"WNF query");
        fprintf(stderr,"WNF capacity %u\n",WORD(WORD(sp+4)));
        WORD(a[3])=0; WORD(WORD(sp+4))=0;
    } else if (!strcmp(n,"NtSubscribeWnfStateChange") && readable(a[0],8) &&
               (u64(PTR(a[0]))==0x07851e3fa3bc0875ULL || (session->launch_ui && !((u64(PTR(a[0]))^0x41c64e6da3bc0074ULL)&0x30))) && !a[1]) {
        // Record the observed WP8 subscription. Notification delivery is pending.
        wnf_mask=a[2]; wnf_flags=a[3];
        fprintf(stderr,"WNF subscribed %016llx mask=%x flags=%x\n",(unsigned long long)u64(PTR(a[0])),wnf_mask,wnf_flags);
    } else if (!strcmp(n,"NtUnsubscribeWnfStateChange") && session->launch_ui && readable(a[0],8) &&
               !((u64(PTR(a[0]))^0x41c64e6da3bc0074ULL)&0x30)) {
        a[0]=0; return 1;
    } else if ((!strcmp(n,"NtClearEvent") || !strcmp(n,"NtResetEvent")) && !(a[0]&3) && (a[0]-0x400)/4<nsync) {
        U j=(a[0]-0x400)/4;
        if (syncs[j].kind>1) return 0;
        if (a[1] && !strcmp(n,"NtResetEvent")) {check(writable(a[1],4),"event state"); WORD(a[1])=syncs[j].signaled;}
        syncs[j].signaled=0;
    } else if (!strcmp(n,"NtQuerySystemInformation") && a[0]==90 && a[2]==32) {
        check(writable(a[1],32),"boot environment");
        memset(PTR(a[1]),0,32);
        memcpy(PTR(a[1]),session->boot_id,16);
        WORD(a[1]+16)=2; // EFI firmware type
        if (a[3]) {check(writable(a[3],4),"boot info size"); WORD(a[3])=32;}
    } else if (!strcmp(n,"NtAccessCheck") && a[1]==0x40 && readable(a[0],20) && readable(sp,16)) {
        // SM checks the duplicated guest impersonation token after reverting.
        if (!token_client || !(token_access&8) || !a[2] || (a[2]&0xff000000)) return 0;
        U sd=a[0],acl=WORD(sd+16),ctl=u16(PTR(sd+2)),remaining=a[2];
        if (*PTR(sd)!=1 || !(ctl&4) || !acl) return 0;
        if (ctl&0x8000) acl+=sd;
        check(readable(acl,8),"access ACL");
        U bytes=u16(PTR(acl+2)),count=u16(PTR(acl+4)),off=8;
        if (bytes<8 || !readable(acl,bytes)) return 0;
        for (U j=0;j<count && remaining;j++) {
            if (off+16>bytes) return 0;
            B *ace=PTR(acl+off),*sid=ace+8;
            U len=u16(ace+2),mask=u32(ace+4);
            if (len<16 || off+len>bytes || len!=16+4*sid[1] || sid[0]!=1 || ace[0]>1 || (mask&0xf0000000)) return 0;
            off+=len;
            if (ace[1]&8) continue;
            // Only LocalSystem and its Administrators and Everyone memberships.
            if (u16(sid+2)) return 0;
            U auth=u32(sid+4);
            int match=(auth==0x05000000 && ((sid[1]==1 && u32(sid+8)==18) ||
                      (sid[1]==2 && u32(sid+8)==32 && u32(sid+12)==544))) ||
                      (auth==0x01000000 && sid[1]==1 && !u32(sid+8));
            if (!match) return 0; // guest group membership is incomplete
            if (ace[0]==1 && (remaining&mask)) break;
            remaining&=~mask;
        }
        check(writable(WORD(sp+4),4) && writable(WORD(sp+8),4) && writable(WORD(sp+12),4),"access result");
        U capacity=WORD(WORD(sp+4)); WORD(WORD(sp+4))=8;
        if (capacity<8) {a[0]=0xc0000023;return 1;}
        check(writable(WORD(sp),8),"privilege set");
        memset(PTR(WORD(sp)),0,8);
        WORD(WORD(sp+8))=remaining?0:a[2];
        WORD(WORD(sp+12))=remaining?0xc0000022:0;
        fprintf(stderr,"SM access check client=%u requested=%x remaining=%x\n",token_client,a[2],remaining);
    } else if (!strcmp(n,"NtClose") && a[0]==0x340 && sm_connected) {
        sm_connected=0;
    } else if (!strcmp(n,"NtCreateSection")) {
        check(writable(sp,12),"section arguments");
        if (WORD(sp+8)) {
            fprintf(stderr,"file section flags=%08x protection=%x file=%x\n",WORD(sp+4),WORD(sp),WORD(sp+8));
        }
        U flags=WORD(sp+4)&~0x400000u; // SEC_BASED
        fprintf(stderr,"section flags=%x protection=%x\n",flags,WORD(sp));
        if (WORD(sp+8) || WORD(sp)!=4 || (flags!=0x8000000 && flags!=0x4000000)) return 0;
        check(writable(a[0],4) && readable(a[3],8),"section");
        uint64_t len=u64(PTR(a[3]));
        check(len && len<=0x1000000,"section length");
        int fd=WORD(TEB+32)==44 && nsections==1 && len==PORT_SIZE?96:memfd_create("wp8-section",0);
        U sz=(len+4095)&~4095u;
        if (fd==96 && WORD(TEB+32)==44) check(lseek(fd,0,SEEK_END)==sz,"API section size");
        else check(fd>=0 && !ftruncate(fd,sz),"back section");
        U slot=section_slot();
        sections[slot]=(Section){fd,sz,flags==0x4000000,0,++sec_seq};
        char name[512];
        if (a[2] && readable(a[2],24) && guest_name(WORD(a[2]+8),name) &&
            !strcasecmp(name,"\\Windows\\SharedSection")) shared_fd=fd;
        if (WORD(TEB+32)==MOBILEUI_PID && a[2] && readable(a[2],24) && guest_name(WORD(a[2]+8),name)
            && !strncasecmp(name,"ScreenCap.Map.",14) && strlen(name)<sizeof capture_names[slot].name) {
            capture_names[slot].id=sections[slot].id;
            strcpy(capture_names[slot].name,name);
        }
        WORD(a[0])=0xc00+4*slot;
    } else if (!strcmp(n,"NtMapViewOfSection") && (a[0]-0xc00)/4<nsections && a[1]==~0u) {
        Section sec=sections[(a[0]-0xc00)/4];
        check(writable(sp,24) && writable(a[2],4) && writable(WORD(sp+8),4),"view arguments");
        U size=WORD(sp+8),req_base=WORD(a[2]),addr=next_vm;
        fprintf(stderr,"section args base=%x offset=%x size=%x prot=%x\n",req_base,WORD(sp+4),WORD(size),WORD(sp+20));
        uint64_t off=0;
        if (WORD(sp+4)) {
            if (!readable(WORD(sp+4),8)) return 0;
            off=u64(PTR(WORD(sp+4)));
        }
        if (off>=sec.size || (off&0xffffu) || WORD(size)>sec.size-(U)off || ((sec.fd==97||sec.ro)?WORD(sp+20)!=2:(WORD(sp+20)!=4 && WORD(sp+20)!=2)) || sec.fd<0) return 0;
        U vlen=WORD(size)?((WORD(size)+4095u)&~4095u):(sec.size-(U)off);
        if (vlen>sec.size-(U)off) vlen=sec.size-(U)off;
        int prot=(sec.fd==97||sec.ro||WORD(sp+20)==2)?PROT_READ:PROT_READ|PROT_WRITE;
        /* ESE maps read-only data, then switches individual pages to
           PAGE_WRITECOPY. Private mappings keep dirty pages off disk. */
        int cow=private_data_view(sec.data_file,WORD(sp+20));
        int sharing=cow?MAP_PRIVATE:MAP_SHARED;
        if (req_base) {
            if ((req_base&0xffffu) || req_base<VM_START || vlen>VM_END-req_base || nregions>=256) { a[0]=0xc0000018; return 1; }
            void *m=mmap(PTR(req_base),vlen,prot,sharing,sec.fd,(off_t)off+sec.base_offset);
            if (m!=PTR(req_base)) { if (m!=MAP_FAILED) munmap(m,vlen); a[0]=0xc0000018; return 1; }
            addr=req_base;
        } else {
            if (addr>=VM_END || vlen>VM_END-addr) addr=vm_gap(vlen);
            if (!addr || nregions>=256) { a[0]=0xc0000017; return 1; }
            check(mmap(PTR(addr),vlen,prot,sharing,sec.fd,(off_t)off+sec.base_offset)==PTR(addr),"section view");
            if (addr+vlen>next_vm) next_vm=(addr+vlen+65535)&~65535u;
        }
        regions[nregions++]=(Region){addr,vlen,1,sec.id,cow};
        U initial=sec.reserved?WORD(sp):vlen;
        check(initial<=vlen,"section commit size");
        initial=(initial+4095)&~4095u;
        if (initial<vlen) check(!mprotect(PTR(addr+initial),vlen-initial,PROT_NONE),"reserve section");
        memset(committed+((addr-VM_START)>>12),prot==PROT_READ?2:4,initial>>12);
        if (sec.fd==97) {
            csr_base=addr; csr_size=vlen;
            if (WORD(TEB+32)==MOBILEUI_PID) fprintf(stderr,"P%u MobileUI mapped CSR section at %x\n",MOBILEUI_PID,addr);
            else fprintf(stderr,"WinInit mapped CSRSS shared section at %x\n",addr);
        }
        WORD(a[2])=addr; WORD(size)=vlen;
    } else if (!strcmp(n,"NtUnmapViewOfSection") && a[0]==~0u) {
        // Data views created by NtMapViewOfSection above. Image views are handled in images.h.
        U j=0;
        while (j<nregions && !(a[1]-regions[j].base<regions[j].size && regions[j].mapped)) j++;
        if (j==nregions) return 0;
        Region r=regions[j];
        check(!munmap(PTR(r.base),r.size),"unmap data view");
        if (r.base>=VM_START && r.base<VM_END) memset(committed+((r.base-VM_START)>>12),0,r.size>>12);
        regions[j]=regions[--nregions];
        fprintf(stderr,"unmapped data view %x +%x\n",r.base,r.size);
    } else if (!strcmp(n,"NtQueryVolumeInformationFile") && (a[0]-0xd00)/4<system_handles) {
        check(writable(sp,4) && WORD(sp)==4 && writable(a[1],8) && a[3]==8 && writable(a[2],8),"device info");
        WORD(a[2])=7; WORD(a[2]+4)=0;
        WORD(a[1])=0; WORD(a[1]+4)=8;
    } else return 0;
    a[0]=0;
    return 1;
}
