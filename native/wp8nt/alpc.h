/* General ALPC between guest processes (checkpoint 9).
 *
 * Until now only the fixed SMSS/CSRSS handshakes had ALPC. This file gives every client process
 * (WinInit, services.exe, lsass.exe and later ones) real ports under \RPC Control\ and \Security\.
 * Design idea follows WinDroid's nt/alpc.cpp (connection port, communication ports, completion
 * packets, a request that waits for its reply); no code was taken from it.
 *
 *   server port    NtAlpcCreatePort binds an abstract AF_UNIX SOCK_SEQPACKET listener
 *                  wp8nt-alpc.<boot>.<hash of upper-cased name>. Nothing touches the file system.
 *   client port    NtAlpcConnectPort(Ex) connects, sends a CONNECT frame (the connection message)
 *                  and waits for ACCEPT or REFUSE.
 *   accept         NtAlpcAcceptConnectPort keeps the accepted socket as the communication port.
 *   messages       one frame per datagram: 20 byte header {frame, pid, tid, id, kind}, then the
 *                  PORT_MESSAGE with its data. kind: 1 request, 2 reply, 3 datagram.
 *                  Kind bit 31 marks a snapshot following the inline payload.
 *   receive        every message of every communication port is delivered through the server's
 *                  connection port queue, as in the real kernel. When the port has a completion
 *                  port association (NtAlpcSetInformation class 2) each arrival posts a packet
 *                  {key, 0, 0, 0}; the pool thread then drains it with NtAlpcSendWaitReceivePort.
 *   waits          a thread that must wait gets state AL_WAIT; alpc_poll() (run by the scheduler,
 *                  also while idle) completes it or lets it time out.
 *
 * Message attributes are laid out highest bit first (security 12 bytes, view 16, context 20,
 * handle 16, token 24) after an 8 byte header; this was read from ntdll's AlpcGetMessageAttribute.
 * Context and snapshot view attributes are supported. Not supported yet: handle and
 * token attributes, security attributes, NtAlpcOpenSender*, cancel, connection port closing
 * messages other than LPC_PORT_CLOSED. Those stop with "unimplemented NT request". */
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <stddef.h>

#define AL_BASE 0x9000u
#define AL_MAX 256
#define AL_QMAX 32
#define AL_OWED 256
#define AL_FRAME 0x3000
#define AL_WAIT 0x200000u
enum { AL_FREE, AL_SERVER, AL_COMM_S, AL_COMM_C };
enum { F_CONNECT=1, F_ACCEPT, F_REFUSE, F_MSG };
enum { OP_RECV=1, OP_REPLY, OP_CONNECT };
enum { MK_REQUEST=1, MK_REPLY=2, MK_DATAGRAM=3, MK_CONNECTION_REPLY=11 };
typedef struct { int ftype; U id,pid,tid,mk,from,len; int fd; B *data; U viewlen,identification; } AlMsg; /* data: PORT_MESSAGE + payload */
typedef struct { U id,pid,tid; int fd; } AlPend;
typedef struct {
    int kind,fd,state; /* state of a client port: 0 ready, 1 connecting, 2 refused, 3 closed */
    U key,comp,context,max,parent,seq,dispatcher,port_flags,async_connect;
    char name[512];
    AlMsg q[AL_QMAX]; U qh,qn;
    AlPend pend[8];
    // Static identification contexts. No privilege transfer. Handles are local to
    // this guest port. No host credentials travel on the transport.
    U identities[64],context_level[64],default_identity;
    int passive_peer;
    B handle_flags[2]; /* guest inherit, protect from close */
    struct { U id,context; } async_calls[32];
    struct { U id; B payload[256]; } reserve[8];
} AlObj;
static AlObj alo[AL_MAX];
static struct { U op,obj,id,recv,lenp,rattrs,out; uint64_t deadline; int timed; } alw[MAX_THREADS];
static struct { U id,obj,pid,tid,identification; } owed[AL_OWED]; /* requests handed to the server, not yet answered */
static U al_ids,al_active;

static U al_pid(void) { return WORD(TEB+32); }
static U al_tid(void) { return current?WORD(threads[current].teb+36):WORD(TEB+36); }
static AlObj *al_get(U h,int *i) {
    U k=(h-AL_BASE)/4;
    if ((h&3) || h<AL_BASE || k>=AL_MAX || !alo[k].kind) return NULL;
    if (i) *i=k;
    return &alo[k];
}
static U al_handle(int i) { return AL_BASE+4*i; }
static void al_address(struct sockaddr_un *sa,socklen_t *len,const char *name) {
    uint64_t h=1469598103934665603ull;
    for (const char *p=name;*p;p++) h=(h^(uint8_t)(*p>='a'&&*p<='z'?*p-32:*p))*1099511628211ull;
    uint64_t boot; memcpy(&boot,session->boot_id,8);
    memset(sa,0,sizeof *sa);
    sa->sun_family=AF_UNIX;
    int n=snprintf(sa->sun_path+1,sizeof sa->sun_path-1,"wp8nt-alpc.%016llx.%016llx",(unsigned long long)boot,(unsigned long long)h);
    *len=offsetof(struct sockaddr_un,sun_path)+1+n;
}
static int al_new(void) {
    for (int i=0;i<AL_MAX;i++) if (!alo[i].kind) { memset(&alo[i],0,sizeof alo[i]); alo[i].fd=-1; return i; }
    return -1;
}
static void al_drop(AlMsg *m) { free(m->data); m->data=NULL; if (m->fd>=0) close(m->fd); m->fd=-1; }
static void al_free(int i) {
    AlObj *o=&alo[i];
    av_close(al_handle(i));
    if (o->passive_peer) close(o->passive_peer-1);
    for (U k=0;k<o->qn;k++) al_drop(&o->q[(o->qh+k)%AL_QMAX]);
    for (int k=0;k<8;k++) if (o->pend[k].id) close(o->pend[k].fd);
    for (int k=0;k<AL_OWED;k++) if (owed[k].id && owed[k].obj==(U)i+1) owed[k].id=0;
    if (o->fd>=0) close(o->fd);
    for (int k=0;k<AL_MAX;k++) if (alo[k].kind==AL_COMM_S && alo[k].parent==(U)i && k!=i) { if (alo[k].fd>=0) close(alo[k].fd); av_close(al_handle(k)); alo[k].kind=0; }
    memset(o,0,sizeof *o); o->fd=-1;
}
static void al_post(AlObj *o) {
    if (!o->comp) return;
    int p=port_index(o->comp);
    if (p>=0) post_to(p,(Packet){o->key,0,0,0});
}
static int synchronous_reply(U i,const AlMsg *m) {
    if (m->mk!=MK_REPLY || m->ftype!=F_MSG) return 0;
    for (U t=0;t<nth;t++) if (threads[t].state==AL_WAIT && alw[t].obj==i &&
        alw[t].op==OP_REPLY && alw[t].id==m->id) return 1;
    return 0;
}
static void al_push(int i,AlMsg m) {
    AlObj *o=&alo[i];
    o->q[(o->qh+o->qn++)%AL_QMAX]=m;
    if (!synchronous_reply(i,&m)) al_post(o);
}
static int al_send_view(int fd,U ftype,U id,U mk,const B *msg,U len,U base,U vlen,U pid_override) {
    static B buf[20+AL_FRAME+AV_LIMIT];
    U hdr[5]={ftype,pid_override?pid_override:al_pid(),al_tid(),id,mk};
    if (len>AL_FRAME) return 0;
    if (vlen) {
        if (vlen>AV_LIMIT || !av_access(base,vlen)) return 0;
        hdr[4]|=0x80000000u;
        memcpy(buf+20+len,PTR(base),vlen);
    }
    memcpy(buf,hdr,20); if (len) memcpy(buf+20,msg,len);
    return send(fd,buf,20+len+vlen,MSG_NOSIGNAL|MSG_DONTWAIT)==(ssize_t)(20+len+vlen);
}
static int al_frame(int fd,U ftype,U id,U mk,const B *msg,U len) {
    return al_send_view(fd,ftype,id,mk,msg,len,0,0,0);
}
/* Read what a socket has for object i. Messages of communication ports go to their server port. */
static void al_read(int i) {
    AlObj *o=&alo[i];
    static B buf[20+AL_FRAME+AV_LIMIT];
    for (int guard=0;guard<AL_QMAX;guard++) {
        int target=o->kind==AL_COMM_S?(int)o->parent:i;
        if (alo[target].qn>=AL_QMAX) return;
        if (o->kind==AL_SERVER) {
            int c=accept4(o->fd,NULL,NULL,SOCK_CLOEXEC);
            if (c<0) return;
            struct pollfd pf={c,POLLIN,0};
            ssize_t n=poll(&pf,1,200)==1?recv(c,buf,sizeof buf,MSG_TRUNC):-1;
            U *h=(U *)buf;
            if (n<44 || n>20+AL_FRAME || h[0]!=F_CONNECT) { close(c); continue; }
            AlMsg m={F_CONNECT,h[3],h[1],h[2],MK_REQUEST,0,(U)n-20,c,malloc(n-20)};
            if (!m.data) { close(c); return; }
            memcpy(m.data,buf+20,n-20);
            al_push(i,m);
            continue;
        }
        ssize_t n=recv(o->fd,buf,sizeof buf,MSG_DONTWAIT|MSG_TRUNC);
        if (n>(ssize_t)sizeof buf) continue;
        if (n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) return;
        if (n<20) { /* peer closed */
            close(o->fd); o->fd=-1; o->state=3;
            if (o->kind==AL_COMM_S) {
                B *m=calloc(1,24); /* LPC_PORT_CLOSED */
                m[2]=24; m[4]=6;
                al_push(target,(AlMsg){F_MSG,0,0,0,MK_DATAGRAM,(U)i+1,24,-1,m});
            }
            return;
        }
        U *h=(U *)buf;
        AlMsg m={(int)h[0],h[3],h[1],h[2],h[4],0,(U)n-20,-1,malloc(n-20>0?n-20:1)};
        if (!m.data) return;
        memcpy(m.data,buf+20,n-20);
        m.identification=m.mk&0x60000000u;
        m.mk&=~0x60000000u;
        if (m.mk&0x80000000u) {
            U bytes=m.len>=24?24+u16(m.data):0;
            if (m.ftype!=F_MSG || !bytes || bytes>AL_FRAME || bytes>=m.len || m.len-bytes>AV_LIMIT) { free(m.data); continue; }
            m.mk&=0x7fffffffu;
            m.viewlen=m.len-bytes; m.len=bytes;
        } else if (m.len>AL_FRAME) { free(m.data); continue; }
        if (o->kind==AL_COMM_C && h[0]==F_ACCEPT) {
            o->state=0;
            if (o->async_connect) {
                // A waitable port receives LPC_CONNECTION_REPLY through its
                // normal queue. Do not consume the reply in OP_CONNECT.
                m.ftype=F_MSG;
                m.mk=MK_CONNECTION_REPLY;
                o->async_connect=0;
            }
        }
        else if (o->kind==AL_COMM_C && h[0]==F_REFUSE) o->state=2;
        if (h[0]==F_ACCEPT || h[0]==F_REFUSE || h[0]==F_MSG) { m.from=o->kind==AL_COMM_S?(U)i+1:0; al_push(target,m); }
        else free(m.data);
    }
}
/* Offset of the context attribute inside a message attribute block. */
static U al_context_offset(U alloc) { return 8+((alloc&0x80000000u)?12:0)+((alloc&0x40000000u)?16:0); }
/* Copy a queued message into the guest receive buffer. Returns a status; the message stays queued
 * while the status says the buffer is too small. */
static U al_write(AlObj *o,int oi,AlMsg *m,U recv,U lenp,U rattrs) {
    U need=m->len<24?24:m->len;
    U cap=lenp&&readable(lenp,4)?WORD(lenp):0xffffffffu;
    if (need>cap) { if (lenp&&writable(lenp,4)) WORD(lenp)=need; return 0xc0000023; }
    check(writable(recv,need),"ALPC receive buffer");
    if (m->viewlen) {
        U err=av_receive(al_handle(oi),rattrs,m->data+m->len,m->viewlen);
        if (err) return err;
        fprintf(stderr,"P%u ALPC received view from P%u bytes=%u\n",al_pid(),m->pid,m->viewlen);
    }
    U type=m->ftype==F_CONNECT?10:m->mk;
    if (m->ftype==F_MSG && m->id==0 && m->len>=24 && m->data[4]==6) type=6; /* LPC_PORT_CLOSED */
    U dl=m->len>24?m->len-24:0;
    B *d=m->data;
    memset(PTR(recv),0,24);
    if (m->len>24) memcpy(PTR(recv+24),d+24,m->len-24);
    PTR(recv)[0]=dl&255; PTR(recv)[1]=dl>>8; PTR(recv)[2]=(24+dl)&255; PTR(recv)[3]=(24+dl)>>8;
    PTR(recv)[4]=type&255; PTR(recv)[5]=type>>8;
    WORD(recv+8)=m->pid; WORD(recv+12)=m->tid; WORD(recv+16)=m->id; WORD(recv+20)=0;
    if (lenp && writable(lenp,4)) WORD(lenp)=24+dl;
    U context=0;
    AlObj *peer=m->from && m->ftype==F_MSG?&alo[m->from-1]:o;
    if (m->mk==MK_REPLY && m->id)
        for (U i=0;i<32;i++) if (peer->async_calls[i].id==m->id) {
            context=peer->async_calls[i].context;
            peer->async_calls[i].id=0;
            break;
        }
    if (rattrs && readable(rattrs,8) && writable(rattrs,8)) {
        U alloc=WORD(rattrs),off=al_context_offset(alloc);
        if (alloc&0x20000000u) {
            check(writable(rattrs+off,20),"ALPC context attribute");
            AlObj *c=m->from&&m->ftype!=F_CONNECT&&alo[m->from-1].kind?&alo[m->from-1]:NULL;
            WORD(rattrs+off)=c?c->context:0; WORD(rattrs+off+4)=context; WORD(rattrs+off+8)=++o->seq; WORD(rattrs+off+12)=m->id; WORD(rattrs+off+16)=0;
            WORD(rattrs+4)=0x20000000u;
        } else WORD(rattrs+4)=0;
        if (m->viewlen) WORD(rattrs+4)|=0x40000000u;
    }
    (void)oi;
    return 0;
}
static void al_remove(AlObj *o,U k) {
    U at=(o->qh+k)%AL_QMAX;
    free(o->q[at].data); o->q[at].data=NULL; /* the socket of a connection request moved to pend */
    for (U j=k;j+1<o->qn;j++) o->q[(o->qh+j)%AL_QMAX]=o->q[(o->qh+j+1)%AL_QMAX];
    o->qn--;
}
/* One attempt at the receive part of a wait. 1 when finished (status in *st). */
static int al_try(U t,U *st) {
    AlObj *o=&alo[alw[t].obj];
    int oi=alw[t].obj;
    if (alw[t].op==OP_CONNECT) {
        if (o->state==1) {
            /* the answer sits in the queue as F_ACCEPT / F_REFUSE */
        }
        for (U k=0;k<o->qn;k++) {
            AlMsg *m=&o->q[(o->qh+k)%AL_QMAX];
            if (m->ftype!=F_ACCEPT && m->ftype!=F_REFUSE) continue;
            if (m->ftype==F_REFUSE) { *st=0xc0000041; al_free(oi); return 1; } /* STATUS_PORT_CONNECTION_REFUSED */
            U recv=alw[t].recv; m->mk=MK_REPLY;
            if (recv) { U s=al_write(o,oi,m,recv,alw[t].lenp,alw[t].rattrs); if (s && s!=0xc0000023) { *st=s; return 1; } }
            al_remove(o,k);
            check(writable(alw[t].out,4),"ALPC connect handle");
            WORD(alw[t].out)=al_handle(oi); o->state=0;
            fprintf(stderr,"ALPC connected %s\n",o->name);
            *st=0; return 1;
        }
        if (o->fd<0) { *st=0xc0000037; al_free(oi); return 1; }
    } else {
        for (U k=0;k<o->qn;k++) {
            AlMsg *m=&o->q[(o->qh+k)%AL_QMAX];
            if (m->ftype==F_ACCEPT || m->ftype==F_REFUSE) continue;
            if (alw[t].op!=OP_REPLY && synchronous_reply(oi,m)) continue;
            if (alw[t].op==OP_REPLY && (m->mk!=MK_REPLY || m->id!=alw[t].id)) continue;
            U s=al_write(o,oi,m,alw[t].recv,alw[t].lenp,alw[t].rattrs);
            if (s) { *st=s; return 1; }
            if (m->ftype==F_CONNECT) {
                int slot=-1;
                for (int p=0;p<8;p++) if (!o->pend[p].id) { slot=p; break; }
                if (slot<0) { al_drop(m); al_remove(o,k); continue; }
                o->pend[slot]=(AlPend){m->id,m->pid,m->tid,m->fd}; m->fd=-1;
                fprintf(stderr,"ALPC connection request %u from P%u on %s\n",m->id,m->pid,o->name);
            } else if (m->mk==MK_REQUEST && (m->from || o->kind==AL_COMM_C)) {
                for (int p=0;p<AL_OWED;p++) if (!owed[p].id) { owed[p]=(typeof(owed[0])){m->id,m->from?m->from:(U)oi+1,m->pid,m->tid,m->identification}; break; }
            }
            fprintf(stderr,"ALPC receive on %s: type %u id %u len %u from P%u\n",o->name,m->ftype==F_CONNECT?10:m->mk,m->id,m->len,m->pid);
            al_remove(o,k);
            if (o->dispatcher) session->sy[o->dispatcher-1].count=o->qn!=0;
            *st=0; return 1;
        }
        if (alw[t].op==OP_REPLY && o->fd<0) { *st=0xc0000037; return 1; }
    }
    if (alw[t].timed && mono_ns()>=alw[t].deadline) { *st=0x102; if (alw[t].op==OP_CONNECT) al_free(oi); return 1; }
    return 0;
}
static SyObject *al_wait_object(U h) {
    AlObj *o=al_get(h,NULL);
    if (!o || !o->kind) return NULL;
    if (!o->dispatcher) {
        U obj;
        if (sy_object("",SY_NOTIFY,1,0,&obj)) return NULL;
        o->dispatcher=obj+1;
    }
    SyObject *event=session->sy+o->dispatcher-1;
    event->count=o->qn!=0;
    return event;
}
// Wake on incoming port traffic instead of sleeping a full quantum for
// each leg of an RPC. Keep the 5 ms ceiling for timers and shared events.
static void alpc_idle(void) {
    struct pollfd fds[AL_MAX];
    U n=0;
    for (U i=0;i<AL_MAX;i++) {
        AlObj *o=&alo[i];
        if (!o->kind || o->fd<0) continue;
        U target=o->kind==AL_COMM_S?o->parent:i;
        if (alo[target].qn<AL_QMAX) fds[n++]=(struct pollfd){o->fd,POLLIN,0};
    }
    poll(fds,n,5);
}
static void alpc_poll(void) {
    if (!al_active) return;
    for (int i=0;i<AL_MAX;i++) if (alo[i].kind && alo[i].fd>=0) al_read(i);
    for (int i=0;i<AL_MAX;i++) if (alo[i].kind && alo[i].dispatcher)
        session->sy[alo[i].dispatcher-1].count=alo[i].qn!=0;
    for (U t=0;t<nth;t++) {
        if (threads[t].state!=AL_WAIT) continue;
        U st;
        if (al_try(t,&st)) { threads[t].state=RUNNING; threads[t].cpu.r[0]=st; }
    }
}
static int al_timeout(U t,U ptr) {
    alw[t].timed=0;
    if (!ptr) return 1;
    check(readable(ptr,8),"ALPC timeout");
    int64_t due; memcpy(&due,PTR(ptr),8);
    if (!due) { alw[t].timed=1; alw[t].deadline=0; return 1; }
    uint64_t ns=due<0?(uint64_t)-due*100:((uint64_t)due>system_time()?((uint64_t)due-system_time())*100:0);
    alw[t].timed=1; alw[t].deadline=mono_ns()+ns;
    return 1;
}
static char package_dir[256];
static void resolve_package_rpc(char *path) {
    /* COM publishes a callback port in the caller's app container.
       The activation service reconnects using its fully qualified name. */
    size_t n=strlen(package_dir);
    if (n && !strncasecmp(path,"\\RPC Control\\OLE",16) && n+strlen(path)<512) {
        memmove(path+n,path,strlen(path)+1);
        memcpy(path,package_dir,n);
    }
    if (strcasestr(path,"\\RPC Control\\OLE")) return;
    if (n && !strncasecmp(path,package_dir,n) && !strncasecmp(path+n,"\\RPC Control\\",13))
        memmove(path,path+n,strlen(path+n)+1);
}
static int al_claims(const char *p) {
    static const char root[]="\\Sessions\\0\\AppContainerNamedObjects\\";
    if (!strncasecmp(p,root,sizeof root-1) && strcasestr(p,"\\RPC Control\\OLE")) return 1;
    return (strstr(p,"\\[CoreUI]-PID(") && !strncasecmp(p,"\\Sessions\\0\\AppContainerNamedObjects\\",sizeof("\\Sessions\\0\\AppContainerNamedObjects\\")-1)) || !strncasecmp(p,"\\BaseNamedObjects\\[CoreUI]-PID(",sizeof("\\BaseNamedObjects\\[CoreUI]-PID(")-1) ||
           !strcasecmp(p,"\\BaseNamedObjects\\CoreUIRegistrar") ||
           !strcasecmp(p,"\\BaseNamedObjects\\FontCachePort") ||
           strstr(p,"CompositorAlpcPort") != NULL ||
           !strcasecmp(p,"\\MmcssApiPort") || !strncasecmp(p,"\\RPC Control\\",13) || !strncasecmp(p,"\\Security\\",10);
}
static void al_wait_start(U *a) {
    if (al_try(current,&a[0])) return;
    threads[current].state=AL_WAIT;
    a[0]=0;
}
static int alpc_close(U h,U *a) {
    int i; if (!al_get(h,&i)) return 0;
    if (alo[i].handle_flags[1]) { a[0]=0xc0000235; return 1; }
    al_free(i); a[0]=0; return 1;
}
static int alpc_call(const char *n,U *a) {
    if (!wininit) return 0;
    if (!strcmp(n,"NtClose")) return alpc_close(a[0],a);
    AlObj *obj=al_get(a[0],NULL);
    if (obj && handle_flags_call(n,a,obj->handle_flags)) return 1;
    if (strncmp(n,"NtAlpc",6)) return 0;
    U sp=a[13];
    char path[512];
    if (!strcmp(n,"NtAlpcCreateSecurityContext") || !strcmp(n,"NtAlpcDeleteSecurityContext")) {
        AlObj *o=al_get(a[0],NULL);
        if (!o) return 0;
        if (a[1] || o->kind!=AL_COMM_C) { a[0]=0xc000000d; return 1; }
        if (!strcmp(n,"NtAlpcDeleteSecurityContext")) {
            for (U j=0;j<64;j++) if (a[2] && a[2]==o->identities[j]) {
                o->identities[j]=o->context_level[j]=0; a[0]=0; return 1;
            }
            a[0]=0xc0000008; return 1;
        }
        if (!writable(a[2],12)) { a[0]=0xc0000005; return 1; }
        U qos=WORD(a[2]+4);
        if (!readable(qos,12)) { a[0]=0xc0000005; return 1; }
        if (generic_pid==MOBILEUI_PID) fprintf(stderr,"UI ALPC QoS %s flags=%x len=%u level=%u tracking=%u effective=%u identity=%u\n",o->name,WORD(a[2]),WORD(qos),WORD(qos+4),*PTR(qos+8),*PTR(qos+9),impersonating[current]);
        U flags=WORD(a[2]),level=WORD(qos+4),tracking=*PTR(qos+8),effective=*PTR(qos+9);
        if ((flags && flags!=0x20000) || WORD(qos)!=12 || level>3 || tracking>1 || effective>1) {
            a[0]=0xc000000d; return 1;
        }
        static U serial;
        for (U j=0;j<64;j++) if (!o->identities[j]) {
            WORD(a[2]+8)=o->identities[j]=0x16000+4*++serial;
            o->context_level[j]=(o->default_identity || level==1)?0x40000000u:(level>=2?0x20000000u:0);
            fprintf(stderr,"P%u ALPC %s context on %s\n",al_pid(),o->context_level[j]==0x20000000u?"impersonation":"identification",o->name);
            a[0]=0; return 1;
        }
        a[0]=0xc000009a; return 1;
    }
    if (!strcmp(n,"NtAlpcCreatePortSection") || !strcmp(n,"NtAlpcCreateSectionView") ||
        !strcmp(n,"NtAlpcDeletePortSection") || !strcmp(n,"NtAlpcDeleteSectionView")) {
        if (!al_get(a[0],NULL)) return 0;
        U status=av_op(n,a);
        fprintf(stderr,"P%u ALPC %s port=%x status=%08x\n",al_pid(),n,a[0],status);
        a[0]=status; return 1;
    }
    // RPC allocates small emergency message buffers per communication port.
    // Port destruction also retires every reserve in its slot.
    if (!strcmp(n,"NtAlpcCreateResourceReserve") || !strcmp(n,"NtAlpcDeleteResourceReserve")) {
        static U next_reserve;
        AlObj *o=al_get(a[0],NULL);
        if (!o) return 0;
        if (a[1]) { a[0]=0xc000000d; return 1; }
        if (!strcmp(n,"NtAlpcDeleteResourceReserve")) {
            for (U j=0;a[2] && j<8;j++) if (o->reserve[j].id==a[2]) {
                o->reserve[j].id=0; a[0]=0; return 1;
            }
            a[0]=0xc0000008; return 1;
        }
        if (!a[2] || a[2]>sizeof o->reserve[0].payload) { a[0]=0xc000000d; return 1; }
        if (!writable(a[3],4)) { a[0]=0xc0000005; return 1; }
        for (U j=0;j<8;j++) if (!o->reserve[j].id) {
            memset(o->reserve[j].payload,0,a[2]);
            WORD(a[3])=o->reserve[j].id=++next_reserve;
            a[0]=0; return 1;
        }
        a[0]=0xc000009a; return 1;
    }
    if (!strcmp(n,"NtAlpcOpenSenderProcess") && generic && (session->launch_ui || generic_pid==52 || generic_pid==60) && !a[3]) {
        int port;
        if (!al_get(a[1],&port) || !readable(a[2],24) || !readable(sp,4) || !writable(a[0],4)) return 0;
        U id=WORD(a[2]+16),pid=WORD(a[2]+8),tid=WORD(a[2]+12);
        // Only resolve an outstanding request received on this port from a known guest process.
        for (U j=0;id && j<AL_OWED;j++) {
            U k=owed[j].obj-1;
            if (owed[j].id!=id || owed[j].pid!=pid || owed[j].tid!=tid || k>=AL_MAX ||
                alo[k].kind!=AL_COMM_S || (k!=(U)port && alo[k].parent!=(U)port)) continue;
            if (((generic_pid==60 || session->launch_ui) && (known_service_pid(pid) || pid==MOBILEUI_PID || known_app_pid(pid))) || pid==44 || pid==52 || pid==60) {
                WORD(a[0])=known_app_pid(pid)?(APP_HANDLE_BASE+(pid-APP_PID_BASE)):(0x7f00+pid);
                a[0]=0; return 1;
            }
            for (U i=0;i<NCHILDREN;i++) if (children[i].pid==pid && children[i].host) {
                U h=new_ref(i,WORD(sp),0);
                if (h) WORD(a[0])=h;
                fprintf(stderr,"SCM opened sender %u handle %x\n",pid,h);
                a[0]=h?0:0xc000009a; return 1;
            }
        }
        return 0;
    }
    if (!strcmp(n,"NtAlpcCreatePort")) {
        if (!readable(a[1],24) || !guest_name(WORD(a[1]+8),path)) return 0;
        resolve_package_rpc(path);
        if (!al_claims(path)) return 0;
        check(writable(a[0],4) && readable(a[2],44),"ALPC port attributes");
        int i=al_new();
        if (i<0) { a[0]=0xc000009a; return 1; }
        struct sockaddr_un sa; socklen_t len;
        al_address(&sa,&len,path);
        int fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
        if (fd<0 || bind(fd,(struct sockaddr *)&sa,len) || listen(fd,16)) {
            a[0]=errno==EADDRINUSE?0xc0000035:0xc0000001; if (fd>=0) close(fd); return 1;
        }
        AlObj *o=&alo[i];
        o->kind=AL_SERVER; o->fd=fd; o->max=WORD(a[2]+16); o->port_flags=WORD(a[2]);
        snprintf(o->name,sizeof o->name,"%s",path);
        WORD(a[0])=al_handle(i); al_active++;
        if (generic_pid>=68 && !strcasecmp(path,"\\RPC Control\\actkernel")) boot_observe(BOOT_ACT);
        if (generic_pid>=68 && !strcasecmp(path,"\\RPC Control\\epmapper")) boot_observe(BOOT_EPM);
        if (generic_pid==MOBILEUI_PID && *package_dir && !strncasecmp(path,"\\RPC Control\\LRPC-",18)) {
            U idx=__atomic_load_n(&session->shell_rpc_count,__ATOMIC_RELAXED);
            if (idx<16 && strlen(package_dir)+strlen(path)<512) {
                struct ShellRpc *r=&session->shell_rpc[idx];
                strcpy(r->path,package_dir);
                strcat(r->path,path);
                strcpy(r->target,path);
                __atomic_store_n(&session->shell_rpc_count,idx+1,__ATOMIC_RELEASE);
            }
        }
        fprintf(stderr,"ALPC server port %s max=%x -> %x\n",path,o->max,al_handle(i));
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtAlpcConnectPortEx") || !strcmp(n,"NtAlpcConnectPort")) {
        int ex=n[17]=='E';
        if (ex ? !(readable(a[1],24) && guest_name(WORD(a[1]+8),path)) : !guest_name(a[1],path)) return 0;
        if (!strcasecmp(path,"\\PowerPort") && writable(a[0],4)) {
            // Passive guest power notification channel. No suspend events on this host.
            int i=al_new(),fd[2];
            if (i<0 || socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK|SOCK_CLOEXEC,0,fd)) {
                a[0]=0xc000009a; return 1;
            }
            AlObj *o=alo+i;
            o->kind=AL_COMM_C; o->fd=fd[0]; o->passive_peer=fd[1]+1;
            strcpy(o->name,"\\PowerPort"); al_active++;
            WORD(a[0])=al_handle(i); a[0]=0; return 1;
        }
        /* The endpoint mapper returns the shell's qualified LRPC name.
           Resolve only aliases published by MobileUI in this boot. */
        for (U j=0;j<__atomic_load_n(&session->shell_rpc_count,__ATOMIC_ACQUIRE);j++) {
            if (!strcasecmp(path,session->shell_rpc[j].path)) {
                strcpy(path,session->shell_rpc[j].target);
                fprintf(stderr,"P%u resolved shell endpoint %s\n",generic_pid,path);
                break;
            }
        }
        resolve_package_rpc(path);
        if (!al_claims(path)) return 0;
        check(readable(sp,28) && writable(a[0],4),"ALPC connect arguments");
        U cmsg=WORD(sp+8),blen=WORD(sp+12),out=WORD(sp+16),in=WORD(sp+20),timeout=WORD(sp+24);
        (void)out;
        struct sockaddr_un sa; socklen_t len;
        int fd=-1;
        for (int attempt=0;attempt<2;attempt++) {
            al_address(&sa,&len,path);
            fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
            if (fd<0 || !connect(fd,(struct sockaddr *)&sa,len)) break;
            int err=errno;
            close(fd); fd=-1;
            /* A system COM server publishes its endpoint outside the local
               package directory. Only retry absent names in our own scope. */
            size_t prefix=strlen(package_dir);
            if (attempt || (err!=ECONNREFUSED && err!=ENOENT) || !prefix ||
                strncasecmp(path,package_dir,prefix) ||
                strncasecmp(path+prefix,"\\RPC Control\\OLE",16)) break;
            memmove(path,path+prefix,strlen(path+prefix)+1);
        }
        if (fd<0) { a[0]=0xc0000034; return 1; }
        int i=al_new();
        if (i<0) { close(fd); a[0]=0xc000009a; return 1; }
        AlObj *o=&alo[i];
        // NtAlpcConnectPort supplies a default QoS separate from any
        // explicit per-message context. Keep identification-only ports
        // restricted even after the client releases a context handle.
        if (!ex && readable(a[3],16) && WORD(a[3]+4)==12 && WORD(a[3]+8)==1)
            o->default_identity=0x40000000u;
        const char *leaf=strrchr(path,'\\');
        if (ex && known_app_pid(al_pid()) && leaf && !strcasecmp(leaf+1,"CompositorAlpcPort"))
            o->default_identity=0x40000000u; /* query only */
        o->kind=AL_COMM_C; o->fd=fd; o->state=1; snprintf(o->name,sizeof o->name,"%s",path);
        if (a[3] && readable(a[3],4)) o->port_flags=WORD(a[3]);
        al_active++;
        B hdr[24]={0};
        const B *msg=hdr; U mlen=24;
        if (cmsg) {
            check(readable(cmsg,24),"ALPC connection message");
            U dl=u16(PTR(cmsg));
            check(24+dl<=AL_FRAME && readable(cmsg,24+dl),"ALPC connection data");
            msg=PTR(cmsg); mlen=24+dl;
        }
        al_ids++;
        if (!al_frame(fd,F_CONNECT,al_ids,MK_REQUEST,msg,mlen)) { al_free(i); a[0]=0xc000020c; return 1; }
        if (!(WORD(sp)&0x20000u) && (o->port_flags&0x40000u)) {
            o->async_connect=1;
            WORD(a[0])=al_handle(i);
            fprintf(stderr,"P%u async connect %x flags=%x port=%x %s\n",generic_pid,al_handle(i),WORD(sp),o->port_flags,path);
            a[0]=0;
            return 1;
        }
        alw[current]=(typeof(alw[0])){OP_CONNECT,(U)i,0,cmsg,cmsg?blen:0,in,a[0],0,0};
        al_timeout(current,timeout);
        fprintf(stderr,"ALPC connecting to %s\n",path);
        al_wait_start(a);
        return 1;
    }
    if (!strcmp(n,"NtAlpcAcceptConnectPort")) {
        int pi; AlObj *srv=al_get(a[1],&pi);
        if (!srv || srv->kind!=AL_SERVER) return 0;
        check(readable(sp,20) && writable(a[0],4),"ALPC accept arguments");
        U ctx=WORD(sp+4),req=WORD(sp+8),accept=WORD(sp+16)&255;
        check(readable(req,24),"ALPC connection request");
        U id=WORD(req+16);
        int slot=-1;
        for (int p=0;p<8;p++) if (srv->pend[p].id==id) slot=p;
        if (slot<0) { a[0]=0xc0000708; return 1; } /* STATUS_INVALID_CID would hide the cause */
        AlPend pd=srv->pend[slot]; srv->pend[slot].id=0;
        U dl=u16(PTR(req)); if (24+dl>AL_FRAME || !readable(req,24+dl)) dl=0;
        if (!accept) {
            al_frame(pd.fd,F_REFUSE,id,MK_REPLY,PTR(req),24+dl); close(pd.fd);
            fprintf(stderr,"ALPC refused connection %u\n",id); a[0]=0; return 1;
        }
        int i=al_new();
        if (i<0) { close(pd.fd); a[0]=0xc000009a; return 1; }
        AlObj *o=&alo[i];
        /* RM820 MobileUI reads the first ALPC context word as the
           accepted port handle when querying its composition client. */
        const char *leaf=strrchr(srv->name,'\\');
        if (!ctx && al_pid()==MOBILEUI_PID && leaf && !strcasecmp(leaf+1,"CompositorAlpcPort"))
            ctx=al_handle(i);
        o->kind=AL_COMM_S; o->fd=pd.fd; o->port_flags=srv->port_flags; o->context=ctx; o->parent=pi; o->max=srv->max;
        snprintf(o->name,sizeof o->name,"%s",srv->name);
        al_frame(pd.fd,F_ACCEPT,id,MK_REPLY,PTR(req),24+dl);
        fcntl(pd.fd,F_SETFL,fcntl(pd.fd,F_GETFL)|O_NONBLOCK);
        WORD(a[0])=al_handle(i); al_active++;
        fprintf(stderr,"ALPC accepted connection %u from P%u -> %x context %x\n",id,pd.pid,al_handle(i),ctx);
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtAlpcSendWaitReceivePort")) {
        int oi; AlObj *o=al_get(a[0],&oi);
        if (!o) return 0;
        check(readable(sp,16),"ALPC send arguments");
        U flags=a[1],send=a[2],recv=WORD(sp),lenp=WORD(sp+4),rattrs=WORD(sp+8),timeout=WORD(sp+12);
        U id=0;
        if (send) {
            check(readable(send,24),"ALPC send header");
            U dl=u16(PTR(send)),type=u16(PTR(send+4))&255;
            check(24+dl<=AL_FRAME && readable(send,24+dl),"ALPC send data");
            U base=0,vlen=0,identification=o->default_identity,eff_pid=0;
            if (a[3]) {
                U valid=readable(a[3],8)?WORD(a[3]+4):0; /* ValidAttributes: what this send carries */
                if (valid) fprintf(stderr,"ALPC send attributes allocated %x valid %x\n",WORD(a[3]),valid);
                if (valid&0x80000000u) {
                    if (!(WORD(a[3])&0x80000000u) || !readable(a[3],20)) { a[0]=0xc000000d; return 1; }
                    identification=0;
                    U h=WORD(a[3]+16),qos=WORD(a[3]+12);
                    for (U j=0;j<64;j++) if (h && o->identities[j]==h) identification=o->context_level[j];
                    // The guest SCM clients also use the current effective
                    // token sentinel with dynamic tracking on every send.
                    if (!identification && h==~1u && readable(qos,12) && WORD(qos)==12 && WORD(qos+4)<=3) {
                        U level=WORD(qos+4);
                        identification=(o->default_identity || level<=1)?0x40000000u:0x20000000u;
                        if (impersonating[current]) eff_pid=impersonating[current];
                    }
                    if (!identification) { a[0]=0xc0000008; return 1; }
                    fprintf(stderr,"P%u ALPC explicit context on %s\n",al_pid(),o->name);
                }
                if (valid&0x40000000u) {
                    U v=a[3]+av_offset(WORD(a[3]));
                    if (!(WORD(a[3])&valid&0x40000000u) || !readable(v,16)) { a[0]=0xc000000d; return 1; }
                    base=WORD(v+8); vlen=WORD(v+12);
                    U i=(base-AV_BASE)/AV_LIMIT;
                    if (!av_access(base,vlen) || av[i].port!=a[0] || av[i].received) { a[0]=0xc000000d; return 1; }
                }
            }
            int reply=(flags&1) || type==2 || WORD(send+16),target=oi; /* a non-zero MessageId answers a request */
            if (reply) {
                id=WORD(send+16);
                int k=-1;
                for (int p=0;p<AL_OWED;p++) if (owed[p].id==id && (!WORD(send+8) || owed[p].pid==WORD(send+8))) k=p;
                if (k<0) { a[0]=0xc0000130; fprintf(stderr,"ALPC reply %u: no such request\n",id); return 1; }
                target=owed[k].obj-1; owed[k].id=0;
            } else if (o->kind==AL_SERVER) { a[0]=0xc000000d; return 1; }
            else id=++al_ids;
            AlObj *c=&alo[target];
            // An asynchronous RPC carries a local MessageContext. The peer
            // receives a request, and its reply restores the caller's context.
            U context=0,slot=0;
            if (!reply && !recv && o->kind!=AL_SERVER && (o->comp || (o->port_flags&0x40000u)) && a[3] &&
                readable(a[3],8) && (WORD(a[3]+4)&WORD(a[3])&0x20000000u)) {
                U off=al_context_offset(WORD(a[3]));
                if (!readable(a[3],off+20)) { a[0]=0xc0000005; return 1; }
                context=WORD(a[3]+off+4);
                while (slot<32 && o->async_calls[slot].id) slot++;
                if (context && slot==32) { a[0]=0xc000009a; return 1; }
            }
            int waitable_request=!reply && o->kind!=AL_SERVER && (o->port_flags&0x40000u) &&
                a[3] && readable(a[3],8) && (WORD(a[3]+4)&0x20000000u);
            U mk=reply?MK_REPLY:((flags&0x20000)||context||waitable_request)?MK_REQUEST:MK_DATAGRAM;
            // The guest power manager publishes its current settings. There is
            // no emulated hardware consumer or host power-policy side effect.
            if (c->passive_peer && !recv && mk==MK_DATAGRAM) { a[0]=0; return 1; }
            if (c->fd<0 || !al_send_view(c->fd,F_MSG,id,mk|identification,PTR(send),24+dl,base,vlen,eff_pid)) { a[0]=0xc0000037; return 1; }
            if (waitable_request) {
                if (writable(send+16,4)) WORD(send+16)=id;
                U off=al_context_offset(WORD(a[3]));
                if (writable(a[3]+off,20)) WORD(a[3]+off+12)=id;
            }
            if (context) o->async_calls[slot]=(typeof(o->async_calls[0])){id,context};
            fprintf(stderr,"ALPC send on %s: %s id %u len %u\n",c->name,reply?"reply":mk==MK_REQUEST?"request":"datagram",id,24+dl);
            if (session->launch_ui && !reply && !strcasecmp(c->name,"\\BaseNamedObjects\\CoreUIRegistrar") && dl>=16) {
                const uint8_t *p=PTR(send+24); char sbuf[160]; U sn=0;
                for (U off=0; off+1<dl && sn+1<sizeof sbuf; off+=2) {
                    uint16_t ch=p[off]|((uint16_t)p[off+1]<<8);
                    if (ch>=0x20 && ch<0x7f) sbuf[sn++]=(char)ch;
                    else if (sn>=6) { sbuf[sn]=0; fprintf(stderr,"CoreUIRegistrar P%u id=%u str=\"%s\"\n",generic_pid,id,sbuf); sn=0; }
                    else sn=0;
                }
                if (sn>=6) { sbuf[sn]=0; fprintf(stderr,"CoreUIRegistrar P%u id=%u str=\"%s\"\n",generic_pid,id,sbuf); }
            }
            if (getenv("WP8_STATUS") && generic_pid>=68 && !strcasecmp(c->name,"\\RPC Control\\ntsvcs") &&
                dl==112 && u32(PTR(send+44))==7) {
                /* ARM NDR SetServiceStatus, context UUID followed by SERVICE_STATUS. */
                U info=send+24+17*4;
                fprintf(stderr,"SCM status P%u instance %08x%08x%08x%08x type %x state %u win32 %u service %u\n",
                    generic_pid,u32(PTR(info)),u32(PTR(info+4)),u32(PTR(info+8)),u32(PTR(info+12)),
                    u32(PTR(info+16)),u32(PTR(info+20)),u32(PTR(info+28)),u32(PTR(info+32)));
            }
            if (getenv("WP8_ALPCDUMP")) { fprintf(stderr,"  msg:"); for (U q=0;q<24+dl && q<192;q++) fprintf(stderr,"%s%02x",q%16?"":"\n   ",PTR(send)[q]); fprintf(stderr,"\n"); }
        }
        if (!recv) { a[0]=0; return 1; }
        int wait_obj=o->kind==AL_COMM_S?(int)o->parent:oi;
        alw[current]=(typeof(alw[0])){(send&&(flags&0x20000))?OP_REPLY:OP_RECV,(U)wait_obj,id,recv,lenp,rattrs,0,0,0};
        al_timeout(current,timeout);
        if (!(send&&(flags&0x20000)) && ((alo[wait_obj].port_flags&0x41000u)==0x40000u || (alw[current].timed && !alw[current].deadline))) {
            alpc_poll();
            U st;
            a[0]=al_try(current,&st)?st:((alo[wait_obj].port_flags&0x41000u)==0x40000u?0xc0000001u:0x102u);
            return 1;
        }
        al_wait_start(a);
        return 1;
    }
    if (!strcmp(n,"NtAlpcSetInformation")) {
        AlObj *o=al_get(a[0],NULL);
        if (!o) return 0;
        if (a[1]==2) {
            check(a[3]==8 && readable(a[2],8),"ALPC completion association");
            o->key=WORD(a[2]); o->comp=WORD(a[2]+4);
            fprintf(stderr,"ALPC %s key=%x completion=%x\n",o->name,o->key,o->comp);
        } else fprintf(stderr,"ALPC set information class %u ignored\n",a[1]);
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtAlpcQueryInformation")) {
        AlObj *o=al_get(a[0],NULL);
        if (!o) return 0;
        U len=a[3];
        check(!len || writable(a[2],len),"ALPC information buffer");
        if (len) memset(PTR(a[2]),0,len);
        if (a[1]==0 && len>=12) { WORD(a[2])=0; WORD(a[2]+4)=o->seq+1; WORD(a[2]+8)=o->context; }
        if (readable(sp,4) && WORD(sp)) { check(writable(WORD(sp),4),"ALPC information length"); WORD(WORD(sp))=a[1]==0?12:len; }
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtAlpcQueryInformationMessage")) {
        if (!al_get(a[0],NULL)) return 0;
        check(readable(sp,8),"ALPC message information arguments");
        U len=WORD(sp),ret=WORD(sp+4);
        if (a[2]==1) { /* token modified id: non-zero per-sender LUID so combase cache never hits empty {0,0} */
            check(len>=8 && writable(a[3],8),"ALPC token modified id");
            U sender=(a[1] && readable(a[1],12) && WORD(a[1]+8))?WORD(a[1]+8):1;
            WORD(a[3])=sender; WORD(a[3]+4)=1;
            if (ret) { check(writable(ret,4),"ALPC return length"); WORD(ret)=8; }
            a[0]=0; return 1;
        }
        fprintf(stderr,"ALPC message information class %u not supported\n",a[2]);
        return 0;
    }
    if (!strcmp(n,"NtAlpcImpersonateClientOfPort")) {
        if (!al_get(a[0],NULL)) return 0;
        if (!readable(a[1],24)) { a[0]=0xc0000005; return 1; }
        U id=WORD(a[1]+16),pid=WORD(a[1]+8),tid=WORD(a[1]+12);
        for (U j=0;j<AL_OWED;j++) if (id && owed[j].id==id && owed[j].pid==pid && owed[j].tid==tid &&
                owed[j].identification) {
            U port=owed[j].obj-1;
            if (port>=AL_MAX || alo[port].kind!=AL_COMM_S ||
                (al_handle(port)!=a[0] && al_handle(alo[port].parent)!=a[0])) {
                a[0]=0xc0000008; return 1;
            }
            if (owed[j].identification==0x20000000u) {
                identifying[current]=0;
                impersonating[current]=pid;
                a[0]=0; return 1;
            }
            // Only attach a query identity. Neither call form can
            // raise the negotiated impersonation level.
            if (a[2]<=1 && owed[j].identification==0x40000000u && (pid==44 || pid==60 || pid==MOBILEUI_PID || known_app_pid(pid) || (known_service_pid(pid) && session->primary[(pid-SVCHOST_PID)/8].type))) {
                identifying[current]=pid;
                epm_sender[current]=session->launch_ui && generic_pid==session->rpc_host &&
                    !strcasecmp(alo[port].name,"\\RPC Control\\epmapper") && (known_service_pid(pid) || pid==MOBILEUI_PID || known_app_pid(pid))
                    ?pid:0;
                impersonating[current]=0;
                fprintf(stderr,"P%u ALPC identified P%u on %s\n",al_pid(),pid,alo[port].name);
                a[0]=0; return 1;
            }
            a[0]=0xc00000a5; return 1;
        }
        identifying[current]=0;
        impersonating[current]=al_pid(); /* legacy local service context */
        a[0]=0; return 1;
    }
    if (!strcmp(n,"NtAlpcDisconnectPort")) {
        int i; if (!al_get(a[0],&i)) return 0;
        // Disconnect the transport. BasicInformation remains queryable until NtClose.
        AlObj *o=alo+i;
        if (o->kind==AL_COMM_C) {
            if (o->fd>=0) close(o->fd);
            o->fd=-1;
        } else al_free(i);
        a[0]=0; return 1;
    }
    return 0;
}
