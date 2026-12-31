static void sy_signal(U h);
/* Guest named pipes. Uses pipecore.h for the host part. Handles are local to one process, in
 * PIPE_HANDLE + 4*slot, for both ends of a pipe.
 *
 * Supported: NtCreateNamedPipeFile; client open through NtCreateFile/NtOpenFile; NtReadFile and
 * NtWriteFile (byte and message pipes); FSCTL_PIPE_LISTEN and FSCTL_PIPE_DISCONNECT; completion port
 * association through NtSetInformationFile; FilePipeInformation and FilePipeLocalInformation; NtClose.
 * A read or listen that cannot finish stays pending and is completed by pipes_complete(), which runs
 * before every request and when every guest thread is blocked. A finished request signals its event
 * and, for a handle associated with the thread pool port and a request without APC routine, posts a
 * packet {key, overlapped pointer, status, information}.
 *
 * Not yet: APC delivery, blocking (synchronous) operations that would have to wait, writes that
 * would block, FSCTL_PIPE_WAIT, PEEK, TRANSCEIVE and IMPERSONATE, handle inheritance into children,
 * security descriptors. Those still stop with "unimplemented NT request" so the gap shows up. */
#include "pipecore.h"
#include <poll.h>
#include <stdlib.h>
#include <sys/ioctl.h>

#define PIPE_HANDLE 0xb000u
#define PIPE_SLOTS 16
#define FSCTL_PIPE_DISCONNECT 0x110004u
#define FSCTL_PIPE_LISTEN 0x110008u
#define NT_PENDING 0x103u
#define NT_BUFFER_OVERFLOW 0x80000005u
#define NT_PIPE_CONNECTED 0xc00000b2u
#define NT_PIPE_LISTENING 0xc00000b3u
#define NT_PIPE_DISCONNECTED 0xc00000b0u
#define NT_PIPE_CLOSING 0xc00000b1u
#define NT_PIPE_BROKEN 0xc000014bu
#define NT_PIPE_EMPTY 0xc00000d9u

typedef struct { int pending; U iosb,event,apc,context,buf,len; } PipeOp;
typedef struct {
    int used,server,data,synchronous,port,messages,nowait,share;
    U key,max,in_quota,out_quota;
    char canon[PIPE_NAME_MAX];
    PipeInstance p;
    PipeOp listen,rd;
    B *spill;
    U spill_len,spill_off;
    U skip_flags; // FILE_SKIP_* from SetFileCompletionNotificationModes
} PipeEnd;
static PipeEnd pipes[PIPE_SLOTS];

static int pipe_slot(U h) {
    U i=(h-PIPE_HANDLE)/4;
    return !(h&3) && i<PIPE_SLOTS && pipes[i].used?(int)i:-1;
}
static int pipe_alloc(void) {
    for (int i=0;i<PIPE_SLOTS;i++) if (!pipes[i].used) {
        memset(&pipes[i],0,sizeof pipes[i]);
        pipes[i].data=-1; pipes[i].p.marker=pipes[i].p.listener=-1;
        return i;
    }
    return -1;
}
static void pipe_signal(U event) {
    sy_signal(event);
    if ((event-0x400)/4<nsync && !(event&3) && syncs[(event-0x400)/4].kind!=~0u) syncs[(event-0x400)/4].signaled=1;
}
static void pipe_data(int i,int fd) {
    fcntl(fd,F_SETFL,O_NONBLOCK);
    int size=1<<20;
    setsockopt(fd,SOL_SOCKET,SO_SNDBUF,&size,sizeof size);
    pipes[i].data=fd;
}
// A finished request. A failure that is returned at once (pending==0) gives no event and no packet.
static void pipe_done(int i,int pending,U iosb,U status,U info,U event,U apc,U context) {
    if (iosb && writable(iosb,8)) { WORD(iosb)=status; WORD(iosb+4)=info; }
    if (!pending && status>=0xc0000000u) return;
    pipe_signal(event);
    if (apc) fprintf(stderr,"pipe: APC completion not delivered\n");
    else if (pipes[i].port && context) post((Packet){pipes[i].key,context,status,info});
}
static int pipe_listening(int i) { return pipes[i].server && pipes[i].p.listener>=0; }

// 1 when finished with *status and *info, 0 when it would have to wait.
static int pipe_try_read(int i,U buf,U len,U *status,U *info) {
    PipeEnd *e=&pipes[i];
    *info=0;
    if (e->data<0) { *status=pipe_listening(i)?NT_PIPE_LISTENING:NT_PIPE_DISCONNECTED; return 1; }
    if (len>65536) len=65536;
    check(writable(buf,len),"pipe read buffer");
    if (!len) { *status=0; return 1; }
    if (e->messages) {
        if (!e->spill) {
            ssize_t size=recv(e->data,NULL,0,MSG_PEEK|MSG_TRUNC|MSG_DONTWAIT);
            if (size<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) return 0;
            if (size<=0) { *status=NT_PIPE_BROKEN; return 1; }
            e->spill=malloc(size);
            check(e->spill && recv(e->data,e->spill,size,MSG_DONTWAIT)==size,"pipe message");
            e->spill_len=size; e->spill_off=0;
        }
        U avail=e->spill_len-e->spill_off,n=avail<len?avail:len;
        memcpy(PTR(buf),e->spill+e->spill_off,n);
        e->spill_off+=n; *info=n;
        if (e->spill_off==e->spill_len) { free(e->spill); e->spill=NULL; *status=0; }
        else *status=NT_BUFFER_OVERFLOW; // the rest comes with the next read
        return 1;
    }
    ssize_t n=recv(e->data,PTR(buf),len,MSG_DONTWAIT);
    if (n>0) { *status=0; *info=n; return 1; }
    if (n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) return 0;
    *status=NT_PIPE_BROKEN;
    return 1;
}
// 1 when finished, 0 when it would have to wait (not supported yet).
static int pipe_try_write(int i,U buf,U len,U *status,U *info) {
    PipeEnd *e=&pipes[i];
    *info=0;
    if (e->data<0) { *status=pipe_listening(i)?NT_PIPE_LISTENING:NT_PIPE_DISCONNECTED; return 1; }
    check(readable(buf,len),"pipe write buffer");
    if (!len) { *status=0; return 1; } // a zero-length message is not sent
    U done=0;
    while (done<len) {
        ssize_t n=send(e->data,PTR(buf)+done,len-done,MSG_NOSIGNAL|MSG_DONTWAIT);
        if (n>0) { done+=n; continue; }
        if (n<0 && errno==EINTR) continue;
        if (n<0 && (errno==EPIPE || errno==ECONNRESET)) { *status=NT_PIPE_CLOSING; return 1; }
        fprintf(stderr,"pipe write would block (%u of %u sent, errno %d)\n",done,len,errno);
        return 0;
    }
    *status=0; *info=len;
    return 1;
}
static void pipe_close_data(int i) {
    PipeEnd *e=&pipes[i];
    if (e->data>=0) close(e->data);
    e->data=-1;
    free(e->spill);
    e->spill=NULL; e->spill_len=e->spill_off=0;
}
// Called before every request: completes pending listens and reads that can finish now.
static void pipes_complete(void) {
    for (int i=0;i<PIPE_SLOTS;i++) {
        PipeEnd *e=&pipes[i];
        if (!e->used) continue;
        /* PIPE_NOWAIT returns STATUS_PIPE_LISTENING without a pending IRP.
           The next client still connects, even if the server never calls
           ConnectNamedPipe again. Complete only a real pending operation. */
        if ((e->listen.pending || (e->server && e->nowait)) && e->data<0 && e->p.listener>=0) {
            struct pollfd pf={e->p.listener,POLLIN,0};
            int fd=poll(&pf,1,0)==1?pipe_accept(&e->p):-1;
            if (fd>=0) {
                pipe_data(i,fd);
                fprintf(stderr,"pipe %s instance %u: client connected\n",e->canon,e->p.index);
                if (e->listen.pending) {
                    e->listen.pending=0;
                    pipe_done(i,1,e->listen.iosb,0,0,e->listen.event,e->listen.apc,e->listen.context);
                }
            }
        }
        if (e->rd.pending) {
            U status,info;
            if (pipe_try_read(i,e->rd.buf,e->rd.len,&status,&info)) {
                e->rd.pending=0;
                pipe_done(i,1,e->rd.iosb,status,info,e->rd.event,e->rd.apc,e->rd.context);
            }
        }
    }
}
// Resolve an object name to a canonical pipe name. 0: not a pipe, let others look at it.
// 1: a pipe; *status says whether the name is usable.
static int pipe_object(U oa,char *canon,U *status,char *shown) {
    char path[512];
    if (!guest_name(WORD(oa+8),path)) return 0;
    U root=WORD(oa+4);
    if (root) {
        if (root!=0x700 || !dir_open[0] || strlen(path)+18>=sizeof path) return 0; // only the pipe directory
        char full[1024];
        snprintf(full,sizeof full,"\\Device\\NamedPipe\\%s",path[0]=='\\'?path+1:path);
        strcpy(path,full);
    }
    strcpy(shown,path);
    const char *dir="\\Device\\NamedPipe\\";
    size_t dl=strlen(dir);
    if (!strncasecmp(path,dir,dl)) {
        const char *leaf=path+dl;
        // Prefix directories are handled with the object namespace.
        if (!strncasecmp(leaf,"ProtectedPrefix",15) || !strncasecmp(leaf,"Sessions",8)) return 0;
        if (!*leaf) return 0; // the directory itself
    }
    U s=pipe_canonical(path,canon,PIPE_NAME_MAX);
    if (s==PS_NOT_FOUND) return 0; // another device
    *status=s;
    return 1;
}
static U pipe_state(int i) {
    return pipes[i].data>=0?3:pipe_listening(i)?2:1;
}
static int pipe_call(const char *n,U *a) {
    U sp=a[13];
    char canon[PIPE_NAME_MAX],shown[512];
    U status=0;
    if (!strcmp(n,"NtCreateNamedPipeFile")) {
        check(writable(a[0],4) && readable(a[2],24) && writable(a[3],8) && readable(sp,40),"named pipe arguments");
        if (!pipe_object(a[2],canon,&status,shown)) return 0;
        U share=WORD(sp),disposition=WORD(sp+4),options=WORD(sp+8),type=WORD(sp+12),read_mode=WORD(sp+16),max=WORD(sp+24);
        if (!status && disposition!=2 && disposition!=3) status=PS_INVALID_PARAMETER;
        if (!status && (type>1 || read_mode>1 || WORD(sp+20)>1 || (!type && read_mode) || !max)) status=PS_INVALID_PARAMETER;
        int slot=status?-1:pipe_alloc();
        if (!status && slot<0) status=0xc000009a; // insufficient resources
        if (!status) {
            PipeSpec spec={(int)type,max};
            status=pipe_create(&pipes[slot].p,session->boot_id,canon,&spec);
        }
        if (status) {
            fprintf(stderr,"pipe create %s failed %08x\n",shown,status);
            a[0]=status;
            return 1;
        }
        PipeEnd *e=&pipes[slot];
        e->used=1; e->server=1; e->messages=type; e->nowait=WORD(sp+20); e->share=share&3;
        e->max=max; e->in_quota=WORD(sp+28); e->out_quota=WORD(sp+32);
        e->synchronous=!!(options&0x30);
        snprintf(e->canon,sizeof e->canon,"%s",canon);
        fprintf(stderr,"pipe %s instance %u created type=%u max=%x\n",canon,e->p.index,type,max);
        WORD(a[0])=PIPE_HANDLE+4*slot;
        WORD(a[3])=0; WORD(a[3]+4)=e->p.index?1:2; // FILE_OPENED, FILE_CREATED
        a[0]=0;
        return 1;
    }
    if ((!strcmp(n,"NtCreateFile") || !strcmp(n,"NtOpenFile")) && readable(a[2],24) && writable(a[0],4) && writable(a[3],8) && readable(sp,8)) {
        int create=n[2]=='C';
        if (!pipe_object(a[2],canon,&status,shown)) return 0;
        U options=create?(readable(sp,20)?WORD(sp+16):0):WORD(sp+4);
        int fd=-1,messages=0,slot=-1;
        if (!status) status=(slot=pipe_alloc())<0?0xc000009a:0;
        if (!status) status=pipe_connect(&fd,session->boot_id,canon,&messages);
        if (status) {
            fprintf(stderr,"pipe open %s failed %08x\n",shown,status);
            a[0]=status;
            return 1;
        }
        PipeEnd *e=&pipes[slot];
        e->used=1; e->messages=messages; e->synchronous=!!(options&0x30); e->max=~0u;
        e->in_quota=e->out_quota=4096;
        snprintf(e->canon,sizeof e->canon,"%s",canon);
        pipe_data(slot,fd);
        fprintf(stderr,"pipe %s opened by client\n",canon);
        WORD(a[0])=PIPE_HANDLE+4*slot;
        WORD(a[3])=0; WORD(a[3]+4)=1;
        a[0]=0;
        return 1;
    }
    int i=a[0]>=PIPE_HANDLE?pipe_slot(a[0]):-1;
    if (i<0) return 0;
    PipeEnd *e=&pipes[i];
    if (!strcmp(n,"NtClose")) {
        pipe_close_data(i);
        pipe_destroy(&e->p);
        e->used=0;
        a[0]=0;
        return 1;
    }
    if (!strcmp(n,"NtSetInformationFile") && readable(sp,4) && (WORD(sp)==30 || WORD(sp)==61)) {
        // FileCompletionInformation / FileReplaceCompletionInformation: {Port, Key}, as thread pool I/O does.
        check(a[3]==8 && readable(a[2],8) && writable(a[1],8),"pipe completion association");
        if (WORD(a[2])!=PORT || !completion) return 0;
        e->port=1; e->key=WORD(a[2]+4);
        WORD(a[1])=0; WORD(a[1]+4)=0;
        fprintf(stderr,"pipe %s instance %u: completion key %x\n",e->canon,e->p.index,e->key);
        a[0]=0;
        return 1;
    }
    if (!strcmp(n,"NtSetInformationFile") && readable(sp,4) && WORD(sp)==41) {
        // FileIoCompletionNotificationInformation: SetFileCompletionNotificationModes flags.
        check(a[3]==4 && readable(a[2],4) && writable(a[1],8),"pipe completion notification modes");
        if (WORD(a[2])&~7u) { a[0]=PS_INVALID_PARAMETER; return 1; }
        e->skip_flags=WORD(a[2]);
        WORD(a[1])=0; WORD(a[1]+4)=0;
        a[0]=0;
        return 1;
    }
    if (!strcmp(n,"NtSetInformationFile") && readable(sp,4) && WORD(sp)==23) {
        // FilePipeInformation: {ReadMode, CompletionMode}
        check(a[3]==8 && readable(a[2],8) && writable(a[1],8),"pipe information");
        if (WORD(a[2])>1 || WORD(a[2]+4)>1 || (WORD(a[2]) && !e->messages)) { a[0]=PS_INVALID_PARAMETER; return 1; }
        e->nowait=WORD(a[2]+4);
        WORD(a[1])=0; WORD(a[1]+4)=0;
        a[0]=0;
        return 1;
    }
    if (!strcmp(n,"NtQueryInformationFile") && readable(sp,4) && (WORD(sp)==23 || WORD(sp)==24)) {
        U cls=WORD(sp),size=cls==23?8:40;
        check(writable(a[1],8) && writable(a[2],size) && a[3]>=size,"pipe query");
        U v[10]={0};
        if (cls==23) { v[0]=e->messages; v[1]=e->nowait; }
        else {
            int avail=0;
            if (e->data>=0 && ioctl(e->data,FIONREAD,&avail)) avail=0;
            v[0]=e->messages;
            v[1]=e->share==2?0:e->share==1?1:2; // inbound, outbound, duplex
            v[2]=e->max; v[3]=pipe_count(session->boot_id,e->canon);
            v[4]=e->in_quota; v[5]=avail+(e->spill?e->spill_len-e->spill_off:0);
            v[6]=e->out_quota; v[7]=e->out_quota; v[8]=pipe_state(i); v[9]=e->server;
        }
        memcpy(PTR(a[2]),v,size);
        WORD(a[1])=0; WORD(a[1]+4)=size;
        a[0]=0;
        return 1;
    }
    if ((!strcmp(n,"NtReadFile") || !strcmp(n,"NtWriteFile")) && readable(sp,20)) {
        int write=n[2]=='W';
        U iosb=WORD(sp),buf=WORD(sp+4),len=WORD(sp+8),info=0;
        check(writable(iosb,8),"pipe io status");
        if (write) {
            if (!pipe_try_write(i,buf,len,&status,&info)) return 0;
        } else if (!pipe_try_read(i,buf,len,&status,&info)) {
            if (e->nowait) { status=NT_PIPE_EMPTY; info=0; }
            else if (e->synchronous || e->rd.pending) return 0; // would have to block
            else {
                e->rd=(PipeOp){1,iosb,a[1],a[2],a[3],buf,len};
                WORD(iosb)=NT_PENDING; WORD(iosb+4)=0;
                a[0]=NT_PENDING;
                return 1;
            }
        }
        pipe_done(i,0,iosb,status,info,a[1],a[2],a[3]);
        a[0]=status;
        return 1;
    }
    if (!strcmp(n,"NtCancelIoFile") || !strcmp(n,"NtCancelIoFileEx")) {
        U iosb=!strcmp(n,"NtCancelIoFile")?a[1]:a[2];
        if (!writable(iosb,8)) { a[0]=0xc0000005; return 1; }
        if (e->listen.pending) {
            PipeOp op=e->listen; e->listen.pending=0;
            pipe_done(i,1,op.iosb,0xc0000120u,0,op.event,op.apc,op.context);
        }
        if (e->rd.pending) {
            PipeOp op=e->rd; e->rd.pending=0;
            pipe_done(i,1,op.iosb,0xc0000120u,0,op.event,op.apc,op.context);
        }
        WORD(iosb)=0; WORD(iosb+4)=0;
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtFsControlFile") && readable(sp,24)) {
        U iosb=WORD(sp),code=WORD(sp+4);
        if (code!=FSCTL_PIPE_LISTEN && code!=FSCTL_PIPE_DISCONNECT) return 0;
        check(writable(iosb,8),"pipe control status");
        if (!e->server) { a[0]=PS_INVALID_PARAMETER; return 1; }
        if (code==FSCTL_PIPE_DISCONNECT) {
            pipe_close_data(i);
            e->listen.pending=e->rd.pending=0;
            check(pipe_relisten(&e->p,session->boot_id),"pipe listen again");
            WORD(iosb)=0; WORD(iosb+4)=0;
            a[0]=0;
            return 1;
        }
        if (e->data>=0) { a[0]=NT_PIPE_CONNECTED; return 1; }
        check(!e->listen.pending,"pipe listen");
        if (e->p.listener<0) { a[0]=NT_PIPE_DISCONNECTED; return 1; }
        struct pollfd pf={e->p.listener,POLLIN,0};
        int fd=poll(&pf,1,0)==1?pipe_accept(&e->p):-1;
        if (fd>=0) {
            pipe_data(i,fd);
            pipe_done(i,0,iosb,0,0,a[1],a[2],a[3]);
            a[0]=0;
            return 1;
        }
        if (e->nowait) {
            pipe_done(i,0,iosb,0xc00000b3u,0,a[1],a[2],a[3]); // STATUS_PIPE_LISTENING
            a[0]=0xc00000b3u;
            return 1;
        }
        if (e->synchronous) return 0; // would have to block; report it instead
        e->listen=(PipeOp){1,iosb,a[1],a[2],a[3],0,0};
        WORD(iosb)=NT_PENDING; WORD(iosb+4)=0;
        fprintf(stderr,"pipe %s instance %u: listen pending\n",e->canon,e->p.index);
        a[0]=NT_PENDING;
        return 1;
    }
    return 0;
}
