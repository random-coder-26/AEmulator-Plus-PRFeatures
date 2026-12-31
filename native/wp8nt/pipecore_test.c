#undef NDEBUG
/* Host test for pipecore.h: build with  cc -Wall -o /tmp/pct pipecore_test.c && /tmp/pct */
#define _GNU_SOURCE
#include <stdlib.h>
#include "pipecore.h"
#include <assert.h>
#include <sys/wait.h>
#include <poll.h>
#define OK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void) {
    uint8_t boot[8]; srand(getpid()); for (int i=0;i<8;i++) boot[i]=rand();
    char c[PIPE_NAME_MAX];
    OK(!pipe_canonical("\\??\\PIPE\\InitShutdown",c,sizeof c) && !strcmp(c,"INITSHUTDOWN"));
    OK(!pipe_canonical("\\Device\\NamedPipe\\lsarpc",c,sizeof c) && !strcmp(c,"LSASS"));
    OK(!pipe_canonical("\\device\\namedpipe\\SvcCtl",c,sizeof c) && !strcmp(c,"NTSVCS"));
    OK(pipe_canonical("\\??\\PIPE\\",c,sizeof c)==PS_NAME_INVALID);
    OK(pipe_canonical("\\??\\C:\\x",c,sizeof c)==PS_NOT_FOUND);
    PipeSpec byte={0,2}, msg={1,1};
    PipeInstance a,b,d,m;
    OK(!pipe_create(&a,boot,"T1",&byte) && a.index==0);
    OK(pipe_count(boot,"T1")==1);
    OK(!pipe_create(&b,boot,"T1",&byte) && b.index==1);
    OK(pipe_create(&d,boot,"T1",&byte)==PS_INSTANCE_NOT_AVAILABLE);   /* max 2 */
    int fd=-1;
    OK(pipe_connect(&fd,boot,"MISSING",NULL)==PS_NOT_FOUND);
    OK(!pipe_connect(&fd,boot,"T1",NULL));                                /* lands on instance 0 */
    int s0=pipe_accept(&a); OK(s0>=0 && a.listener<0);
    OK(write(fd,"hi",2)==2); char buf[8]; OK(read(s0,buf,8)==2 && !memcmp(buf,"hi",2));
    int fd2=-1; OK(!pipe_connect(&fd2,boot,"T1",NULL));                   /* instance 1 */
    int s1=pipe_accept(&b); OK(s1>=0);
    int fd3=-1; OK(pipe_connect(&fd3,boot,"T1",NULL)==PS_PIPE_BUSY);      /* both connected */
    close(s0); close(fd); OK(pipe_relisten(&a,boot));
    OK(!pipe_connect(&fd3,boot,"T1",NULL));                               /* freed again */
    close(fd3); close(fd2); close(s1);
    pipe_destroy(&a); pipe_destroy(&b);
    OK(pipe_connect(&fd,boot,"T1",NULL)==PS_NOT_FOUND);                   /* gone with its holders */
    OK(!pipe_create(&m,boot,"MSG",&msg));
    int cm=-1; OK(!pipe_connect(&cm,boot,"MSG",NULL));                    /* client guesses stream, retries message */
    int sm=pipe_accept(&m); OK(sm>=0);
    OK(write(cm,"ab",2)==2 && write(cm,"cde",3)==3);
    OK(read(sm,buf,8)==2 && read(sm,buf,8)==3);                        /* boundaries kept */
    pipe_destroy(&m);
    /* another process sees the same names */
    OK(!pipe_create(&a,boot,"XP",&byte));
    pid_t pid=fork();
    if (!pid) { int x; if (pipe_connect(&x,boot,"XP",NULL)) _exit(1); _exit(write(x,"z",1)==1?0:2); }
    struct pollfd pf={a.listener,POLLIN,0}; OK(poll(&pf,1,2000)==1);
    int sx=pipe_accept(&a); OK(sx>=0 && read(sx,buf,1)==1 && buf[0]=='z');
    int st; waitpid(pid,&st,0); OK(WIFEXITED(st) && !WEXITSTATUS(st));
    puts("pipecore OK"); return 0;
}
