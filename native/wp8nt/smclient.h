/* A second SmApiPort client. The boot processes take turns on one inherited socket (the channel);
 * services.exe arrives later and connects to an abstract socket named by the boot ID, which the SMSS
 * host polls together with the channel. One late client, one message at a time. */
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#define SM_LATE_PID 52
static int sm_listen=-1, sm_late_fd=-1, sm_from_late;
static U sm_late_context;
static socklen_t sm_name(struct sockaddr_un *a) {
    memset(a,0,sizeof *a);
    a->sun_family=AF_UNIX;
    int n=snprintf(a->sun_path+1,sizeof a->sun_path-1,"wp8sm-");
    for (int j=0;j<16;j++) n+=snprintf(a->sun_path+1+n,sizeof a->sun_path-1-n,"%02x",session->boot_id[j]);
    return offsetof(struct sockaddr_un,sun_path)+1+n;
}
/* Client side. */
static int sm_connect(void) {
    struct sockaddr_un a;
    socklen_t len=sm_name(&a);
    sm_late_fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
    check(sm_late_fd>=0 && !connect(sm_late_fd,(struct sockaddr *)&a,len),"SM late connect");
    return sm_late_fd;
}
/* Server side: the next message from the channel or the late client. */
static int sm_receive(int channel_fd,void *buffer,size_t size) {
    if (sm_listen<0) {
        struct sockaddr_un a;
        socklen_t len=sm_name(&a);
        sm_listen=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
        check(sm_listen>=0 && !bind(sm_listen,(struct sockaddr *)&a,len) && !listen(sm_listen,1),"SM late listener");
    }
    for (;;) {
        struct pollfd p[2]={{channel_fd,POLLIN,0},{sm_late_fd>=0?sm_late_fd:sm_listen,POLLIN,0}};
        check(poll(p,2,-1)>0,"SM poll");
        if (p[1].revents) {
            if (sm_late_fd<0) { sm_late_fd=accept4(sm_listen,NULL,NULL,SOCK_CLOEXEC); continue; }
            int got=recv(sm_late_fd,buffer,size,0);
            if (got<=0) { close(sm_late_fd); sm_late_fd=-1; continue; }
            sm_from_late=1;
            return got;
        }
        sm_from_late=0;
        return recv(channel_fd,buffer,size,0);
    }
}
