/* CSRSS ApiPort for several clients. CSRSS keeps one API listener thread; this pump feeds it one
 * message at a time. WinInit uses the status socket it was created with. Later clients (the service
 * processes) connect to an abstract socket named by the boot ID and pass their port section along,
 * which CSRSS maps at its own address (kernelbase gets the difference as the remote view base). */
#include <poll.h>
#include <sys/un.h>
#include <errno.h>
#define CSR_CLIENTS 32
typedef struct { int fd; U pid,context,view; } CsrClient;
static U request_sender[3]; // client pid, tid and message id
static struct { U pid,tid,access; uint64_t opened; } sender_threads[64];
#define SENDER_THREAD_BASE 0x15000u
static CsrClient csr_clients[CSR_CLIENTS], *api_pending;
static int csr_listen=-1, api_reply_fd=-1, csr_fd=-1; /* csr_fd: client side */

static socklen_t csr_name(struct sockaddr_un *a) {
    memset(a,0,sizeof *a);
    a->sun_family=AF_UNIX;
    int n=snprintf(a->sun_path+1,sizeof a->sun_path-1,"wp8csr-");
    for (int j=0;j<16;j++) n+=snprintf(a->sun_path+1+n,sizeof a->sun_path-1-n,"%02x",session->boot_id[j]);
    return offsetof(struct sockaddr_un,sun_path)+1+n;
}
static void csr_listen_open(void) {
    struct sockaddr_un a;
    socklen_t len=csr_name(&a);
    csr_listen=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
    check(csr_listen>=0 && !bind(csr_listen,(struct sockaddr *)&a,len) && !listen(csr_listen,CSR_CLIENTS),"CSR listener");
}
static void csr_connect(const U *msg,U len,int section_fd) {
    struct sockaddr_un a;
    socklen_t alen=csr_name(&a);
    csr_fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
    check(csr_fd>=0,"CSR socket");
    for (int t=0;connect(csr_fd,(struct sockaddr *)&a,alen);t++) {
        check(t<500,"CSRSS not listening");
        usleep(10000);
    }
    struct iovec io={(void *)msg,len};
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c={0};
    struct msghdr m={.msg_iov=&io,.msg_iovlen=1,.msg_control=c.b,.msg_controllen=sizeof c.b};
    struct cmsghdr *h=CMSG_FIRSTHDR(&m);
    h->cmsg_level=SOL_SOCKET; h->cmsg_type=SCM_RIGHTS; h->cmsg_len=CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h),&section_fd,sizeof(int));
    check(sendmsg(csr_fd,&m,MSG_NOSIGNAL)==(ssize_t)len,"CSR connect send");
}
static Thread *api_listener(U *index) {
    for (U j=1;j<nth;j++) if (threads[j].state==WAIT_ALPC && threads[j].wait==0x300) { *index=j; return threads+j; }
    fprintf(stderr,"no API listener for request\n");
    exit(5);
}
/* Deliver a connection request (view!=0) or an LPC request to the listener thread. */
static void api_deliver(CsrClient *c,const U *packet,int got,int connect_request) {
    U j;
    Thread *t=api_listener(&j);
    check((U)got<=t->capacity && writable(t->output,got),"API request buffer");
    memcpy(PTR(t->output),packet,got);
    if (t->count) WORD(t->count)=got;
    if (t->attrs) {
        U at=t->attrs,alloc=WORD(at),off=8;
        check(writable(at,40) && !(alloc&~0x60000000u),"API request attributes");
        if (connect_request) {
            check(alloc&0x40000000,"API view attribute");
            WORD(at+4)=0x40000000;
            WORD(at+8)=WORD(at+12)=0;
            WORD(at+16)=c->view; WORD(at+20)=PORT_SIZE;
        } else {
            if (alloc&0x40000000) off+=16; // view attribute slot, nothing valid
            if (alloc&0x20000000) {
                WORD(at+4)=0x20000000;
                WORD(at+off)=c->context; WORD(at+off+4)=0; WORD(at+off+8)=packet[4];
                WORD(at+off+12)=packet[4]; WORD(at+off+16)=0;
            } else WORD(at+4)=0;
        }
    }
    t->state=RUNNING; current=j;
    if (connect_request) api_pending=c;
    else {
        check(got>=24 && packet[2]==c->pid,"CSR request origin");
        memcpy(request_sender,packet+2,sizeof request_sender);
        api_outstanding=1; api_reply_fd=c->fd;
    }
    fprintf(stderr,"API %s %x from %u.%u delivered to T%u (%d bytes)\n",connect_request?"connect":"request",packet[4],packet[2],packet[3],j,got);
}
static void csr_accept(void) {
    int fd=accept4(csr_listen,NULL,NULL,SOCK_CLOEXEC);
    check(fd>=0,"CSR accept");
    U packet[80],k=1;
    struct iovec io={packet,sizeof packet};
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c={0};
    struct msghdr m={.msg_iov=&io,.msg_iovlen=1,.msg_control=c.b,.msg_controllen=sizeof c.b};
    int got=recvmsg(fd,&m,MSG_CMSG_CLOEXEC);
    struct cmsghdr *h=CMSG_FIRSTHDR(&m);
    check(got>=24 && h && h->cmsg_type==SCM_RIGHTS && packet[1]==10,"CSR connect message");
    int section_fd;
    memcpy(&section_fd,CMSG_DATA(h),sizeof section_fd);
    while (k<CSR_CLIENTS && csr_clients[k].pid) k++;
    check(k<CSR_CLIENTS && nregions<256,"CSR client limit");
    U view=PORT_BASE+k*PORT_SIZE;
    check(mmap(PTR(view),PORT_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,section_fd,0)==PTR(view),"client view");
    close(section_fd);
    regions[nregions++]=(Region){view,PORT_SIZE,1};
    csr_clients[k]=(CsrClient){fd,packet[2],0,view};
    api_deliver(csr_clients+k,packet,got,1);
}
/* Named for its first client. Returns after making one guest thread runnable. */
static void await_wininit(void) {
    for (;;) {
        struct pollfd p[CSR_CLIENTS+1];
        U owner[CSR_CLIENTS+1],n=0;
        for (U k=0;k<CSR_CLIENTS;k++) if (csr_clients[k].pid) { p[n]=(struct pollfd){csr_clients[k].fd,POLLIN,0}; owner[n++]=k; }
        if (csr_listen>=0) { p[n]=(struct pollfd){csr_listen,POLLIN,0}; owner[n++]=CSR_CLIENTS; }
        if (poll(p,n,-1)<0) { check(errno==EINTR,"CSR poll"); continue; }
        for (U i=0;i<n;i++) {
            if (!p[i].revents) continue;
            if (owner[i]==CSR_CLIENTS) { csr_accept(); return; }
            CsrClient *c=csr_clients+owner[i];
            U packet[80];
            int got=recv(c->fd,packet,sizeof packet,0);
            if (got>=24 && got<=(int)sizeof packet && got==(int)(packet[0]>>16) && (packet[1]&0xffff)==1) {
                api_deliver(c,packet,got,0);
                return;
            }
            if (!owner[i]) {
                if (got>4) { fprintf(stderr,"unsupported API packet %d\n",got); exit(5); }
                int status;
                check(got>=0 && waitpid(api_pid,&status,0)==api_pid,"wait WinInit");
                if (got==4) fprintf(stderr,"WinInit exit %x\n",packet[0]);
                exit(WIFEXITED(status)?WEXITSTATUS(status):7);
            }
            fprintf(stderr,"API client %u gone (%d)\n",c->pid,got);
            // The next client reuses this slot and virtual address.
            U r=0;
            while (r<nregions && regions[r].base!=c->view) r++;
            check(r<nregions && regions[r].size==PORT_SIZE && regions[r].mapped,"CSR view ownership");
            check(!munmap(PTR(c->view),PORT_SIZE),"CSR unmap");
            regions[r]=regions[--nregions];
            close(c->fd); *c=(CsrClient){0};
        }
    }
}
