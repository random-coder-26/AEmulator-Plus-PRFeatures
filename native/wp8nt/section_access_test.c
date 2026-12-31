#define _GNU_SOURCE
#include <assert.h>
#include <unistd.h>
#include <sys/mman.h>
#include "section_access.h"
int main(void) {
    assert(!private_data_view(0,2) && !private_data_view(1,4));
    int cow=private_data_view(1,2);
    assert(cow && view_write_allowed(cow,8) && !view_write_allowed(cow,4));
    assert(!view_write_allowed(0,8) && view_write_allowed(0,4));
    int fd=memfd_create("view-test",0);
    assert(fd>=0 && !ftruncate(fd,8192));
    assert(pwrite(fd,"A",1,4096)==1);
    char *p=mmap(NULL,8192,PROT_READ,cow?MAP_PRIVATE:MAP_SHARED,fd,0);
    assert(p!=MAP_FAILED && p[4096]=='A');
    assert(!mprotect(p+4096,4096,PROT_READ|PROT_WRITE));
    p[4096]='B';
    char saved;
    assert(pread(fd,&saved,1,4096)==1 && saved=='A' && p[4096]=='B');
    munmap(p,8192);
    close(fd);
}

